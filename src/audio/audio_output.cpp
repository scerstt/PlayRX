#include "audio_output.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

#if !defined(__APPLE__)
#include "../../third_party/miniaudio/miniaudio.h"
#define ARX_AUDIO_MINIAUDIO 1
#endif

namespace arx::audio {
namespace {
double steady_now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

PcmOutputState::PcmOutputState(PcmRing &ring, double prefill_ms, double latency_ms)
    : _ring(ring), _scratch(4096), _latency_ms(latency_ms) {
  _prefill_frames = static_cast<std::uint32_t>(prefill_ms * kPcmRate / 1000.0 + 0.5);
  reset();
}

void PcmOutputState::reset() {
  _playing.store(false, std::memory_order_relaxed);
  _underruns.store(0, std::memory_order_relaxed);
  _underrun_frames.store(0, std::memory_order_relaxed);
  _pulled_frames.store(0, std::memory_order_relaxed);
  _fade_outs.store(0, std::memory_order_relaxed);
  _fade_ins.store(0, std::memory_order_relaxed);
  _fade_in_remaining = 0;
  _age_ms.store(-1.0, std::memory_order_relaxed);
}

std::uint32_t PcmOutputState::pull_mono(float *dst, std::uint32_t frames) {
  if (frames == 0) return 0;
  std::fill(dst, dst + frames, 0.0f);
  bool playing = _playing.load(std::memory_order_acquire);
  const std::size_t avail = _ring.fill_frames();
  if (!playing) {
    // Prime the output before starting to consume: enough audio must be buffered to ride out scheduling jitter.
    if (avail < _prefill_frames) {
      _age_ms.store(-1.0, std::memory_order_relaxed);
      return 0;
    }
    _playing.store(true, std::memory_order_release);
    playing = true;
    _fade_in_remaining = _fade_frames.load(std::memory_order_relaxed);
    if (_fade_in_remaining > 0) _fade_ins.fetch_add(1, std::memory_order_relaxed);
  }
  const std::uint32_t want = static_cast<std::uint32_t>(std::min<std::size_t>(frames, avail));
  std::uint32_t got = 0;
  double first_pts = 0.0;
  if (want > 0) {
    got = static_cast<std::uint32_t>(_ring.read(dst, &first_pts, want));
    if (got > 0) {
      const double age = (steady_now_s() - first_pts) * 1000.0 + _latency_ms.load(std::memory_order_relaxed);
      _age_ms.store(age, std::memory_order_relaxed);
      _pulled_frames.fetch_add(got, std::memory_order_relaxed);
    }
  }

  // A short fade-in after (re)priming avoids a step at the start of an audio burst.
  if (got > 0 && _fade_in_remaining > 0) {
    const std::uint32_t span = _fade_frames.load(std::memory_order_relaxed);
    const std::uint32_t n = std::min(got, _fade_in_remaining);
    if (span > 0) {
      for (std::uint32_t i = 0; i < n; ++i) {
        const float gain = static_cast<float>(span - _fade_in_remaining) / static_cast<float>(span);
        dst[i] *= gain;
        --_fade_in_remaining;
      }
    } else {
      _fade_in_remaining = 0;
    }
  }

  if (got < frames) {
    // The sound device asked for more than the ring had. Fade the last available frames to zero before the
    // implicit silence, then stop consuming until the ring is back at the prefill threshold.
    const std::uint32_t span = _fade_frames.load(std::memory_order_relaxed);
    if (got > 0 && span > 0) {
      const std::uint32_t n = std::min(got, span);
      const std::uint32_t begin = got - n;
      for (std::uint32_t i = 0; i < n; ++i) {
        const float gain = 1.0f - static_cast<float>(i + 1) / static_cast<float>(n);
        dst[begin + i] *= gain;
      }
      _fade_outs.fetch_add(1, std::memory_order_relaxed);
    }
    _underruns.fetch_add(1, std::memory_order_relaxed);
    _underrun_frames.fetch_add(frames - got, std::memory_order_relaxed);
    _playing.store(false, std::memory_order_release);
    _fade_in_remaining = 0;
    _age_ms.store(-1.0, std::memory_order_relaxed);
  }
  return got;
}
void PcmOutputState::pull_stereo(float *dst, std::uint32_t frames) {
  std::fill(dst, dst + static_cast<std::size_t>(frames) * 2, 0.0f);
  std::uint32_t done = 0;
  while (done < frames) {
    const std::uint32_t chunk = std::min<std::uint32_t>(frames - done, static_cast<std::uint32_t>(_scratch.size()));
    const std::uint32_t got = pull_mono(_scratch.data(), chunk);
    for (std::uint32_t i = 0; i < got; i++) {
      dst[(done + i) * 2] = _scratch[i];
      dst[(done + i) * 2 + 1] = _scratch[i];
    }
    if (got < chunk) break;  // underrun: rest stays silent and pull_mono has already re-armed the prefill
    done += chunk;
  }
}

struct AudioOutput::Impl {
  PcmOutputState &state;
  std::uint32_t period_frames;
  std::uint32_t periods;

  mutable std::mutex mutex;
  bool running = false;
  bool real = false;
  std::string backend = "off";
  std::string error;

  std::thread silent_thread;
  std::atomic<bool> silent_stop{false};

#if defined(ARX_AUDIO_MINIAUDIO)
  ma_device device{};
  bool have_device = false;

  static void data_callback(ma_device *dev, void *output, const void *input, ma_uint32 frame_count) {
    (void)input;
    auto *self = static_cast<Impl *>(dev->pUserData);
    if (!self || !output) return;
    self->state.pull_stereo(static_cast<float *>(output), static_cast<std::uint32_t>(frame_count));
  }
#endif

  Impl(PcmOutputState &s, std::uint32_t pf, std::uint32_t pp) : state(s), period_frames(pf), periods(pp) {}

  void silent_loop() {
    const auto period = std::chrono::nanoseconds(static_cast<long long>(period_frames) * 1000000000LL / kPcmRate);
    std::vector<float> discard(static_cast<std::size_t>(period_frames) * 2, 0.f);
    auto next = std::chrono::steady_clock::now() + period;
    while (!silent_stop.load(std::memory_order_relaxed)) {
      std::this_thread::sleep_until(next);
      next += period;
      const auto now = std::chrono::steady_clock::now();
      if (next + period < now) next = now + period;  // slept through several periods: resync, don't burst catch up
      state.pull_stereo(discard.data(), period_frames);
    }
  }


};

AudioOutput::AudioOutput(PcmOutputState &state, std::uint32_t period_frames, std::uint32_t periods)
    : _impl(std::make_unique<Impl>(state, period_frames, periods)), _period_frames(period_frames), _periods(periods) {}

AudioOutput::~AudioOutput() { stop(); }

double AudioOutput::estimated_latency_ms() const {
  return 1000.0 * static_cast<double>(_period_frames) * static_cast<double>(_periods) / static_cast<double>(kPcmRate);
}

bool AudioOutput::start(bool allow_device) {
  Impl &i = *_impl;
  std::lock_guard<std::mutex> lock(i.mutex);
  if (i.running) return i.real;
  i.error.clear();
  i.state.set_latency_ms(estimated_latency_ms());

#if defined(ARX_AUDIO_MINIAUDIO)
  if (allow_device) {
  ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
  cfg.playback.format = ma_format_f32;
  cfg.playback.channels = 2;
  cfg.sampleRate = kPcmRate;
  cfg.periodSizeInFrames = _period_frames;
  cfg.periods = _periods;
  cfg.performanceProfile = ma_performance_profile_low_latency;
  cfg.dataCallback = Impl::data_callback;
  cfg.pUserData = &i;
  cfg.pulse.pStreamNamePlayback = "Play RX analog audio";

  ma_result r = ma_device_init(nullptr, &cfg, &i.device);
  if (r == MA_SUCCESS) {
    i.have_device = true;
    r = ma_device_start(&i.device);
    if (r != MA_SUCCESS) {
      i.error = std::string("miniaudio start: ") + ma_result_description(r);
      ma_device_uninit(&i.device);
      i.have_device = false;
    }
  } else {
    i.error = std::string("miniaudio init: ") + ma_result_description(r);
  }
  if (i.have_device) {
    // Use the backend's actual period/buffer for the timestamp estimate instead of only the requested hint.
    const auto &p = i.device.playback;
    if (p.internalPeriodSizeInFrames > 0 && p.internalPeriods > 0) {
      const double actual_ms = 1000.0 * p.internalPeriodSizeInFrames * p.internalPeriods / static_cast<double>(kPcmRate);
      i.state.set_latency_ms(actual_ms);
    }
    i.running = true;
    const bool null_backend = i.device.pContext->backend == ma_backend_null;
    i.real = !null_backend;
    i.backend = std::string("miniaudio/") + ma_get_backend_name(i.device.pContext->backend);
    if (null_backend) {
      i.error = "no sound device; miniaudio Null backend is running silently (metrics and drift control still work)";
      return false;
    }
    return true;
  }
  } else {
    i.error = "sound device disabled by configuration";
  }
#else
  if (allow_device) i.error = "miniaudio playback backend is not built for this platform";
  else i.error = "sound device disabled by configuration";
#endif

  // No real device: keep time with the same period as a sound device would, consuming the ring into silence.
  i.silent_stop.store(false, std::memory_order_relaxed);
  i.silent_thread = std::thread([&i] { i.silent_loop(); });
  i.running = true;
  i.real = false;
  i.backend = "silent";
  return false;
}

void AudioOutput::stop() {
  Impl &i = *_impl;
  std::lock_guard<std::mutex> lock(i.mutex);
  if (!i.running && !i.silent_thread.joinable()) return;
#if defined(ARX_AUDIO_MINIAUDIO)
  if (i.have_device) {
    ma_device_stop(&i.device);
    ma_device_uninit(&i.device);
    i.have_device = false;
  }
#endif
  if (i.silent_thread.joinable()) {
    i.silent_stop.store(true, std::memory_order_relaxed);
    i.silent_thread.join();
    i.silent_stop.store(false, std::memory_order_relaxed);
  }
  i.running = false;
  i.real = false;
  i.backend = "off";
}

bool AudioOutput::running() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->running;
}
bool AudioOutput::real_device() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->real;
}
std::string AudioOutput::backend() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->backend;
}
std::string AudioOutput::error() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->error;
}

}  // namespace arx::audio
