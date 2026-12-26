#include "audio_spectral.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>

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

// AI source store: a small fixed header followed by one averaged 513-bin PSD record per accepted AudioSep
// noise-estimate window. 500 MB is the hard cap; all metadata is in the header so a file is self-describing.
constexpr char kAiSourceMagic[8] = {'P', 'R', 'X', 'A', 'I', 'S', '1', 0};
struct AiSourceHeader {
  char magic[8];
  std::uint32_t version;
  std::uint32_t rate;
  std::uint32_t window;
  std::uint32_t hop;
  std::uint32_t fft;
  std::uint32_t bins;
  std::uint32_t record_bytes;
};
static_assert(sizeof(AiSourceHeader) == 36, "AI source header layout");
constexpr std::uint32_t kAiHeaderBytes = sizeof(AiSourceHeader);
constexpr std::uint32_t kAiRecordBytes = 513u * sizeof(float);
constexpr double kAiMinRecordRms = 1.0e-6;  // skip digital silence / gate-muted blocks when learning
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

std::string SpectralNoiseReducer::ai_error() const {
  std::lock_guard<std::mutex> lk(_ai_mu);
  return _ai_error;
}

bool SpectralNoiseReducer::load_ai_profile_file() {
  if (_ai_profile_path.empty()) return false;
  std::ifstream f(_ai_profile_path, std::ios::binary);
  if (!f) return false;
  ProfileHeader h{};
  if (!f.read(reinterpret_cast<char *>(&h), sizeof(h))) return false;
  if (std::memcmp(h.magic, kProfileMagic, sizeof(kProfileMagic)) != 0 || h.version != 1 || h.rate != _rate ||
      h.window != kWindow || h.hop != kHop || h.fft != kFft || h.bins != kBins)
    return false;
  std::array<float, kBins> tmp{};
  if (!f.read(reinterpret_cast<char *>(tmp.data()), static_cast<std::streamsize>(tmp.size() * sizeof(float)))) return false;
  for (float v : tmp) if (!(v >= 0.0f) || !std::isfinite(v)) return false;
  _ai_profile = tmp;
  return true;
}

bool SpectralNoiseReducer::save_ai_profile_file(const std::array<float, kBins> &profile, std::string &error) const {
  if (_ai_profile_path.empty()) return false;
  ProfileHeader h{};
  std::memcpy(h.magic, kProfileMagic, sizeof(kProfileMagic));
  h.version = 1;
  h.rate = _rate;
  h.window = kWindow;
  h.hop = kHop;
  h.fft = kFft;
  h.bins = kBins;
  h.quiet_fraction = 1.0f;
  std::ofstream f(_ai_profile_path, std::ios::binary | std::ios::trunc);
  if (!f) { error = "could not write AI noise profile: " + _ai_profile_path; return false; }
  f.write(reinterpret_cast<const char *>(&h), sizeof(h));
  f.write(reinterpret_cast<const char *>(profile.data()), static_cast<std::streamsize>(profile.size() * sizeof(float)));
  if (!f) { error = "AI noise profile write failed"; return false; }
  return true;
}

bool SpectralNoiseReducer::rebuild_ai_profile_from_source() {
  std::ifstream f(_ai_source_path, std::ios::binary);
  if (!f) return false;
  AiSourceHeader h{};
  if (!f.read(reinterpret_cast<char *>(&h), sizeof(h))) return false;
  if (std::memcmp(h.magic, kAiSourceMagic, sizeof(kAiSourceMagic)) != 0 || h.version != 1 || h.rate != _rate ||
      h.window != kWindow || h.hop != kHop || h.fft != kFft || h.bins != kBins || h.record_bytes != kAiRecordBytes)
    return false;
  std::array<double, kBins> sum{};
  std::array<float, kBins> rec{};
  std::uint64_t count = 0;
  while (f.read(reinterpret_cast<char *>(rec.data()), static_cast<std::streamsize>(rec.size() * sizeof(float)))) {
    for (std::uint32_t k = 0; k < kBins; ++k) {
      if (!(rec[k] >= 0.0f) || !std::isfinite(rec[k])) return false;
      sum[k] += static_cast<double>(rec[k]);
    }
    ++count;
  }
  if (count == 0) return false;
  const double inv = 1.0 / static_cast<double>(count);
  for (std::uint32_t k = 0; k < kBins; ++k) _ai_profile[k] = std::max(1.0e-18f, static_cast<float>(sum[k] * inv));
  _ai_sum = sum;
  _ai_records = count;
  return true;
}

bool SpectralNoiseReducer::set_ai_profile_paths(const std::string &profile_path, const std::string &source_path) {
  std::lock_guard<std::mutex> io(_ai_io_mu);
  std::lock_guard<std::mutex> lk(_ai_mu);
  _ai_profile_path = profile_path;
  _ai_source_path = source_path;
  _ai_profile.fill(0.0f);
  _ai_sum.fill(0.0);
  _ai_records = 0;
  _ai_ready.store(false, std::memory_order_release);
  _ai_source_bytes.store(0, std::memory_order_relaxed);
  _ai_source_records.store(0, std::memory_order_relaxed);
  _ai_source_full.store(false, std::memory_order_relaxed);
  _ai_source_valid.store(true, std::memory_order_relaxed);
  _ai_error.clear();
  if (_ai_profile_path.empty() || _ai_source_path.empty()) return false;

  bool source_ok = false;
  std::uint64_t source_records = 0;
  std::error_code ec;
  const std::uint64_t sz = static_cast<std::uint64_t>(std::filesystem::file_size(_ai_source_path, ec));
  if (!ec && sz >= kAiHeaderBytes) {
    std::ifstream sf(_ai_source_path, std::ios::binary);
    AiSourceHeader h{};
    if (sf.read(reinterpret_cast<char *>(&h), sizeof(h)) &&
        std::memcmp(h.magic, kAiSourceMagic, sizeof(kAiSourceMagic)) == 0 && h.version == 1 && h.rate == _rate &&
        h.window == kWindow && h.hop == kHop && h.fft == kFft && h.bins == kBins && h.record_bytes == kAiRecordBytes &&
        (sz - kAiHeaderBytes) % kAiRecordBytes == 0) {
      source_ok = true;
      source_records = (sz - kAiHeaderBytes) / kAiRecordBytes;
    }
  }
  if (!ec && sz > 0 && !source_ok) _ai_error = "AI noise source file is invalid; clear it to rebuild";
  _ai_source_valid.store(!(!ec && sz > 0 && !source_ok), std::memory_order_release);
  if (source_ok) {
    _ai_source_bytes.store(sz, std::memory_order_relaxed);
    _ai_source_records.store(source_records, std::memory_order_relaxed);
  }

  bool profile_ok = load_ai_profile_file();
  if (!profile_ok && source_ok && source_records > 0) profile_ok = rebuild_ai_profile_from_source();
  if (profile_ok) {
    _ai_ready.store(true, std::memory_order_release);
    if (_ai_records == 0) _ai_records = source_records > 0 ? source_records : 1;
    for (std::uint32_t k = 0; k < kBins; ++k) _ai_sum[k] = static_cast<double>(_ai_profile[k]) * static_cast<double>(_ai_records);
  }
  _ai_source_full.store(_ai_source_bytes.load(std::memory_order_relaxed) >=
                            static_cast<std::uint64_t>(_ai_limit_bytes.load(std::memory_order_relaxed)),
                        std::memory_order_relaxed);
  return profile_ok;
}

void SpectralNoiseReducer::set_ai_recording(bool enabled, std::uint32_t max_bytes) {
  _ai_record_enabled.store(enabled, std::memory_order_release);
  max_bytes = std::clamp<std::uint32_t>(max_bytes, 1u, 500u * 1024u * 1024u);
  _ai_limit_bytes.store(max_bytes, std::memory_order_relaxed);
  const std::uint64_t used = _ai_source_bytes.load(std::memory_order_relaxed);
  _ai_source_full.store(used >= static_cast<std::uint64_t>(max_bytes), std::memory_order_relaxed);
}

void SpectralNoiseReducer::observe_ai_noise(const float *noise, std::uint32_t frames) {
  if (!noise || frames < kWindow || !_ai_record_enabled.load(std::memory_order_acquire) ||
      _ai_source_path.empty() || _ai_source_full.load(std::memory_order_acquire) ||
      !_ai_source_valid.load(std::memory_order_acquire)) return;
  // Do not learn gate-muted digital silence; it would drag the average profile toward zero.
  double energy = 0.0;
  for (std::uint32_t i = 0; i < frames; ++i) energy += static_cast<double>(noise[i]) * static_cast<double>(noise[i]);
  if (std::sqrt(energy / static_cast<double>(frames)) < kAiMinRecordRms) return;

  // Average power spectrum over the same 960/hop-480 sqrt-Hann frames used by the manual capture. AudioSep
  // returns one 1 s noise-estimate window every 0.5 s; each accepted window becomes one source record.
  std::array<float, kFft> re{}, im{};
  std::array<float, kBins> psd{};
  std::uint32_t nframes = 0;
  for (std::uint32_t off = 0; off + kWindow <= frames; off += kHop, ++nframes) {
    for (std::uint32_t i = 0; i < kWindow; ++i) { re[i] = noise[off + i] * _window[i]; im[i] = 0.0f; }
    for (std::uint32_t i = kWindow; i < kFft; ++i) re[i] = im[i] = 0.0f;
    fft_values(re.data(), im.data(), false);
    for (std::uint32_t k = 0; k < kBins; ++k) psd[k] += re[k] * re[k] + im[k] * im[k];
  }
  if (nframes == 0) return;
  for (float &v : psd) v /= static_cast<float>(nframes);

  std::lock_guard<std::mutex> io(_ai_io_mu);
  if (!_ai_record_enabled.load(std::memory_order_acquire)) return;
  const std::uint32_t limit = _ai_limit_bytes.load(std::memory_order_relaxed);
  std::error_code ec;
  std::uint64_t sz = static_cast<std::uint64_t>(std::filesystem::file_size(_ai_source_path, ec));
  if (ec) sz = 0;  // missing file: create it below
  const std::uint64_t add = (sz == 0 ? kAiHeaderBytes : 0) + kAiRecordBytes;
  if (sz + add > static_cast<std::uint64_t>(limit)) {
    _ai_source_full.store(true, std::memory_order_release);
    return;
  }
  {
    std::ofstream f(_ai_source_path, std::ios::binary | std::ios::app);
    if (!f) {
      std::lock_guard<std::mutex> lk(_ai_mu);
      _ai_error = "could not open AI noise source for append";
      return;
    }
    if (sz == 0) {
      AiSourceHeader h{};
      std::memcpy(h.magic, kAiSourceMagic, sizeof(kAiSourceMagic));
      h.version = 1; h.rate = _rate; h.window = kWindow; h.hop = kHop; h.fft = kFft; h.bins = kBins;
      h.record_bytes = kAiRecordBytes;
      f.write(reinterpret_cast<const char *>(&h), sizeof(h));
    }
    f.write(reinterpret_cast<const char *>(psd.data()), static_cast<std::streamsize>(kAiRecordBytes));
    if (!f) {
      std::lock_guard<std::mutex> lk(_ai_mu);
      _ai_error = "AI noise source append failed";
      return;
    }
  }
  std::array<float, kBins> snapshot{};
  {
    std::lock_guard<std::mutex> lk(_ai_mu);
    for (std::uint32_t k = 0; k < kBins; ++k) _ai_sum[k] += static_cast<double>(psd[k]);
    ++_ai_records;
    const double inv = 1.0 / static_cast<double>(_ai_records);
    for (std::uint32_t k = 0; k < kBins; ++k) {
      snapshot[k] = std::max(1.0e-18f, static_cast<float>(_ai_sum[k] * inv));
      _ai_profile[k] = snapshot[k];
    }
    _ai_error.clear();
    _ai_ready.store(true, std::memory_order_release);
  }
  std::string error;
  if (!save_ai_profile_file(snapshot, error)) {
    std::lock_guard<std::mutex> lk(_ai_mu);
    _ai_error = error;
  }
  const std::uint64_t newsz = sz + add;
  _ai_source_bytes.store(newsz, std::memory_order_relaxed);
  _ai_source_records.store(newsz >= kAiHeaderBytes ? (newsz - kAiHeaderBytes) / kAiRecordBytes : 0,
                           std::memory_order_relaxed);
  _ai_source_full.store(newsz >= static_cast<std::uint64_t>(limit), std::memory_order_release);
}

bool SpectralNoiseReducer::clear_ai_source() {
  std::lock_guard<std::mutex> io(_ai_io_mu);
  std::lock_guard<std::mutex> lk(_ai_mu);
  bool ok = true;
  std::error_code ec;
  if (!_ai_source_path.empty()) {
    ec.clear();
    std::filesystem::remove(_ai_source_path, ec);
    if (ec) ok = false;
  }
  if (!_ai_profile_path.empty()) {
    ec.clear();
    std::filesystem::remove(_ai_profile_path, ec);
    if (ec) ok = false;
  }
  _ai_profile.fill(0.0f);
  _ai_sum.fill(0.0);
  _ai_records = 0;
  _ai_ready.store(false, std::memory_order_release);
  _ai_source_bytes.store(0, std::memory_order_relaxed);
  _ai_source_records.store(0, std::memory_order_relaxed);
  _ai_source_full.store(false, std::memory_order_relaxed);
  _ai_source_valid.store(true, std::memory_order_relaxed);
  _ai_error = ok ? std::string() : std::string("could not remove AI noise source files");
  return ok;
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
void SpectralNoiseReducer::process(float *pcm, std::uint32_t frames, bool enabled, float strength, float floor_gain,
                                   bool ai_enabled) {
  if (!pcm || frames == 0) return;
  std::array<float, kBins> ai_profile{};
  bool ai_available = false;
  if (ai_enabled || _engaged) {
    if (_ai_ready.load(std::memory_order_acquire)) {
      std::lock_guard<std::mutex> lk(_ai_mu);
      if (_ai_ready.load(std::memory_order_relaxed)) { ai_profile = _ai_profile; ai_available = true; }
    }
  }
  const bool manual_on = enabled && _profile_ready;
  const bool ai_on = ai_enabled && ai_available;
  const bool want = (manual_on || ai_on) && strength > 0.001f;
  if (!want && !_engaged) return;  // exact dry branch: no touch, no latency when off
  // While fading out after a switch-off, keep using the sources that were ready (as the original single-source
  // path did) so the open->closed transition stays a smooth crossfade. When both switches are on, the effective
  // profile is the per-bin maximum of two complete estimates: each bin is subtracted once, never twice.
  const bool apply_manual = manual_on || (!want && _profile_ready);
  const bool apply_ai = ai_on || (!want && ai_available);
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
      if (apply_manual || apply_ai) {
        float profile = 0.0f;
        if (apply_manual) profile = _profile[k];
        if (apply_ai && ai_profile[k] > profile) profile = ai_profile[k];
        const float r = strength * profile / (p + 1.0e-20f);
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
