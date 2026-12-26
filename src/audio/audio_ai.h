// Local Play RX additions: optional, local-only RNNoise post-stage for the independent audio worker.
//
// RNNoise runs at the pipeline's native 48 kHz mono rate in 480-sample (10 ms) frames. The upstream model output
// is one frame behind its input (10 ms algorithm latency). Off/wet=0 takes a branch that never touches the samples.
// Model switching and gate/state bypass use a zero-crossing fade (fade out, switch at zero, fade in), never a hard
// cut. The model is loaded before the worker's steady-state loop; the real-time path only uses pre-sized buffers.
#pragma once

#include "audio_post.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace arx::audio {

// Low-level RNNoise wrapper. The model bytes stay alive for the whole lifetime (RNNoise points into them).
class RNNoiseDenoiser {
 public:
  RNNoiseDenoiser();
  ~RNNoiseDenoiser();
  RNNoiseDenoiser(const RNNoiseDenoiser &) = delete;
  RNNoiseDenoiser &operator=(const RNNoiseDenoiser &) = delete;

  bool load_model(const std::string &path, std::string &error);
  bool ready() const { return _state != nullptr; }
  void reset();  // restores the post-init RNN/STFT state without allocating
  // Process exactly 480 normalized mono floats. in and out may be the same pointer.
  void process_frame(const float *in, float *out);
  static constexpr std::uint32_t frame_frames = 480;
  static constexpr std::uint32_t latency_frames = 480;  // empirical / upstream demo discards the first frame

 private:
  std::vector<std::uint8_t> _pristine;
  void *_file = nullptr;   // FILE* kept alive for the loaded model
  void *_model = nullptr;  // RNNModel*, owned
  void *_state = nullptr;  // DenoiseState*, owned
  std::array<float, frame_frames> _scaled_in{};
  std::array<float, frame_frames> _scaled_out{};
};

struct AiMetrics {
  std::string state = "off";  // off / unavailable / active / warming / switching / auto_bypass / bypassed
  bool bypassed = true;
  bool available = false;
  std::string error;
  double mix = 1.0;
  double latency_ms = 10.0;
  double last_ms = 0.0;
  double p99_ms = 0.0;
  std::uint64_t calls = 0;
  std::uint64_t fallbacks = 0;
};

// Finds the runtime weights file. PLAYRX_RNNOISE_MODEL overrides; otherwise it looks next to the executable (where
// CMake/the installer puts rnnoise_weights.bin), with a source-tree fallback for development runs.
std::string find_rnnoise_model();

class AiPostStage {
 public:
  explicit AiPostStage(std::uint32_t sample_rate = 48000);
  ~AiPostStage() = default;
  AiPostStage(const AiPostStage &) = delete;
  AiPostStage &operator=(const AiPostStage &) = delete;

  bool init(const std::string &model_path);
  bool available() const { return _available.load(std::memory_order_relaxed); }
  const std::string &init_error() const { return _error; }
  std::string model_path() const { return _model_path; }

  void reset();
  // A baseband gap: forget the model's temporal state and begin again from Off/clean (the gate handles the fade).
  void on_discontinuity();
  // frames must be a multiple of 480; all buffers are pre-allocated. gate_state is the pure-DSP state for this block.
  void process(float *pcm, std::uint32_t frames, const AudioPostConfig &cfg, GateState gate_state);
  AiMetrics metrics() const;
  int report_state() const { return _state_code.load(std::memory_order_relaxed); }
  static const char *state_name(int report_state);
  std::uint64_t calls() const { return _calls.load(std::memory_order_relaxed); }
  std::uint64_t fallbacks() const { return _fallbacks.load(std::memory_order_relaxed); }
  std::uint32_t last_us() const { return _last_us.load(std::memory_order_relaxed); }
  double p99_us_public() const { return p99_us(); }
  float mix_used() const { return _mix_used.load(std::memory_order_relaxed); }

 private:
  enum class Phase : std::uint8_t { Steady, FadeOut, Warmup, FadeIn };
  enum StateCode : int { Off, Unavailable, Active, Warming, Switching, AutoBypass, Bypassed };
  static constexpr std::uint32_t kFrame = 480;
  static constexpr std::uint32_t kAiFadeFrames = 480;  // fixed 10 ms fade out and fade in

  std::uint32_t _rate = 48000;
  RNNoiseDenoiser _rn;
  bool _rn_ready = false;
  std::string _error;
  std::string _model_path;
  std::atomic<bool> _available{false};

  AiMode _active = AiMode::Off;   // algorithm currently producing output
  AiMode _last_configured = AiMode::Off;
  Phase _phase = Phase::Steady;
  std::uint32_t _phase_pos = 0;
  float _mix_current = 1.0f;
  std::vector<float> _dry_line;  // 480-frame delay line for dry, aligned with RNNoise's output latency
  std::uint32_t _dry_pos = 0;
  std::array<float, kFrame> _wet{};
  bool _bypass_latched = false;
  std::uint32_t _bypass_retry_blocks = 0;
  std::uint32_t _last_timeout_us = 0;

  std::atomic<std::uint64_t> _calls{0};
  std::atomic<std::uint64_t> _fallbacks{0};
  std::atomic<std::uint32_t> _last_us{0};
  std::atomic<std::uint32_t> _state_code{Off};
  std::atomic<float> _mix_used{1.0f};
  static constexpr std::uint32_t kHist = 128;
  std::array<std::atomic<std::uint32_t>, kHist> _hist{};
  std::atomic<std::uint64_t> _hist_count{0};

  void advance_rn(float *pcm, float mix_start, float mix_end, float gain_start, float gain_end,
                  std::uint64_t &network_us);
  void advance_warmup(float *pcm, std::uint64_t &network_us);
  void reset_rn_stream();
  void reset_dry_line();
  void store_latency(std::uint32_t us);
  void update_state_code(const AudioPostConfig &cfg, GateState gate_state);
  double p99_us() const;
};

}  // namespace arx::audio
