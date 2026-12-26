#include "audio_spectral.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace arx::audio {
namespace {
constexpr float kPiF = 3.14159265358979323846f;
constexpr char kProfileMagic[8] = {'P', 'R', 'X', 'N', 'O', 'I', '1', 0};

struct ProfileHeader {
  char magic[8];
  std::uint32_t version;
  std::uint32_t rate;
  std::uint32_t window;
  std::uint32_t hop;
  std::uint32_t fft;
  std::uint32_t bins;
  float quiet_fraction;
};

constexpr std::uint32_t kFftSize = 1024;

// Standalone radix-2 FFT. Used by the audio thread through the member wrapper and by the background capture
// analysis with its own private arrays (so the two threads never share scratch memory).
void fft_values(float *re, float *im, bool inverse) {
  constexpr std::uint32_t N = kFftSize;
  for (std::uint32_t i = 1, j = 0; i < N; ++i) {
    std::uint32_t bit = N >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      std::swap(re[i], re[j]);
      std::swap(im[i], im[j]);
    }
  }
  for (std::uint32_t len = 2; len <= N; len <<= 1) {
    const double ang = (inverse ? 2.0 : -2.0) * 3.14159265358979323846 / static_cast<double>(len);
    const float wlen_r = static_cast<float>(std::cos(ang));
    const float wlen_i = static_cast<float>(std::sin(ang));
    for (std::uint32_t i = 0; i < N; i += len) {
      float wr = 1.0f, wi = 0.0f;
      const std::uint32_t half = len >> 1;
      for (std::uint32_t j = 0; j < half; ++j) {
        const std::uint32_t u = i + j;
        const std::uint32_t v = u + half;
        const float tr = re[v] * wr - im[v] * wi;
        const float ti = re[v] * wi + im[v] * wr;
        re[v] = re[u] - tr;
        im[v] = im[u] - ti;
        re[u] += tr;
        im[u] += ti;
        const float nwr = wr * wlen_r - wi * wlen_i;
        wi = wr * wlen_i + wi * wlen_r;
        wr = nwr;
      }
    }
  }
  if (inverse) {
    const float inv = 1.0f / static_cast<float>(N);
    for (std::uint32_t i = 0; i < N; ++i) {
      re[i] *= inv;
      im[i] *= inv;
    }
  }
}
}  // namespace

SpectralNoiseReducer::SpectralNoiseReducer(std::uint32_t sample_rate) : _rate(sample_rate) {
  constexpr std::size_t kMaxCaptureSeconds = 1800;  // UI custom duration up to 30 min; clamp protects preallocated buffers
  const std::size_t reserve = static_cast<std::size_t>(_rate) * kMaxCaptureSeconds;
  _capture_samples.reserve(reserve);
  _job_samples.reserve(reserve);
  _dry_block.resize(4096);  // pipeline uses 960; room for future blocks without allocations
  for (std::uint32_t i = 0; i < kWindow; ++i)
    _window[i] = std::sqrt(0.5f - 0.5f * std::cos(2.0f * kPiF * static_cast<float>(i) / static_cast<float>(kWindow)));
  for (std::uint32_t i = kWindow; i < kFft; ++i) _window[i] = 0.0f;
  _gain_smooth.fill(1.0f);
  _analysis_thread = std::thread([this] { analysis_loop(); });
}

SpectralNoiseReducer::~SpectralNoiseReducer() {
  {
    std::lock_guard<std::mutex> lk(_job_mu);
    _quit = true;
  }
  _job_cv.notify_all();
  if (_analysis_thread.joinable()) _analysis_thread.join();
}

bool SpectralNoiseReducer::set_profile_path(const std::string &path) {
  _profile_path = path;
  _profile_ready = false;
  return path.empty() ? false : load_profile_file();
}

bool SpectralNoiseReducer::load_profile_file() {
  std::ifstream f(_profile_path, std::ios::binary);
  if (!f) return false;
  ProfileHeader h{};
  if (!f.read(reinterpret_cast<char *>(&h), sizeof(h))) return false;
  if (std::memcmp(h.magic, kProfileMagic, sizeof(kProfileMagic)) != 0 || h.version != 1 || h.rate != _rate ||
      h.window != kWindow || h.hop != kHop || h.fft != kFft || h.bins != kBins) {
    _error = "noise profile has an incompatible format";
    return false;
  }
  std::array<float, kBins> tmp{};
  if (!f.read(reinterpret_cast<char *>(tmp.data()), static_cast<std::streamsize>(tmp.size() * sizeof(float)))) return false;
  for (float v : tmp) {
    if (!(v >= 0.0f) || !std::isfinite(v)) {
      _error = "noise profile contains invalid values";
      return false;
    }
  }
  _profile = tmp;
  _profile_ready = true;
  return true;
}

bool SpectralNoiseReducer::save_profile_file(const std::array<float, kBins> &profile, std::string &error) const {
  if (_profile_path.empty()) return false;
  ProfileHeader h{};
  std::memcpy(h.magic, kProfileMagic, sizeof(kProfileMagic));
  h.version = 1;
  h.rate = _rate;
  h.window = kWindow;
  h.hop = kHop;
  h.fft = kFft;
  h.bins = kBins;
  h.quiet_fraction = 1.0f;
  std::ofstream f(_profile_path, std::ios::binary | std::ios::trunc);
  if (!f) {
    error = "could not write noise profile: " + _profile_path;
    return false;
  }
  f.write(reinterpret_cast<const char *>(&h), sizeof(h));
  f.write(reinterpret_cast<const char *>(profile.data()), static_cast<std::streamsize>(profile.size() * sizeof(float)));
  if (!f) {
    error = "noise profile write failed";
    return false;
  }
  return true;
}

bool SpectralNoiseReducer::start_capture(double seconds) {
  poll_analysis();  // adopt a finished result first, so a new capture can start immediately afterwards
  if (_analyzing.load(std::memory_order_acquire)) return false;
  if (!(seconds > 0.0)) seconds = 20.0;
  seconds = std::max(1.0, std::min(1800.0, seconds));
  _capture_samples.clear();
  _capture_target = static_cast<std::uint32_t>(seconds * static_cast<double>(_rate) + 0.5);
  if (_capture_target > _capture_samples.capacity())
    _capture_target = static_cast<std::uint32_t>(_capture_samples.capacity());
  _progress.store(0.0, std::memory_order_relaxed);
  _error.clear();
  _capturing.store(_capture_target > 0, std::memory_order_release);
  return _capture_target > 0;
}

void SpectralNoiseReducer::observe_raw(const float *pcm, std::uint32_t frames) {
  poll_analysis();  // analysis has finished: adopt it on the audio thread without waiting for the FFT work
  if (!_capturing.load(std::memory_order_acquire) || !pcm || frames == 0) return;
  const std::size_t left = static_cast<std::size_t>(_capture_target) - _capture_samples.size();
  const std::size_t take = std::min<std::size_t>(left, frames);
  if (take > 0) _capture_samples.insert(_capture_samples.end(), pcm, pcm + take);
  _progress.store(static_cast<double>(_capture_samples.size()) / static_cast<double>(_capture_target),
                  std::memory_order_relaxed);
  if (_capture_samples.size() < _capture_target) return;

  // Hand the full buffer to the background analyser and get the spare (pre-reserved) buffer back. This swap is
  // O(1), never allocates and never waits for FFT work.
  _capturing.store(false, std::memory_order_release);
  _analyzing.store(true, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lk(_job_mu);
    _job_samples.clear();
    _job_samples.swap(_capture_samples);
    _job_target = _capture_target;
    _job_pending = true;
  }
  _job_cv.notify_one();
}

void SpectralNoiseReducer::analysis_loop() {
  for (;;) {
    std::unique_lock<std::mutex> lock(_job_mu);
    _job_cv.wait(lock, [this] { return _quit || _job_pending; });
    if (_quit) return;
    _job_pending = false;

    const std::size_t n = _job_samples.size();
    std::array<float, kBins> profile{};
    std::string err;
    bool usable = false;
    if (n >= kWindow + 4 * kHop) {
      const std::size_t nframes = (n - kWindow) / kHop + 1;
      // Use every frame. A long capture is taken with only the VTX's background electrical noise around, so the
      // complete time-varying noise spectrum (including occasional louder bursts) is what we want to subtract.
      // The previous quietest-half rule under-estimated exactly those bursts and made the local denoiser weaker.
      std::vector<float> re(kFft), im(kFft);
      std::size_t used = 0;
      for (std::size_t fr = 0; fr < nframes; ++fr) {
        const float *x = _job_samples.data() + fr * kHop;
        for (std::uint32_t i = 0; i < kWindow; ++i) {
          re[i] = x[i] * _window[i];
          im[i] = 0.0f;
        }
        for (std::uint32_t i = kWindow; i < kFft; ++i) re[i] = im[i] = 0.0f;
        fft_values(re.data(), im.data(), false);
        for (std::uint32_t k = 0; k < kBins; ++k)
          profile[k] += re[k] * re[k] + im[k] * im[k];
        ++used;
      }      if (used > 0) {
        const float inv = 1.0f / static_cast<float>(used);
        for (float &v : profile) v = std::max(v * inv, 1.0e-18f);
        usable = true;
      } else {
        err = "background capture had no usable frames";
      }
    } else {
      err = "background capture was too short";
    }

    bool saved = false;
    if (usable) saved = save_profile_file(profile, err);
    _pending_ok = usable;  // a save error is a warning; the in-memory profile is still usable this run
    if (usable) _pending_profile = profile;
    _pending_error = err;
    if (!usable) (void)saved;
    _job_samples.clear();  // keep the buffer capacity for the next capture
    _result_ready.store(true, std::memory_order_release);
  }
}

bool SpectralNoiseReducer::poll_analysis() {
  if (!_result_ready.load(std::memory_order_acquire)) return false;
  std::lock_guard<std::mutex> lk(_job_mu);
  if (!_result_ready.exchange(false, std::memory_order_acq_rel)) return false;
  if (_pending_ok) {
    _profile = _pending_profile;
    _profile_ready = true;
    _gain_smooth.fill(1.0f);
  }
  _error = _pending_error;
  _analyzing.store(false, std::memory_order_release);
  return true;
}

void SpectralNoiseReducer::reset_wola() {
  _prev_hop.fill(0.0f);
  _tail.fill(0.0f);
  _gain_smooth.fill(1.0f);
  _mix = 0.0f;
  _warm = false;
  _last_mean_gain = 1.0f;
}
void SpectralNoiseReducer::fft(bool inverse) { fft_values(_re.data(), _im.data(), inverse); }
void SpectralNoiseReducer::process(float *pcm, std::uint32_t frames, bool enabled, float strength, float floor_gain) {
  if (!pcm || frames == 0) return;
  const bool want = enabled && _profile_ready && strength > 0.001f;
  if (!want && !_engaged) return;  // exact dry branch: no touch, no latency when off
  if (frames > _dry_block.size()) return;
  floor_gain = std::clamp(floor_gain, 0.02f, 1.0f);
  strength = std::clamp(strength, 0.0f, 4.0f);
  std::memcpy(_dry_block.data(), pcm, static_cast<std::size_t>(frames) * sizeof(float));

  if (want && !_engaged) {
    reset_wola();
    _engaged = true;
    _warm = true;  // first hop has no previous input: keep it dry, then crossfade to the valid wet output
  }
  const float mix_target = want ? 1.0f : 0.0f;

  for (std::uint32_t off = 0; off + kHop <= frames; off += kHop) {
    // Analysis frame = previous input hop + this hop. (The very first hop has a zero previous hop.)
    for (std::uint32_t i = 0; i < kHop; ++i) {
      const float a = _prev_hop[i] * _window[i];
      _frame[i] = a;
      _re[i] = a;
      _im[i] = 0.0f;
      const float b = _dry_block[off + i] * _window[kHop + i];
      _frame[kHop + i] = b;
      _re[kHop + i] = b;
      _im[kHop + i] = 0.0f;
    }
    for (std::uint32_t i = kWindow; i < kFft; ++i) _re[i] = _im[i] = 0.0f;
    fft(false);

    // Per-bin power subtraction with a gain floor and temporal smoothing. DC and Nyquist get one shared gain.
    double mean = 0.0;
    for (std::uint32_t k = 0; k < kBins; ++k) {
      const float p = _re[k] * _re[k] + _im[k] * _im[k];
      float g = 1.0f;
      if (_profile_ready) {
        const float r = strength * _profile[k] / (p + 1.0e-20f);
        g = r >= 1.0f ? 0.0f : std::sqrt(1.0f - r);
        if (g < floor_gain) g = floor_gain;
      }
      _gain_smooth[k] = 0.6f * _gain_smooth[k] + 0.4f * g;
      const float gs = _gain_smooth[k];
      mean += gs;
      _re[k] *= gs;
      _im[k] *= gs;
      if (k > 0 && k < kBins - 1) {
        const std::uint32_t k2 = kFft - k;
        _re[k2] *= gs;
        _im[k2] *= gs;
      }
    }
    _last_mean_gain = static_cast<float>(mean / static_cast<double>(kBins));
    fft(true);
    // Smooth switch once per hop: first hop stays dry; next ramps to 50%, then 100% wet. Going off fades the
    // other way. sqrt-Hann analysis + sqrt-Hann synthesis gives perfect reconstruction on 50% overlap.
    if (_warm) {
      _warm = false;
      _mix = 0.0f;
    } else if (_mix < mix_target) {
      _mix = std::min(mix_target, _mix + 0.5f);
    } else if (_mix > mix_target) {
      _mix = std::max(mix_target, _mix - 0.5f);
    }
    const float m = _mix;
    for (std::uint32_t i = 0; i < kHop; ++i) {
      const float s0 = _re[i] * _window[i];
      const float s1 = _re[kHop + i] * _window[kHop + i];
      const float out = _tail[i] + s0;
      _tail[i] = s1;
      _prev_hop[i] = _dry_block[off + i];
      pcm[off + i] = _dry_block[off + i] * (1.0f - m) + out * m;
    }
  }
  if (!want && _mix <= 0.0001f) _engaged = false;
}

}  // namespace arx::audio
