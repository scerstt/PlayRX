#include "audio_ai.h"

#include "rnnoise.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace arx::audio {
namespace {
std::filesystem::path executable_dir() {
#ifdef _WIN32
  wchar_t buf[4096];
  const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  if (n > 0 && n < std::size(buf)) return std::filesystem::path(buf).parent_path();
#elif defined(__linux__)
  char buf[4096];
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n > 0) {
    buf[n] = '\0';
    return std::filesystem::path(buf).parent_path();
  }
#endif
  return {};
}

bool regular_file(const std::filesystem::path &p) {
  std::error_code ec;
  return !p.empty() && std::filesystem::is_regular_file(p, ec);
}

}  // namespace

std::string find_rnnoise_model() {
  if (const char *env = std::getenv("PLAYRX_RNNOISE_MODEL")) {
    const std::filesystem::path p(env);
    if (regular_file(p)) return p.string();
  }
  std::vector<std::filesystem::path> candidates;
  const auto dir = executable_dir();
  if (!dir.empty()) {
    candidates.push_back(dir / "rnnoise_weights.bin");
    candidates.push_back(dir / "third_party" / "rnnoise" / "weights_blob.bin");
    candidates.push_back(dir / ".." / "third_party" / "rnnoise" / "weights_blob.bin");
    candidates.push_back(dir / ".." / ".." / "third_party" / "rnnoise" / "weights_blob.bin");
  }
  std::error_code ec;
  const auto cwd = std::filesystem::current_path(ec);
  if (!ec) {
    candidates.push_back(cwd / "rnnoise_weights.bin");
    candidates.push_back(cwd / "third_party" / "rnnoise" / "weights_blob.bin");
    candidates.push_back(cwd / ".." / "third_party" / "rnnoise" / "weights_blob.bin");
  }
  for (const auto &p : candidates) {
    if (regular_file(p)) return p.string();
  }
  return {};
}

RNNoiseDenoiser::RNNoiseDenoiser() = default;

RNNoiseDenoiser::~RNNoiseDenoiser() {
  if (_state) rnnoise_destroy(static_cast<DenoiseState *>(_state));
  if (_model) rnnoise_model_free(static_cast<RNNModel *>(_model));
  if (_file) std::fclose(static_cast<std::FILE *>(_file));
}

bool RNNoiseDenoiser::load_model(const std::string &path, std::string &error) {
  if (_state) {
    rnnoise_destroy(static_cast<DenoiseState *>(_state));
    _state = nullptr;
  }
  if (_model) {
    rnnoise_model_free(static_cast<RNNModel *>(_model));
    _model = nullptr;
  }
  if (_file) {
    std::fclose(static_cast<std::FILE *>(_file));
    _file = nullptr;
  }
  _pristine.clear();

  std::FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) {
    error = "RNNoise model not found: " + path;
    return false;
  }
  _file = f;
  // Use the FILE* loader (not from_buffer): upstream's from_buffer leaves RNNModel::file uninitialized, and its
  // model_free then fclose()s that garbage pointer. Keeping the file open also matches the upstream ownership docs.
  _model = rnnoise_model_from_file(f);
  if (!_model) {
    error = "could not read RNNoise model: " + path;
    std::fclose(f);
    _file = nullptr;
    return false;
  }
  _state = rnnoise_create(static_cast<RNNModel *>(_model));
  if (!_state) {
    error = "RNNoise could not initialize its state from the model (incompatible weights?)";
    rnnoise_model_free(static_cast<RNNModel *>(_model));
    _model = nullptr;
    std::fclose(f);
    _file = nullptr;
    return false;
  }
  const int bytes = rnnoise_get_size();
  if (bytes <= 0) {
    error = "RNNoise returned an invalid state size";
    rnnoise_destroy(static_cast<DenoiseState *>(_state));
    _state = nullptr;
    rnnoise_model_free(static_cast<RNNModel *>(_model));
    _model = nullptr;
    std::fclose(f);
    _file = nullptr;
    return false;
  }
  _pristine.resize(static_cast<std::size_t>(bytes));
  std::memcpy(_pristine.data(), _state, static_cast<std::size_t>(bytes));
  return true;
}
void RNNoiseDenoiser::reset() {
  if (_state && _pristine.size() == static_cast<std::size_t>(rnnoise_get_size())) {
    std::memcpy(_state, _pristine.data(), _pristine.size());
  }
}

void RNNoiseDenoiser::process_frame(const float *in, float *out) {
  if (!_state || !in || !out) return;
  // RNNoise operates on 16-bit-scale floats (demo feeds raw int16 values as float), while our PCM is -1..1.
  for (std::uint32_t i = 0; i < frame_frames; ++i) _scaled_in[i] = in[i] * 32768.0f;
  rnnoise_process_frame(static_cast<DenoiseState *>(_state), _scaled_out.data(), _scaled_in.data());
  for (std::uint32_t i = 0; i < frame_frames; ++i) out[i] = _scaled_out[i] / 32768.0f;
}

AiPostStage::AiPostStage(std::uint32_t sample_rate) : _rate(sample_rate), _dry_line(kFrame, 0.0f) {
  for (auto &h : _hist) h.store(0, std::memory_order_relaxed);
}

bool AiPostStage::init(const std::string &model_path) {
  _error.clear();
  _model_path = model_path.empty() ? find_rnnoise_model() : model_path;
  if (_model_path.empty()) {
    _error = "RNNoise weights not found (looked next to the executable for rnnoise_weights.bin)";
    _available.store(false, std::memory_order_relaxed);
    return false;
  }
  if (!_rn.load_model(_model_path, _error)) {
    _available.store(false, std::memory_order_relaxed);
    return false;
  }
  _rn_ready = true;
  _available.store(true, std::memory_order_relaxed);
  reset();
  return true;
}

void AiPostStage::reset() {
  if (_rn.ready()) _rn.reset();
  reset_dry_line();
  _active = AiMode::Off;
  _last_configured = AiMode::Off;
  _phase = Phase::Steady;
  _phase_pos = 0;
  _mix_current = 1.0f;
  _bypass_latched = false;
  _bypass_retry_blocks = 0;
  _last_timeout_us = 0;
  _calls.store(0, std::memory_order_relaxed);
  _fallbacks.store(0, std::memory_order_relaxed);
  _last_us.store(0, std::memory_order_relaxed);
  _state_code.store(Off, std::memory_order_relaxed);
  _mix_used.store(1.0f, std::memory_order_relaxed);
  _hist_count.store(0, std::memory_order_relaxed);
  for (auto &h : _hist) h.store(0, std::memory_order_relaxed);
}

void AiPostStage::reset_dry_line() {
  std::fill(_dry_line.begin(), _dry_line.end(), 0.0f);
  _dry_pos = 0;
}

void AiPostStage::reset_rn_stream() {
  _rn.reset();
  reset_dry_line();
}

void AiPostStage::on_discontinuity() {
  if (_rn.ready()) _rn.reset();
  reset_dry_line();
  _active = AiMode::Off;
  _phase = Phase::Steady;
  _phase_pos = 0;
  _mix_current = 1.0f;
  // keep _bypass_latched: an auto-bypassed model must not silently retry on every packet gap.
}

void AiPostStage::advance_warmup(float *pcm, std::uint64_t &network_us) {
  const auto t0 = std::chrono::steady_clock::now();
  _rn.process_frame(pcm, _wet.data());  // fresh-state output is the 10 ms lookahead frame; discard it
  network_us += static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  // Keep the dry line aligned: its oldest entry is 480 frames behind the new input.
  for (std::uint32_t i = 0; i < kFrame; ++i) {
    _dry_line[_dry_pos] = pcm[i];
    _dry_pos = (_dry_pos + 1 == kFrame) ? 0 : _dry_pos + 1;
    pcm[i] = 0.0f;
  }
}

void AiPostStage::advance_rn(float *pcm, float mix_start, float mix_end, float gain_start, float gain_end,
                             std::uint64_t &network_us) {
  const auto t0 = std::chrono::steady_clock::now();
  _rn.process_frame(pcm, _wet.data());
  network_us += static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  const float inv = 1.0f / static_cast<float>(kFrame);
  for (std::uint32_t i = 0; i < kFrame; ++i) {
    const float t = static_cast<float>(i + 1) * inv;
    const float mix = mix_start + (mix_end - mix_start) * t;
    const float gain = gain_start + (gain_end - gain_start) * t;
    const float in = pcm[i];
    const float dry_old = _dry_line[_dry_pos];
    _dry_line[_dry_pos] = in;
    _dry_pos = (_dry_pos + 1 == kFrame) ? 0 : _dry_pos + 1;
    pcm[i] = (dry_old * (1.0f - mix) + _wet[i] * mix) * gain;
  }
}

void AiPostStage::store_latency(std::uint32_t us) {
  _last_us.store(us, std::memory_order_relaxed);
  const std::uint64_t n = _hist_count.fetch_add(1, std::memory_order_relaxed);
  _hist[static_cast<std::size_t>(n % kHist)].store(us, std::memory_order_relaxed);
}

double AiPostStage::p99_us() const {
  const std::uint64_t total = _hist_count.load(std::memory_order_relaxed);
  const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::uint64_t>(total, kHist));
  if (!n) return 0.0;
  std::array<std::uint32_t, kHist> a{};
  for (std::uint32_t i = 0; i < n; ++i) a[i] = _hist[i].load(std::memory_order_relaxed);
  std::sort(a.begin(), a.begin() + n);
  const std::uint32_t k = static_cast<std::uint32_t>(std::ceil(0.99 * static_cast<double>(n))) - 1;
  return static_cast<double>(a[k]);
}

void AiPostStage::update_state_code(const AudioPostConfig &cfg, GateState gate_state) {
  StateCode sc = Off;
  if (cfg.ai_mode == AiMode::Off || cfg.ai_mode == AiMode::AudioSep || cfg.ai_mix <= 0.0001f) {
    sc = Off;
  } else if (cfg.ai_mode == AiMode::Gtcrn || (cfg.ai_mode == AiMode::RNNoise && !_available.load())) {
    sc = Unavailable;
  } else if (_bypass_latched) {
    sc = AutoBypass;
  } else if (cfg.ai_only_normal && gate_state != GateState::Normal) {
    sc = Bypassed;
  } else if (_phase == Phase::Warmup) {
    sc = Warming;
  } else if (_phase == Phase::FadeOut || _phase == Phase::FadeIn) {
    sc = Switching;
  } else if (_active == AiMode::RNNoise) {
    sc = Active;
  }
  _state_code.store(sc, std::memory_order_relaxed);
}

void AiPostStage::process(float *pcm, std::uint32_t frames, const AudioPostConfig &cfg_in, GateState gate_state) {
  if (!pcm || frames == 0) return;
  AudioPostConfig cfg = cfg_in;
  normalize(cfg);
  if (cfg.ai_mode != _last_configured || cfg.ai_timeout_us != _last_timeout_us) {
    _last_configured = cfg.ai_mode;
    _last_timeout_us = cfg.ai_timeout_us;
    _bypass_latched = false;
    _bypass_retry_blocks = 0;
  }
  if (_bypass_latched) {
    // A transient over-budget block must not permanently disable the model: retry after ~5 s of audio blocks.
    if (_bypass_retry_blocks > 0) {
      --_bypass_retry_blocks;
      if (_bypass_retry_blocks == 0) _bypass_latched = false;
    }
  }

  AiMode target = cfg.ai_mode;
  bool gate_blocks = false;
  if (target == AiMode::Gtcrn || target == AiMode::AudioSep || (target == AiMode::RNNoise && !_rn.ready())) target = AiMode::Off;
  if (_bypass_latched || cfg.ai_mix <= 0.0001f) target = AiMode::Off;
  if (cfg.ai_only_normal && gate_state != GateState::Normal) {
    gate_blocks = true;
    target = AiMode::Off;
  }
  (void)gate_blocks;

  std::uint64_t network_us = 0;
  for (std::uint32_t off = 0; off + kFrame <= frames; off += kFrame) {
    float *pcm_frame = pcm + off;
    if (_phase == Phase::Steady && target != _active) {
      _phase = Phase::FadeOut;
      _phase_pos = 0;
    }
    const float target_mix = cfg.ai_mix;
    switch (_phase) {
      case Phase::Steady:
        if (_active == AiMode::RNNoise) {
          const float ms = _mix_current;
          advance_rn(pcm_frame, ms, target_mix, 1.0f, 1.0f, network_us);
          _mix_current = target_mix;
        }
        // active Off: leave the pure-DSP block untouched (exact bypass branch, no multiply by 1).
        break;
      case Phase::FadeOut:
        if (_active == AiMode::RNNoise) {
          const float ms = _mix_current;
          // fade 1 -> 0 across one 480-sample frame. Last sample is exactly zero.
          advance_rn(pcm_frame, ms, target_mix, 1.0f, 0.0f, network_us);
          _mix_current = target_mix;
        } else if (_active == AiMode::Off) {
          const float inv = 1.0f / static_cast<float>(kFrame);
          for (std::uint32_t i = 0; i < kFrame; ++i) pcm_frame[i] *= 1.0f - static_cast<float>(i + 1) * inv;
        }
        _active = target;
        _phase_pos = 0;
        if (_active == AiMode::RNNoise) {
          reset_rn_stream();
          _mix_current = target_mix;
          _phase = Phase::Warmup;
        } else {
          _phase = Phase::FadeIn;
        }
        break;
      case Phase::Warmup:
        if (_active == AiMode::RNNoise) {
          advance_warmup(pcm_frame, network_us);
          _phase = Phase::FadeIn;
          _phase_pos = 0;
        } else {
          _phase = Phase::Steady;
        }
        break;
      case Phase::FadeIn:
        if (_active == AiMode::RNNoise) {
          const float ms = _mix_current;
          advance_rn(pcm_frame, ms, target_mix, 0.0f, 1.0f, network_us);
          _mix_current = target_mix;
        } else if (_active == AiMode::Off) {
          const float inv = 1.0f / static_cast<float>(kFrame);
          for (std::uint32_t i = 0; i < kFrame; ++i) pcm_frame[i] *= static_cast<float>(i + 1) * inv;
        }
        _phase = Phase::Steady;
        _phase_pos = 0;
        break;
    }
  }

  if (network_us > 0) {
    _calls.fetch_add(1, std::memory_order_relaxed);
    store_latency(static_cast<std::uint32_t>(std::min<std::uint64_t>(network_us, std::numeric_limits<std::uint32_t>::max())));
    if (network_us > cfg.ai_timeout_us && !_bypass_latched) {
      _bypass_latched = true;
      _bypass_retry_blocks = 250;  // 5 s of 20 ms blocks; then allow one retry (latches again if still late)
      _fallbacks.fetch_add(1, std::memory_order_relaxed);
      // Fallback is graceful: the target is now Off; the next steady-state subframe fades the AI output out to
      // the pure-DSP path. The current block has already been produced, so we do not corrupt the stream mid-block.
    }
  }
  _mix_used.store(_mix_current, std::memory_order_relaxed);
  update_state_code(cfg, gate_state);
}

const char *AiPostStage::state_name(int report_state) {
  switch (static_cast<StateCode>(report_state)) {
    case Off: return "off";
    case Unavailable: return "unavailable";
    case Active: return "active";
    case Warming: return "warming";
    case Switching: return "switching";
    case AutoBypass: return "auto_bypass";
    case Bypassed: return "bypassed";
  }
  return "off";
}
AiMetrics AiPostStage::metrics() const {
  AiMetrics m;
  m.available = _available.load(std::memory_order_relaxed);
  m.error = _error;
  m.mix = _mix_used.load(std::memory_order_relaxed);
  m.latency_ms = 1000.0 * static_cast<double>(RNNoiseDenoiser::latency_frames) / static_cast<double>(_rate);
  m.last_ms = static_cast<double>(_last_us.load(std::memory_order_relaxed)) / 1000.0;
  m.p99_ms = p99_us() / 1000.0;
  m.calls = _calls.load(std::memory_order_relaxed);
  m.fallbacks = _fallbacks.load(std::memory_order_relaxed);
  const int code = _state_code.load(std::memory_order_relaxed);
  switch (code) {
    case Off: m.state = "off"; break;
    case Unavailable: m.state = "unavailable"; break;
    case Active: m.state = "active"; break;
    case Warming: m.state = "warming"; break;
    case Switching: m.state = "switching"; break;
    case AutoBypass: m.state = "auto_bypass"; break;
    case Bypassed: m.state = "bypassed"; break;
    default: m.state = "off"; break;
  }
  m.bypassed = code != Active;
  return m;
}

}  // namespace arx::audio
