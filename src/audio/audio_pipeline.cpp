#include "audio_pipeline.h"

#include "audio_ai.h"
#include "audio_post.h"
#include "audio_demod.h"
#include "audio_drift.h"
#include "audio_output.h"
#include "audio_spectral.h"
#include "audio_recorder.h"
#include "audio_residual.h"
#include "audio_audiosep.h"
#include "audio_ring.h"

#include "log.h"
#include "perf.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace arx::audio {
namespace {

constexpr double kTargetMs = 40.0;

double steady_now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void atomic_max(std::atomic<double> &a, double v) {
  double was = a.load(std::memory_order_relaxed);
  while (v > was && !a.compare_exchange_weak(was, v, std::memory_order_relaxed)) {
  }
}

// Audio may be late (it is allowed to underrun); video must not be slowed by it. Best effort, below the normal
// priority of the USB, DSP, and decode threads. Linux nice 10; Windows below-normal. The sound device's own
// callback thread is managed by miniaudio and is not touched here.
void lower_audio_thread_priority() {
#ifdef _WIN32
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
  setpriority(PRIO_PROCESS, 0, 10);  // 0 = calling thread; Linux nice is per thread
#endif
}

std::string json_quote(const std::string &s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (c < 0x20) {
      o += ' ';
    } else {
      o += static_cast<char>(c);
    }
  }
  return o + "\"";
}

}  // namespace

struct AudioPipeline::Impl {
  // Control state, only under ctl. Samples never take this mutex.
  mutable std::mutex ctl;
  bool active = false;
  std::thread worker;
  std::unique_ptr<BasebandRing> tap_ring;
  std::string thread_name = "audio";
  std::string noise_profile_path;  // set before start; worker reads it only at startup
  std::atomic<std::uint64_t> noise_capture_generation{0};
  std::atomic<std::uint64_t> ai_noise_clear_generation{0};
  std::atomic<double> noise_capture_seconds{3.0};

  // Post configuration snapshot: engine thread is the only writer, audio worker only reads. A tiny seqlock keeps
  // the block's configuration coherent without taking a mutex in the audio thread. configure() publishes only when
  // a field actually changed. (PostConfig is checked field by field; no padding is compared.)
  std::atomic<std::uint32_t> post_seq{0};
  AudioPostConfig post_cfg;
  AudioPostConfig read_post_cfg() const {
    for (;;) {
      const std::uint32_t s1 = post_seq.load(std::memory_order_acquire);
      if (s1 & 1u) continue;
      const AudioPostConfig c = post_cfg;
      std::atomic_thread_fence(std::memory_order_acquire);
      const std::uint32_t s2 = post_seq.load(std::memory_order_acquire);
      if (s1 == s2) return c;
    }
  }
  void publish_post_cfg(const AudioPostConfig &c) {
    const std::uint32_t s = post_seq.load(std::memory_order_relaxed);
    post_seq.store(s + 1u, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    post_cfg = c;
    post_seq.store(s + 2u, std::memory_order_release);
  }
  void reset_ai_generation_counter() {}  // generation is initialized below; worker observes atomic changes

  std::atomic<std::uint64_t> reset_ai_generation{0};
  std::atomic<float> video_lock_recent{1.0f};

  // Tap gate and quiesce counter: the video thread increments tappers around its copy; stop waits for zero
  // before resetting the ring, so no sample can race with a reset or use freed memory.
  std::atomic<bool> accept{false};
  std::atomic<std::uint32_t> tappers{0};

  std::atomic<bool> enabled_view{false};
  std::atomic<bool> running_view{false};
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> wake{0};

  std::atomic<int> cfg_carrier{6500000};
  std::atomic<int> cfg_volume{70};
  std::atomic<bool> cfg_silent{false};

  // Tap-thread only: set when an earlier push overflowed; carried on the next successful chunk.
  bool tap_gap = false;

  //---- metrics (all atomics; the engine thread reads them for the UI) ----
  std::atomic<std::uint64_t> input_samples{0}, input_chunks{0}, blocks{0};
  std::atomic<std::uint64_t> tap_drops{0}, tap_overflow_events{0};
  std::atomic<std::uint64_t> pcm_frames{0}, pcm_drops{0}, pcm_overflows{0};
  std::atomic<std::uint64_t> reanchors{0}, dropped_blocks{0}, stream_resets{0}, gap_fades{0};
  std::atomic<int> post_state{0};
  std::atomic<double> post_gain{0}, post_rms_db{-120.0}, post_hf_ratio{0};
  std::atomic<std::uint64_t> pulses_suppressed{0}, gate_state_changes{0};
  std::atomic<int> ai_state{0};
  std::atomic<bool> ai_available{false}, ai_bypassed{true};
  std::atomic<double> ai_mix{1.0}, ai_latency_ms{10.0}, ai_last_ms{0}, ai_p99_ms{0};
  std::atomic<std::uint64_t> ai_calls{0}, ai_fallbacks{0};
  std::mutex info_mtx;
  std::string ai_model_path, ai_error;
  std::atomic<bool> noise_profile_ready{false}, noise_capturing{false}, noise_analyzing{false}, noise_active{false};
  std::atomic<double> noise_capture_progress{0}, noise_latency_ms{0}, noise_mean_gain_db{0};
  std::string noise_error;
  std::atomic<bool> noise_ai_profile_ready{false}, noise_ai_source_full{false};
  std::atomic<std::uint64_t> noise_ai_source_bytes{0}, noise_ai_source_records{0};
  std::atomic<std::uint32_t> noise_ai_limit_bytes{500u * 1024u * 1024u};
  std::string noise_ai_error;
  std::atomic<bool> residual_active{false};
  std::atomic<double> residual_expander_gain_db{0}, residual_limiter_gain_db{0}, residual_input_rms_db{-120}, residual_output_rms_db{-120};
  std::atomic<int> audiosep_state{0};
  std::atomic<bool> audiosep_available{false};
  std::atomic<double> audiosep_latency_ms{0}, audiosep_last_ms{0}, audiosep_p99_ms{0};
  std::atomic<std::uint64_t> audiosep_calls{0}, audiosep_fallbacks{0};
  std::string audiosep_error;
  std::atomic<double> tap_ms{0}, tap_peak_ms{0}, pcm_peak_ms{0}, ratio_ppm{0}, load{0};
  std::atomic<double> last_tap_s{0};

  AudioRecorder audio_recorder;
  PcmRing pcm_ring;
  PcmOutputState out_state;
  AudioOutput output;

  Impl() : out_state(pcm_ring, kTargetMs, 20.0), output(out_state) {}
  ~Impl() { stop_locked(); }

  void reset_metrics() {
    input_samples = input_chunks = blocks = 0;
    tap_drops = tap_overflow_events = 0;
    pcm_frames = pcm_drops = pcm_overflows = 0;
    reanchors = dropped_blocks = stream_resets = gap_fades = 0;
    post_state.store(0, std::memory_order_relaxed);
    post_gain.store(0.0, std::memory_order_relaxed);
    post_rms_db.store(-120.0, std::memory_order_relaxed);
    post_hf_ratio.store(0.0, std::memory_order_relaxed);
    pulses_suppressed.store(0, std::memory_order_relaxed);
    gate_state_changes.store(0, std::memory_order_relaxed);
    ai_state.store(0, std::memory_order_relaxed);
    ai_available.store(false, std::memory_order_relaxed);
    ai_bypassed.store(true, std::memory_order_relaxed);
    ai_mix.store(1.0, std::memory_order_relaxed);
    ai_latency_ms.store(10.0, std::memory_order_relaxed);
    ai_last_ms.store(0.0, std::memory_order_relaxed);
    ai_p99_ms.store(0.0, std::memory_order_relaxed);
    ai_calls.store(0, std::memory_order_relaxed);
    ai_fallbacks.store(0, std::memory_order_relaxed);
    noise_profile_ready.store(false, std::memory_order_relaxed);
    noise_capturing.store(false, std::memory_order_relaxed);
    noise_analyzing.store(false, std::memory_order_relaxed);
    noise_active.store(false, std::memory_order_relaxed);
    noise_capture_progress.store(0.0, std::memory_order_relaxed);
    noise_latency_ms.store(0.0, std::memory_order_relaxed);
    noise_mean_gain_db.store(0.0, std::memory_order_relaxed);
    noise_ai_profile_ready.store(false, std::memory_order_relaxed);
    noise_ai_source_full.store(false, std::memory_order_relaxed);
    noise_ai_source_bytes.store(0, std::memory_order_relaxed);
    noise_ai_source_records.store(0, std::memory_order_relaxed);
    residual_active.store(false, std::memory_order_relaxed);
    residual_expander_gain_db.store(0.0, std::memory_order_relaxed);
    residual_limiter_gain_db.store(0.0, std::memory_order_relaxed);
    residual_input_rms_db.store(-120.0, std::memory_order_relaxed);
    residual_output_rms_db.store(-120.0, std::memory_order_relaxed);
    audiosep_state.store(0, std::memory_order_relaxed);
    audiosep_available.store(false, std::memory_order_relaxed);
    audiosep_latency_ms.store(0.0, std::memory_order_relaxed);
    audiosep_last_ms.store(0.0, std::memory_order_relaxed);
    audiosep_p99_ms.store(0.0, std::memory_order_relaxed);
    audiosep_calls.store(0, std::memory_order_relaxed);
    audiosep_fallbacks.store(0, std::memory_order_relaxed);
    tap_ms = tap_peak_ms = pcm_peak_ms = ratio_ppm = load = 0;
    last_tap_s = 0;
  }

  // The following two are called with ctl held and no producer in tap (tappers == 0 when leaving active).
  void start_locked() {
    if (active) return;
    if (!tap_ring) tap_ring = std::make_unique<BasebandRing>();
    tap_ring->reset_no_concurrency();
    pcm_ring.reset_no_concurrency();
    out_state.reset();
    reset_metrics();
    tap_gap = false;
    stop.store(false, std::memory_order_relaxed);
    accept.store(false, std::memory_order_relaxed);
    try {
      worker = std::thread([this] { worker_main(); });
    } catch (const std::exception &e) {
      KP_LOGE("audio: could not start worker: %s", e.what());
      return;
    }
    bool real = false;
    try {
      real = output.start(!cfg_silent.load(std::memory_order_relaxed));
    } catch (const std::exception &e) {
      KP_LOGE("audio: could not start playback: %s", e.what());
      stop.store(true, std::memory_order_release);
      wake.fetch_add(1, std::memory_order_release);
      wake.notify_all();
      if (worker.joinable()) worker.join();
      output.stop();
      return;
    }
    if (!real) KP_LOGW("audio: no audible playback device (%s); a silent backend is keeping the clock", output.error().c_str());
    else KP_LOGI("audio: playback %s", output.backend().c_str());
    active = true;
    running_view.store(true, std::memory_order_release);
    enabled_view.store(true, std::memory_order_release);
    accept.store(true, std::memory_order_release);
    KP_LOGI("audio: on, subcarrier %.1f MHz, volume %d, 960-frame/20 ms blocks, target PCM queue %.0f ms",
            cfg_carrier.load(std::memory_order_relaxed) / 1e6, cfg_volume.load(std::memory_order_relaxed), kTargetMs);
  }

  void stop_locked() {
    audio_recorder.stop();  // finalise the independent audio file before the feed's worker is stopped
    if (!active && !worker.joinable()) return;
    enabled_view.store(false, std::memory_order_release);
    accept.store(false, std::memory_order_release);
    while (tappers.load(std::memory_order_acquire) != 0) std::this_thread::yield();
    stop.store(true, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_all();
    if (worker.joinable()) worker.join();
    output.stop();
    if (tap_ring) tap_ring->reset_no_concurrency();
    pcm_ring.reset_no_concurrency();
    out_state.reset();
    active = false;
    running_view.store(false, std::memory_order_release);
    KP_LOGI("audio: off");
  }

  void worker_main();
};

void AudioPipeline::Impl::worker_main() {
  lower_audio_thread_priority();
  try {
    arx::perf::name_thread(thread_name);
  } catch (...) {
  }

  const double kFs = AudioDemod::kInputRate;
  int active_carrier = cfg_carrier.load(std::memory_order_relaxed);
  AudioDemod demod(active_carrier, AudioDemod::kDefaultDeviationHz);
  DriftController drift;
  DriftResampler rs;
  PostProcessor post(kPcmRate);
  AiPostStage ai(kPcmRate);
  bool ai_ok = false;
  try {
    ai_ok = ai.init("");
  } catch (const std::exception &e) {
    ai_ok = false;
    std::lock_guard<std::mutex> lk(info_mtx);
    ai_error = e.what();
  } catch (...) {
    ai_ok = false;
    std::lock_guard<std::mutex> lk(info_mtx);
    ai_error = "unknown error while initializing RNNoise";
  }
  {
    std::lock_guard<std::mutex> lk(info_mtx);
    ai_model_path = ai.model_path();
    if (ai_ok) ai_error.clear();
    else if (ai_error.empty()) ai_error = ai.init_error();
  }
  if (ai_ok) KP_LOGI("audio: optional RNNoise ready (48 kHz, 480-frame, 10 ms algorithmic latency, model %s)",
                     ai.model_path().c_str());
  else {
    std::lock_guard<std::mutex> lk(info_mtx);
    KP_LOGW("audio: optional RNNoise unavailable: %s", ai_error.c_str());
  }

  audiosep_state.store(0, std::memory_order_relaxed);
  audiosep_available.store(false, std::memory_order_relaxed);
  audiosep_latency_ms.store(0.0, std::memory_order_relaxed);
  audiosep_last_ms.store(0.0, std::memory_order_relaxed);
  audiosep_p99_ms.store(0.0, std::memory_order_relaxed);
  audiosep_calls.store(0, std::memory_order_relaxed);
  audiosep_fallbacks.store(0, std::memory_order_relaxed);
  { std::lock_guard<std::mutex> lk(info_mtx); audiosep_error.clear(); }
  AiMode last_ai_mode = AiMode::Off;
  SpectralNoiseReducer noise(kPcmRate);
  const bool noise_loaded = noise.set_profile_path(noise_profile_path);
  {
    std::lock_guard<std::mutex> lk(info_mtx);
    noise_error = noise.error();
  }
  noise_profile_ready.store(noise.profile_ready(), std::memory_order_relaxed);
  noise_capturing.store(false, std::memory_order_relaxed);
  noise_analyzing.store(false, std::memory_order_relaxed);
  noise_active.store(false, std::memory_order_relaxed);
  noise_capture_progress.store(0.0, std::memory_order_relaxed);
  noise_latency_ms.store(0.0, std::memory_order_relaxed);
  noise_mean_gain_db.store(0.0, std::memory_order_relaxed);
  if (noise_loaded) KP_LOGI("audio: sampled-noise profile loaded (%s)", noise_profile_path.c_str());
  std::string noise_ai_profile_path, noise_ai_source_path;
  if (!noise_profile_path.empty()) {
    const std::filesystem::path dir = std::filesystem::path(noise_profile_path).parent_path();
    noise_ai_profile_path = (dir / "noise_profile_ai.bin").string();
    noise_ai_source_path = (dir / "noise_ai_source.bin").string();
  }
  const bool noise_ai_loaded = noise.set_ai_profile_paths(noise_ai_profile_path, noise_ai_source_path);
  noise.set_ai_recording(false, 500u * 1024u * 1024u);
  {
    std::lock_guard<std::mutex> lk(info_mtx);
    noise_ai_error = noise.ai_error();
  }
  noise_ai_profile_ready.store(noise.ai_profile_ready(), std::memory_order_relaxed);
  noise_ai_source_bytes.store(noise.ai_source_bytes(), std::memory_order_relaxed);
  noise_ai_source_records.store(noise.ai_source_records(), std::memory_order_relaxed);
  noise_ai_source_full.store(noise.ai_source_full(), std::memory_order_relaxed);
  noise_ai_limit_bytes.store(noise.ai_limit_bytes(), std::memory_order_relaxed);
  if (noise_ai_loaded) KP_LOGI("audio: AI-learned noise profile loaded (%s, %llu source records)",
                           noise_ai_profile_path.c_str(), static_cast<unsigned long long>(noise.ai_source_records()));
  // Construct AudioSep after the spectral learner: reverse destruction joins the sidecar thread before the
  // learner it calls. callback runs only on the sidecar thread and never blocks the audio worker.
  AudioSepStage sep(kPcmRate);
  sep.set_noise_estimate_callback([&noise](const float *y, std::uint32_t n) { noise.observe_ai_noise(y, n); });
  ResidualEnhancer residual(kPcmRate);
  std::uint64_t noise_capture_seen = noise_capture_generation.load(std::memory_order_relaxed);
  std::uint64_t ai_noise_clear_seen = ai_noise_clear_generation.load(std::memory_order_relaxed);
  bool first = true;
  bool was_playing = false;
  bool logged_rate = false;
  std::size_t skip = 0;
  double acc_pts = 0.0;

  bool have_last_written = false;
  float last_written_sample = 0.0f;
  double last_written_pts = 0.0;

  std::vector<float> demod_out;
  demod_out.reserve(128);
  std::vector<float> acc;
  acc.reserve(kPcmBlockFrames * 2);
  std::vector<float> block(kPcmBlockFrames, 0.f);
  std::vector<float> resampled;
  resampled.reserve(kPcmBlockFrames + 32);
  std::vector<double> out_pts;
  out_pts.reserve(kPcmBlockFrames + 32);
  // Fade-out tail appended to queued PCM when a baseband gap is noticed (max fade_ms is 50 ms).
  std::vector<float> gap_fade(kPcmRate * 50 / 1000);
  std::vector<double> gap_pts(kPcmRate * 50 / 1000);

  std::uint64_t ai_reset_seen = reset_ai_generation.load(std::memory_order_relaxed);

  // When a baseband gap/retune is seen, the already queued PCM has no knowledge of the hole. Append a short tail
  // whose first sample is the last sample actually queued and which ends at zero; the next PCM block starts with a
  // gate/AI fade-in. This keeps dropout transitions click-free without a lookahead delay or touching video.
  auto append_gap_fade = [&](const AudioPostConfig &cfg) {
    if (!have_last_written) return;
    if (!out_state.playing() && pcm_ring.fill_frames() == 0) return;
    const long long nll = static_cast<long long>(std::llround(cfg.fade_ms * kPcmRate / 1000.0));
    const std::uint32_t n = static_cast<std::uint32_t>(
        std::clamp<long long>(nll, 0, static_cast<long long>(gap_fade.size())));
    if (n < 2) { have_last_written = false; return; }
    if (pcm_ring.fill_frames() + n > PcmRing::kCapacityFrames) { have_last_written = false; return; }
    for (std::uint32_t i = 0; i < n; ++i) {
      const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(n);
      gap_fade[i] = last_written_sample * g;
      gap_pts[i] = last_written_pts + static_cast<double>(i + 1) / kPcmRate;
    }
    const std::size_t wrote = pcm_ring.write(gap_fade.data(), gap_pts.data(), n);
    if (wrote > 0) {
      pcm_frames.fetch_add(wrote, std::memory_order_relaxed);
      gap_fades.fetch_add(1, std::memory_order_relaxed);
    }
    if (wrote < n) {
      pcm_drops.fetch_add(n - wrote, std::memory_order_relaxed);
      pcm_overflows.fetch_add(1, std::memory_order_relaxed);
    }
    have_last_written = false;
  };

  double busy_s = 0.0;
  auto load_t0 = std::chrono::steady_clock::now();

  while (!stop.load(std::memory_order_acquire)) {
    BasebandChunk *c = tap_ring->peek();
    if (!c) {
      tap_ms.store(tap_ring->queued_samples() * 1000.0 / kFs, std::memory_order_relaxed);
      const std::uint64_t seen = wake.load(std::memory_order_acquire);
      if (stop.load(std::memory_order_acquire)) break;
      if (tap_ring->has_data()) continue;
      wake.wait(seen, std::memory_order_relaxed);
      continue;
    }
    const auto work_t0 = std::chrono::steady_clock::now();
    const std::uint32_t frames = c->frames;
    const double t_s = c->t_s;
    const double fs = c->fs;
    const bool gap = c->gap;
    const int want = cfg_carrier.load(std::memory_order_relaxed);
    if (fs != kFs) {
      tap_ring->release();
      tap_ms.store(tap_ring->queued_samples() * 1000.0 / kFs, std::memory_order_relaxed);
      if (!logged_rate) {
        KP_LOGW("audio: unsupported baseband rate %.0f Hz (need 20 MHz); chunk skipped", fs);
        logged_rate = true;
      }
      continue;
    }

    const AudioPostConfig pcfg = read_post_cfg();
    if (pcfg.ai_mode != last_ai_mode) {
      last_ai_mode = pcfg.ai_mode;
      post.on_discontinuity();
      residual.on_discontinuity();
      ai.on_discontinuity();
      sep.on_discontinuity();
    }
    const std::uint64_t ai_reset_now = reset_ai_generation.load(std::memory_order_relaxed);
    if (ai_reset_now != ai_reset_seen) {
      ai_reset_seen = ai_reset_now;
      // A manual RNNoise reset: forget the model state; the AI stage transitions back in with its zero-gain fade.
      ai.on_discontinuity();
      sep.on_discontinuity();
    }

    const std::uint64_t noise_gen_now = noise_capture_generation.load(std::memory_order_relaxed);
    if (noise_gen_now != noise_capture_seen) {
      noise_capture_seen = noise_gen_now;
      noise.start_capture(noise_capture_seconds.load(std::memory_order_relaxed));
      noise_capturing.store(noise.capturing(), std::memory_order_relaxed);
      noise_analyzing.store(noise.analyzing(), std::memory_order_relaxed);
      noise_capture_progress.store(0.0, std::memory_order_relaxed);
    }
    const std::uint64_t ai_noise_clear_now = ai_noise_clear_generation.load(std::memory_order_relaxed);
    if (ai_noise_clear_now != ai_noise_clear_seen) {
      ai_noise_clear_seen = ai_noise_clear_now;
      noise.clear_ai_source();
    }
    const bool carrier_changed = want != active_carrier;
    if (carrier_changed) {
      demod.set_carrier(want);
      active_carrier = want;
    }
    bool reset = false;
    bool had_stream = false;
    if (first) {
      first = false;
      reset = true;
    } else if (carrier_changed || gap) {
      if (!carrier_changed) demod.reset();
      reset = true;
      had_stream = true;
      stream_resets.fetch_add(1, std::memory_order_relaxed);
    }
    if (reset) {
      if (had_stream) append_gap_fade(pcfg);
      acc.clear();
      rs.reset();
      drift.reset();
      was_playing = false;
      have_last_written = false;
      skip = demod.warmup_frames();
      post.on_discontinuity();
      residual.on_discontinuity();
      ai.on_discontinuity();
      sep.on_discontinuity();
      if (carrier_changed) KP_LOGI("audio: subcarrier now %.1f MHz", active_carrier / 1e6);
    }

    demod.process(c->samples, frames, demod_out);
    tap_ring->release();
    tap_ms.store(tap_ring->queued_samples() * 1000.0 / kFs, std::memory_order_relaxed);

    std::size_t off = 0;
    if (skip > 0) {
      off = std::min<std::size_t>(skip, demod_out.size());
      skip -= off;
    }
    const std::size_t add = demod_out.size() - off;
    if (add > 0) {
      if (acc.empty()) acc_pts = t_s + demod.group_delay_s() + static_cast<double>(off) / AudioDemod::kOutputRate;
      acc.insert(acc.end(), demod_out.begin() + static_cast<std::ptrdiff_t>(off), demod_out.end());
    }

    while (acc.size() >= kPcmBlockFrames) {
      const double block_pts = acc_pts;
      std::memcpy(block.data(), acc.data(), kPcmBlockFrames * sizeof(float));
      acc.erase(acc.begin(), acc.begin() + kPcmBlockFrames);
      acc_pts += static_cast<double>(kPcmBlockFrames) / AudioDemod::kOutputRate;

      const bool playing_now = out_state.playing();
      if (was_playing && !playing_now) {
        // The device found the ring empty. It re-primes at the prefill threshold; reset our side as well.
        reanchors.fetch_add(1, std::memory_order_relaxed);
        rs.reset();
        drift.reset();
        post.on_discontinuity();
      residual.on_discontinuity();
        ai.on_discontinuity();
      }
      was_playing = playing_now;

      const double fill_ms = static_cast<double>(pcm_ring.fill_frames()) * 1000.0 / kPcmRate;
      const DriftDecision dd = drift.on_block(fill_ms, playing_now);
      if (dd.reanchor) {
        reanchors.fetch_add(1, std::memory_order_relaxed);
        rs.reset();
        post.on_discontinuity();
      residual.on_discontinuity();
        ai.on_discontinuity();
      }
      if (dd.drop_block) {
        dropped_blocks.fetch_add(1, std::memory_order_relaxed);
        ratio_ppm.store(0.0, std::memory_order_relaxed);
        continue;
      }

      // Capture (if requested) always uses raw demodulated PCM before any post processing.
      noise.observe_raw(block.data(), kPcmBlockFrames);

      // Pure DSP front-end: pulse limiter + optional transport-loss squelch.
      const float video_lock = video_lock_recent.load(std::memory_order_relaxed);
      const bool sidechain_ok = demod.carrier_gate() > 0.25f && video_lock >= 0.25f;
      // Learning uses only healthy carrier/video-lock blocks, independent of whether the gate or spectral
      // noise reduction is switched on. Manual capture above has no such condition.
      noise.set_ai_recording(pcfg.noise_ai_record && sidechain_ok,
                            static_cast<std::uint32_t>(std::clamp(pcfg.noise_ai_max_mb, 1, 500)) * 1024u * 1024u);
      post.process(block.data(), kPcmBlockFrames, pcfg, sidechain_ok);
      post_state.store(static_cast<int>(post.state()), std::memory_order_relaxed);
      post_gain.store(static_cast<double>(post.gain()), std::memory_order_relaxed);
      post_rms_db.store(static_cast<double>(post.last_rms_db()), std::memory_order_relaxed);
      post_hf_ratio.store(static_cast<double>(post.last_hf_ratio()), std::memory_order_relaxed);
      pulses_suppressed.store(post.pulses(), std::memory_order_relaxed);
      gate_state_changes.store(post.state_changes(), std::memory_order_relaxed);

      // Experimental AudioSep GPU sidecar: asynchronous, naturally high-latency; pass-through while unavailable.
      sep.process(block.data(), kPcmBlockFrames, pcfg.ai_mode == AiMode::AudioSep, pcfg.ai_mix);
      const AudioSepMetrics sm = sep.metrics();
      audiosep_available.store(sm.available, std::memory_order_relaxed);
      int audiosep_code = 0;
      if (sm.state == "waiting") audiosep_code = 1;
      else if (sm.state == "warming") audiosep_code = 2;
      else if (sm.state == "active") audiosep_code = 3;
      else if (sm.state == "error") audiosep_code = 4;
      audiosep_state.store(audiosep_code, std::memory_order_relaxed);
      audiosep_latency_ms.store(sm.latency_ms, std::memory_order_relaxed);
      audiosep_last_ms.store(sm.last_ms, std::memory_order_relaxed);
      audiosep_p99_ms.store(sm.p99_ms, std::memory_order_relaxed);
      audiosep_calls.store(sm.calls, std::memory_order_relaxed);
      audiosep_fallbacks.store(sm.fallbacks, std::memory_order_relaxed);
      if (sm.error != audiosep_error) {
        std::lock_guard<std::mutex> lk(info_mtx);
        audiosep_error = sm.error;
      }

      // Optional sampled-noise-profile spectral suppressor. AudioSep runs first so its noise estimate (and the AI
      // profile learned from it) is always in the original pre-spectral domain; manual + AI use max per bin.
      noise.process(block.data(), kPcmBlockFrames, pcfg.noise_reduce, pcfg.noise_strength, pcfg.noise_floor,
                    pcfg.noise_ai_reduce);
      noise_profile_ready.store(noise.profile_ready(), std::memory_order_relaxed);
      noise_capturing.store(noise.capturing(), std::memory_order_relaxed);
      noise_analyzing.store(noise.analyzing(), std::memory_order_relaxed);
      noise_capture_progress.store(noise.capture_progress(), std::memory_order_relaxed);
      noise_active.store(noise.active(), std::memory_order_relaxed);
      noise_latency_ms.store(noise.latency_ms(), std::memory_order_relaxed);
      noise_mean_gain_db.store(20.0 * std::log10(std::max(noise.mean_gain(), 1.0e-4)), std::memory_order_relaxed);
      if (noise.error() != noise_error) {
        std::lock_guard<std::mutex> lk(info_mtx);
        noise_error = noise.error();
      }
      noise_ai_profile_ready.store(noise.ai_profile_ready(), std::memory_order_relaxed);
      noise_ai_source_bytes.store(noise.ai_source_bytes(), std::memory_order_relaxed);
      noise_ai_source_records.store(noise.ai_source_records(), std::memory_order_relaxed);
      noise_ai_source_full.store(noise.ai_source_full(), std::memory_order_relaxed);
      noise_ai_limit_bytes.store(noise.ai_limit_bytes(), std::memory_order_relaxed);
      const std::string ai_ne = noise.ai_error();
      if (ai_ne != noise_ai_error) {
        std::lock_guard<std::mutex> lk(info_mtx);
        noise_ai_error = ai_ne;
      }

      // Optional local AI last stage: Off leaves the block bit-identical; RNNoise has its own 10 ms latency.
      ai.process(block.data(), kPcmBlockFrames, pcfg, post.state());
      ai_available.store(ai.available(), std::memory_order_relaxed);
      ai_state.store(ai.report_state(), std::memory_order_relaxed);
      ai_mix.store(static_cast<double>(ai.mix_used()), std::memory_order_relaxed);
      ai_last_ms.store(ai.last_us() / 1000.0, std::memory_order_relaxed);
      ai_p99_ms.store(ai.p99_us_public() / 1000.0, std::memory_order_relaxed);
      ai_calls.store(ai.calls(), std::memory_order_relaxed);
      ai_fallbacks.store(ai.fallbacks(), std::memory_order_relaxed);

      // Optional residual cleanup only when AI is off and a usable manual/AI noise profile is actively reducing.
      // It sits after the spectral stage and before the independent recording tap, so recordings include it.
      const bool residual_profiles_ready = (pcfg.noise_reduce && noise.profile_ready()) ||
                                           (pcfg.noise_ai_reduce && noise.ai_profile_ready());
      residual.process(block.data(), kPcmBlockFrames, pcfg, pcfg.ai_mode == AiMode::Off && residual_profiles_ready);
      const bool ra = residual.active();
      residual_active.store(ra, std::memory_order_relaxed);
      residual_expander_gain_db.store(ra ? residual.expander_gain_db() : 0.0, std::memory_order_relaxed);
      residual_limiter_gain_db.store(ra ? residual.limiter_gain_db() : 0.0, std::memory_order_relaxed);
      residual_input_rms_db.store(residual.input_rms_db(), std::memory_order_relaxed);
      residual_output_rms_db.store(ra ? residual.output_rms_db() : residual.input_rms_db(), std::memory_order_relaxed);

      // Independent audio recording taps the fully processed 48 kHz signal before monitor volume/device resample.
      // The recorder is asynchronous: it only copies into a bounded buffer on this thread and never waits for disk.
      audio_recorder.process(block.data(), kPcmBlockFrames);

      const float vol = static_cast<float>(cfg_volume.load(std::memory_order_relaxed)) * 0.01f;
      for (float &v : block) v = std::clamp(v * vol, -1.0f, 1.0f);

      resampled.clear();
      out_pts.clear();
      rs.process(block.data(), kPcmBlockFrames, dd.ratio, block_pts, resampled, &out_pts);
      for (float &v : resampled) v = std::clamp(v, -1.0f, 1.0f);

      if (!resampled.empty()) {
        const std::size_t want_write = resampled.size();
        const std::size_t wrote = pcm_ring.write(resampled.data(), out_pts.data(), want_write);
        pcm_frames.fetch_add(wrote, std::memory_order_relaxed);
        if (wrote > 0) {
          last_written_sample = resampled[wrote - 1];
          last_written_pts = out_pts[wrote - 1];
          have_last_written = true;
        }
        if (wrote < want_write) {
          pcm_drops.fetch_add(want_write - wrote, std::memory_order_relaxed);
          pcm_overflows.fetch_add(1, std::memory_order_relaxed);
          reanchors.fetch_add(1, std::memory_order_relaxed);
          rs.reset();
          drift.reset();
          post.on_discontinuity();
      residual.on_discontinuity();
          ai.on_discontinuity();
          was_playing = false;
        }
        const double fill_after = static_cast<double>(pcm_ring.fill_frames()) * 1000.0 / kPcmRate;
        atomic_max(pcm_peak_ms, fill_after);
      }
      ratio_ppm.store((dd.ratio - 1.0) * 1e6, std::memory_order_relaxed);
      blocks.fetch_add(1, std::memory_order_relaxed);
    }

    const auto work_t1 = std::chrono::steady_clock::now();
    busy_s += std::chrono::duration<double>(work_t1 - work_t0).count();
    const double wall = std::chrono::duration<double>(work_t1 - load_t0).count();
    if (wall >= 1.0) {
      load.store(busy_s / wall, std::memory_order_relaxed);
      busy_s = 0.0;
      load_t0 = work_t1;
    }
  }
}
AudioPipeline::AudioPipeline() : _impl(std::make_unique<Impl>()) {}
AudioPipeline::~AudioPipeline() {
  try {
    _impl->stop_locked();
  } catch (...) {
  }
}

void AudioPipeline::shutdown() {
  std::lock_guard<std::mutex> lk(_impl->ctl);
  _impl->stop_locked();
}

void AudioPipeline::configure(bool enabled, const AudioConfig &config) {
  Impl &I = *_impl;
  std::lock_guard<std::mutex> lk(I.ctl);
  I.cfg_carrier.store(config.carrier_hz == 6000000 ? 6000000 : 6500000, std::memory_order_relaxed);
  I.cfg_volume.store(std::clamp(config.volume, 0, 100), std::memory_order_relaxed);
  I.cfg_silent.store(config.silent_output, std::memory_order_relaxed);
  AudioPostConfig pc = config.post;
  normalize(pc);
  if (!same_post_config(pc, I.post_cfg)) I.publish_post_cfg(pc);
  I.out_state.set_fade_ms(pc.fade_ms);
  if (!I.active) I.noise_profile_path = config.noise_profile_path;
  if (enabled && !I.active) I.start_locked();
  else if (!enabled && I.active) I.stop_locked();
}

void AudioPipeline::set_video_lock(float lock_recent) {
  if (!(lock_recent >= 0.0f)) lock_recent = 0.0f;
  if (lock_recent > 1.0f) lock_recent = 1.0f;
  _impl->video_lock_recent.store(lock_recent, std::memory_order_relaxed);
}

void AudioPipeline::reset_ai_state() { _impl->reset_ai_generation.fetch_add(1, std::memory_order_release); }

void AudioPipeline::request_ai_noise_clear() { _impl->ai_noise_clear_generation.fetch_add(1, std::memory_order_release); }

bool AudioPipeline::start_audio_recording(const std::string &path) {
  Impl &I = *_impl;
  std::lock_guard<std::mutex> lk(I.ctl);
  if (!I.active) return false;
  return I.audio_recorder.start(path, kPcmRate);
}

void AudioPipeline::stop_audio_recording() { _impl->audio_recorder.stop(); }

void AudioPipeline::request_noise_capture(double seconds) {
  _impl->noise_capture_seconds.store(std::max(1.0, std::min(1800.0, seconds)), std::memory_order_relaxed);
  _impl->noise_capture_generation.fetch_add(1, std::memory_order_release);
}

void AudioPipeline::set_thread_name(std::string name) {
  std::lock_guard<std::mutex> lk(_impl->ctl);
  _impl->thread_name = name.empty() ? "audio" : std::move(name);
}


bool AudioPipeline::enabled() const { return _impl->enabled_view.load(std::memory_order_acquire); }

void AudioPipeline::tap(const float *samples, std::size_t n, double t_s, double sample_rate, bool discontinuity) {
  Impl &I = *_impl;
  if (n == 0 || !samples || !(sample_rate > 0.0)) return;
  if (!I.accept.load(std::memory_order_acquire)) return;
  I.tappers.fetch_add(1, std::memory_order_acq_rel);
  if (!I.accept.load(std::memory_order_acquire)) {
    I.tappers.fetch_sub(1, std::memory_order_release);
    return;
  }

  std::size_t off = 0;
  while (off < n) {
    const std::size_t take = std::min(n - off, kBasebandChunkMax);
    BasebandChunk *c = I.tap_ring->write_slot();
    if (!c) {
      // Audio-only backpressure valve: drop the rest of this chunk, never wait for the worker or touch video.
      I.tap_drops.fetch_add(n - off, std::memory_order_relaxed);
      I.tap_overflow_events.fetch_add(1, std::memory_order_relaxed);
      I.tap_gap = true;
      break;
    }
    std::memcpy(c->samples, samples + off, take * sizeof(float));
    c->frames = static_cast<std::uint32_t>(take);
    c->gap = discontinuity || I.tap_gap;
    c->t_s = t_s + static_cast<double>(off) / sample_rate;
    c->fs = sample_rate;
    I.tap_gap = false;
    const bool was_empty = !I.tap_ring->has_data();
    I.tap_ring->commit(c);
    off += take;
    I.input_samples.fetch_add(take, std::memory_order_relaxed);
    I.input_chunks.fetch_add(1, std::memory_order_relaxed);
    I.last_tap_s.store(steady_now_s(), std::memory_order_relaxed);
    const double fill = static_cast<double>(I.tap_ring->queued_samples()) * 1000.0 / sample_rate;
    I.tap_ms.store(fill, std::memory_order_relaxed);
    atomic_max(I.tap_peak_ms, fill);
    if (was_empty) {
      I.wake.fetch_add(1, std::memory_order_release);
      I.wake.notify_one();
    }
  }
  I.tappers.fetch_sub(1, std::memory_order_release);
}

AudioStats AudioPipeline::stats() const {
  Impl &I = *_impl;
  std::lock_guard<std::mutex> lk(I.ctl);
  AudioStats s;
  s.enabled = I.enabled_view.load(std::memory_order_relaxed);
  s.running = I.running_view.load(std::memory_order_relaxed);
  s.carrier_hz = I.cfg_carrier.load(std::memory_order_relaxed);
  s.volume = I.cfg_volume.load(std::memory_order_relaxed);
  s.backend = I.output.backend();
  s.output_error = I.output.error();
  s.real_output = I.output.real_device();
  s.playing = I.out_state.playing();
  s.post_state = gate_state_name(static_cast<GateState>(I.post_state.load(std::memory_order_relaxed)));
  s.post_gain = I.post_gain.load(std::memory_order_relaxed);
  s.post_rms_db = I.post_rms_db.load(std::memory_order_relaxed);
  s.post_hf_ratio = I.post_hf_ratio.load(std::memory_order_relaxed);
  s.pulses_suppressed = I.pulses_suppressed.load(std::memory_order_relaxed);
  s.gate_state_changes = I.gate_state_changes.load(std::memory_order_relaxed);
  s.ai_state = AiPostStage::state_name(I.ai_state.load(std::memory_order_relaxed));
  s.ai_available = I.ai_available.load(std::memory_order_relaxed);
  s.ai_bypassed = I.ai_bypassed.load(std::memory_order_relaxed);
  s.ai_mix = I.ai_mix.load(std::memory_order_relaxed);
  s.ai_latency_ms = I.ai_latency_ms.load(std::memory_order_relaxed);
  s.ai_last_ms = I.ai_last_ms.load(std::memory_order_relaxed);
  s.ai_p99_ms = I.ai_p99_ms.load(std::memory_order_relaxed);
  s.ai_calls = I.ai_calls.load(std::memory_order_relaxed);
  s.ai_fallbacks = I.ai_fallbacks.load(std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lk2(I.info_mtx);
    s.ai_model_path = I.ai_model_path;
    s.ai_error = I.ai_error;
    s.noise_error = I.noise_error;
    s.noise_ai_error = I.noise_ai_error;
  }
  s.noise_profile_ready = I.noise_profile_ready.load(std::memory_order_relaxed);
  s.noise_capturing = I.noise_capturing.load(std::memory_order_relaxed);
  s.noise_analyzing = I.noise_analyzing.load(std::memory_order_relaxed);
  s.noise_active = I.noise_active.load(std::memory_order_relaxed);
  s.noise_capture_progress = I.noise_capture_progress.load(std::memory_order_relaxed);
  s.noise_latency_ms = I.noise_latency_ms.load(std::memory_order_relaxed);
  s.noise_mean_gain_db = I.noise_mean_gain_db.load(std::memory_order_relaxed);
  s.noise_ai_profile_ready = I.noise_ai_profile_ready.load(std::memory_order_relaxed);
  s.noise_ai_source_full = I.noise_ai_source_full.load(std::memory_order_relaxed);
  s.noise_ai_source_bytes = I.noise_ai_source_bytes.load(std::memory_order_relaxed);
  s.noise_ai_source_records = I.noise_ai_source_records.load(std::memory_order_relaxed);
  s.noise_ai_limit_bytes = I.noise_ai_limit_bytes.load(std::memory_order_relaxed);
  s.residual_active = I.residual_active.load(std::memory_order_relaxed);
  s.residual_expander_gain_db = I.residual_expander_gain_db.load(std::memory_order_relaxed);
  s.residual_limiter_gain_db = I.residual_limiter_gain_db.load(std::memory_order_relaxed);
  s.residual_input_rms_db = I.residual_input_rms_db.load(std::memory_order_relaxed);
  s.residual_output_rms_db = I.residual_output_rms_db.load(std::memory_order_relaxed);
  s.audio_record_active = I.audio_recorder.accepting();
  s.audio_record_busy = I.audio_recorder.busy();
  s.audio_record_frames = I.audio_recorder.recorded_frames();
  s.audio_record_dropped = I.audio_recorder.dropped_frames();
  s.audio_record_path = I.audio_recorder.output_path();
  s.audio_record_error = I.audio_recorder.error();
  {
    static const char *const states[] = {"off", "waiting", "warming", "active", "error"};
    const int sc = std::clamp(I.audiosep_state.load(std::memory_order_relaxed), 0, 4);
    s.audiosep_state = states[sc];
  }
  s.audiosep_available = I.audiosep_available.load(std::memory_order_relaxed);
  s.audiosep_latency_ms = I.audiosep_latency_ms.load(std::memory_order_relaxed);
  s.audiosep_last_ms = I.audiosep_last_ms.load(std::memory_order_relaxed);
  s.audiosep_p99_ms = I.audiosep_p99_ms.load(std::memory_order_relaxed);
  s.audiosep_calls = I.audiosep_calls.load(std::memory_order_relaxed);
  s.audiosep_fallbacks = I.audiosep_fallbacks.load(std::memory_order_relaxed);
  { std::lock_guard<std::mutex> lk(I.info_mtx); s.audiosep_error = I.audiosep_error; }
  s.tap_ms = I.tap_ms.load(std::memory_order_relaxed);
  s.tap_peak_ms = I.tap_peak_ms.load(std::memory_order_relaxed);
  s.pcm_ms = static_cast<double>(I.pcm_ring.fill_frames()) * 1000.0 / kPcmRate;
  s.pcm_peak_ms = I.pcm_peak_ms.load(std::memory_order_relaxed);
  s.target_ms = kTargetMs;
  s.device_latency_ms = I.out_state.latency_ms();
  s.ratio_ppm = I.ratio_ppm.load(std::memory_order_relaxed);
  s.load = I.load.load(std::memory_order_relaxed);
  s.audio_age_ms = I.out_state.age_ms();
  // RNNoise returns its synthesis one 480-frame frame behind the input. PcmRing timestamps are capture time, so
  // add the active 10 ms algorithm latency to the estimated age / A-V offset while the wet path is steady.
  if (s.ai_state == "active" && s.audio_age_ms >= 0.0) s.audio_age_ms += s.ai_latency_ms;
  if (s.noise_latency_ms > 0.0 && s.audio_age_ms >= 0.0) s.audio_age_ms += s.noise_latency_ms;
  if (s.audiosep_latency_ms > 0.0 && s.audio_age_ms >= 0.0) s.audio_age_ms += s.audiosep_latency_ms;
  const double last = I.last_tap_s.load(std::memory_order_relaxed);
  s.last_input_age_ms = last > 0.0 ? (steady_now_s() - last) * 1000.0 : -1.0;
  s.input_samples = I.input_samples.load(std::memory_order_relaxed);
  s.input_chunks = I.input_chunks.load(std::memory_order_relaxed);
  s.blocks = I.blocks.load(std::memory_order_relaxed);
  s.tap_drops = I.tap_drops.load(std::memory_order_relaxed);
  s.tap_overflow_events = I.tap_overflow_events.load(std::memory_order_relaxed);
  s.pcm_frames = I.pcm_frames.load(std::memory_order_relaxed);
  s.pcm_frames_played = I.out_state.pulled_frames();
  s.pcm_drops = I.pcm_drops.load(std::memory_order_relaxed);
  s.pcm_overflows = I.pcm_overflows.load(std::memory_order_relaxed);
  s.underruns = I.out_state.underruns();
  s.underrun_frames = I.out_state.underrun_frames();
  s.underrun_fade_outs = I.out_state.fade_outs();
  s.underrun_fade_ins = I.out_state.fade_ins();
  s.gap_fades = I.gap_fades.load(std::memory_order_relaxed);
  s.reanchors = I.reanchors.load(std::memory_order_relaxed);
  s.dropped_blocks = I.dropped_blocks.load(std::memory_order_relaxed);
  s.stream_resets = I.stream_resets.load(std::memory_order_relaxed);
  return s;
}
std::string AudioPipeline::status_json(double video_age_ms, std::uint64_t video_dropped,
                                       std::uint64_t video_decode_dropped) const {
  const AudioStats s = stats();
  const double av = (s.audio_age_ms >= 0.0 && video_age_ms >= 0.0) ? s.audio_age_ms - video_age_ms : -1.0;
  const char *state = !s.enabled ? "off" : !s.running ? "starting" : (s.last_input_age_ms >= 0.0 && s.last_input_age_ms < 2000.0) ? "streaming" : "waiting";
  std::ostringstream o;
  o << std::setprecision(10);
  o << "{\"enabled\":" << (s.enabled ? "true" : "false") << ",\"running\":" << (s.running ? "true" : "false")
    << ",\"state\":\"" << state << "\",\"backend\":" << json_quote(s.backend)
    << ",\"output_error\":" << json_quote(s.output_error) << ",\"real_output\":" << (s.real_output ? "true" : "false")
    << ",\"playing\":" << (s.playing ? "true" : "false") << ",\"carrier_hz\":" << s.carrier_hz
    << ",\"volume\":" << s.volume << ",\"block_frames\":" << kPcmBlockFrames << ",\"sample_rate\":" << kPcmRate
    << ",\"target_ms\":" << s.target_ms << ",\"device_latency_ms\":" << s.device_latency_ms
    << ",\"tap_ms\":" << s.tap_ms << ",\"tap_peak_ms\":" << s.tap_peak_ms
    << ",\"pcm_ms\":" << s.pcm_ms << ",\"pcm_peak_ms\":" << s.pcm_peak_ms
    << ",\"ratio_ppm\":" << s.ratio_ppm << ",\"load\":" << s.load
    << ",\"audio_age_ms\":" << s.audio_age_ms << ",\"video_age_ms\":" << video_age_ms
    << ",\"av_offset_ms\":" << av << ",\"last_input_age_ms\":" << s.last_input_age_ms
    << ",\"input_samples\":" << s.input_samples << ",\"input_chunks\":" << s.input_chunks
    << ",\"blocks\":" << s.blocks << ",\"tap_drops\":" << s.tap_drops
    << ",\"tap_overflow_events\":" << s.tap_overflow_events << ",\"pcm_frames\":" << s.pcm_frames
    << ",\"pcm_frames_played\":" << s.pcm_frames_played << ",\"pcm_drops\":" << s.pcm_drops
    << ",\"pcm_overflows\":" << s.pcm_overflows << ",\"underruns\":" << s.underruns
    << ",\"underrun_frames\":" << s.underrun_frames << ",\"underrun_fade_outs\":" << s.underrun_fade_outs
    << ",\"underrun_fade_ins\":" << s.underrun_fade_ins << ",\"gap_fades\":" << s.gap_fades
    << ",\"reanchors\":" << s.reanchors
    << ",\"dropped_blocks\":" << s.dropped_blocks << ",\"stream_resets\":" << s.stream_resets
    << ",\"post_state\":" << json_quote(s.post_state) << ",\"post_gain\":" << s.post_gain
    << ",\"post_rms_db\":" << s.post_rms_db << ",\"post_hf_ratio\":" << s.post_hf_ratio
    << ",\"pulses_suppressed\":" << s.pulses_suppressed << ",\"gate_state_changes\":" << s.gate_state_changes
    << ",\"ai_state\":" << json_quote(s.ai_state) << ",\"ai_available\":" << (s.ai_available ? "true" : "false")
    << ",\"ai_bypassed\":" << (s.ai_bypassed ? "true" : "false") << ",\"ai_mix\":" << s.ai_mix
    << ",\"ai_latency_ms\":" << s.ai_latency_ms << ",\"ai_last_ms\":" << s.ai_last_ms
    << ",\"ai_p99_ms\":" << s.ai_p99_ms << ",\"ai_calls\":" << s.ai_calls
    << ",\"ai_fallbacks\":" << s.ai_fallbacks << ",\"ai_error\":" << json_quote(s.ai_error)
    << ",\"noise_profile_ready\":" << (s.noise_profile_ready ? "true" : "false")
    << ",\"noise_capturing\":" << (s.noise_capturing ? "true" : "false")
    << ",\"noise_analyzing\":" << (s.noise_analyzing ? "true" : "false")
    << ",\"noise_active\":" << (s.noise_active ? "true" : "false")
    << ",\"noise_capture_progress\":" << s.noise_capture_progress
    << ",\"noise_latency_ms\":" << s.noise_latency_ms << ",\"noise_mean_gain_db\":" << s.noise_mean_gain_db
    << ",\"noise_error\":" << json_quote(s.noise_error)
    << ",\"noise_ai_profile_ready\":" << (s.noise_ai_profile_ready ? "true" : "false")
    << ",\"noise_ai_source_full\":" << (s.noise_ai_source_full ? "true" : "false")
    << ",\"noise_ai_source_bytes\":" << s.noise_ai_source_bytes
    << ",\"noise_ai_source_records\":" << s.noise_ai_source_records
    << ",\"noise_ai_limit_bytes\":" << s.noise_ai_limit_bytes
    << ",\"noise_ai_error\":" << json_quote(s.noise_ai_error)
    << ",\"residual_active\":" << (s.residual_active ? "true" : "false")
    << ",\"residual_expander_gain_db\":" << s.residual_expander_gain_db
    << ",\"residual_limiter_gain_db\":" << s.residual_limiter_gain_db
    << ",\"residual_input_rms_db\":" << s.residual_input_rms_db
    << ",\"residual_output_rms_db\":" << s.residual_output_rms_db
    << ",\"audio_record_active\":" << (s.audio_record_active ? "true" : "false")
    << ",\"audio_record_busy\":" << (s.audio_record_busy ? "true" : "false")
    << ",\"audio_record_frames\":" << s.audio_record_frames
    << ",\"audio_record_dropped\":" << s.audio_record_dropped
    << ",\"audio_record_path\":" << json_quote(s.audio_record_path)
    << ",\"audio_record_error\":" << json_quote(s.audio_record_error)
    << ",\"audiosep_state\":" << json_quote(s.audiosep_state)
    << ",\"audiosep_available\":" << (s.audiosep_available ? "true" : "false")
    << ",\"audiosep_latency_ms\":" << s.audiosep_latency_ms
    << ",\"audiosep_last_ms\":" << s.audiosep_last_ms << ",\"audiosep_p99_ms\":" << s.audiosep_p99_ms
    << ",\"audiosep_calls\":" << s.audiosep_calls << ",\"audiosep_fallbacks\":" << s.audiosep_fallbacks
    << ",\"audiosep_error\":" << json_quote(s.audiosep_error)

    << ",\"video_dropped\":" << video_dropped << ",\"video_decode_dropped\":" << video_decode_dropped << "}";
  return o.str();
}

}  // namespace arx::audio
