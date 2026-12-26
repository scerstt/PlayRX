// Local Play RX addition: optional post-spectral residual-noise cleanup.
//
// After manual/AI-profile spectral reduction and any selected AI stage (AudioSep or RNNoise), a zero-latency soft
// downward expander gently attenuates low-level residual noise. A manual makeup gain follows, then a feed-forward
// peak limiter guarantees samples stay under the configured ceiling. All parameters come from AudioPostConfig and
// can be changed live. Off or not allowed leaves the block bit-identical dry. Enabling/disabling crossfades over
// cfg.fade_ms.
#pragma once

#include "audio_post.h"

#include <array>
#include <cstdint>
#include <vector>

namespace arx::audio {

class ResidualEnhancer {
 public:
  explicit ResidualEnhancer(std::uint32_t sample_rate = 48000);

  // allowed is the caller's extra safety gate; the pipeline passes true for this explicitly switched user stage.
  // It runs after any AI mode, so residual processing applies to AudioSep/RNNoise output as well. In-place;
  // allocation-free in steady state. frames <= 4096.
  void process(float *pcm, std::uint32_t frames, const AudioPostConfig &cfg, bool allowed);
  void on_discontinuity();

  bool active() const { return _engaged && _mix > 0.001; }
  double latency_ms() const { return 0.0; }
  // Most recent block diagnostics. Gains are dB, <= 0. RMS values are dBFS of the stage input/output.
  double expander_gain_db() const { return _last_expander_gain_db; }
  double limiter_gain_db() const { return _last_limiter_gain_db; }
  double input_rms_db() const { return _last_input_rms_db; }
  double output_rms_db() const { return _last_output_rms_db; }

 private:
  std::uint32_t _rate = 48000;
  bool _engaged = false;
  double _mix = 0.0;
  bool _env_started = false;
  double _env_power = 0.0;      // smoothed squared amplitude of the post-spectral signal
  double _limiter_gain = 1.0;   // feed-forward gain, instant attack + smooth release
  std::vector<float> _dry_block;
  double _last_expander_gain_db = 0.0;
  double _last_limiter_gain_db = 0.0;
  double _last_input_rms_db = -120.0;
  double _last_output_rms_db = -120.0;
};

}  // namespace arx::audio
