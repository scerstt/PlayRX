// Local Play RX additions: deterministic audio post-processing between the FM demodulator and the optional AI.
//
//   demodulated 48 kHz PCM -> pulse limiter (fast attack / slow release) -> noise & weak-signal gate -> [AI stage]
//
// The gate state machine is NORMAL / CRITICAL / MUTE. Healthy audio opens NORMAL; weak RMS, a high high-frequency
// ratio (hiss/static) or a failed carrier/video sidechain check closes the gate with hysteresis and hold. CRITICAL
// attenuates instead of muting. Every gain change is ramped over fade_ms. Nothing here touches video state.
#pragma once

#include <cstddef>
#include <cstdint>

namespace arx::audio {

enum class AiMode : std::uint8_t { Off = 0, RNNoise = 1, Gtcrn = 2, AudioSep = 3 };

enum class GateState : std::uint8_t { Normal = 0, Critical = 1, Mute = 2 };

const char *ai_mode_name(AiMode mode);
const char *gate_state_name(GateState state);

struct AudioPostConfig {
  // ---- pulse limiter ----
  bool pulse_enabled = true;
  float pulse_peak_ratio = 6.0f;  // peak / slow mean-absolute envelope
  float pulse_floor = 0.05f;      // absolute floor in normalized PCM
  float pulse_release_ms = 8.0f;  // gain recovery after a pulse (smooth crossfade back)
  float pulse_env_ms = 150.0f;    // slow reference envelope time constant

  // ---- hiss / weak-signal gate ----
  bool gate_enabled = false;  // off by default: this is only a transport-loss squelch now, never an audio-density gate
  float gate_rms_open_db = -48.0f;  // >= this and HF <= gate_hf_normal => healthy (NORMAL)
  float gate_rms_mute_db = -55.0f;  // <= this => bad (MUTE)
  float gate_hf_normal = 0.50f;     // first-difference energy / (2 * RMS^2): <= => healthy
  float gate_hf_mute = 0.85f;       // >= => bad
  float gate_critical_gain = 0.25f; // attenuation in CRITICAL (-12 dB)
  float gate_hold_ms = 80.0f;       // time a candidate state must persist before it is applied
  float fade_ms = 10.0f;            // gain ramps (also used by output underrun fades)
  bool gate_sidechain = true;       // a closed demod carrier or lost video lock counts as bad

  // ---- sampled-noise-profile spectral suppressor (primary noise reduction) ----
  bool noise_reduce = true;    // no profile => still exact dry; profile capture turns it on automatically
  float noise_strength = 1.5f; // over-subtraction factor alpha
  float noise_floor = 0.12f;   // minimum per-bin gain (about -18 dB)
  bool noise_ai_reduce = false;  // use the AI-learned noise profile source (independent of noise_reduce)
  bool noise_ai_record = false;  // record AI noise-estimate spectral features while AudioSep is active
  int noise_ai_max_mb = 500;     // maximum AI source store size, clamped to 1..500 MB per run
  // ---- optional post-spectral residual cleanup (only when audio_ai is Off and a profile source is active) ----
  bool residual_enabled = false;          // master switch for soft expander + makeup + peak limiter
  float residual_threshold_db = -48.0f;   // level below which the expander starts attenuating (dBFS, pre-expander)
  float residual_ratio = 2.0f;            // expansion ratio; 1.0 disables the expander
  float residual_max_cut_db = 18.0f;      // deepest expander attenuation (dB)
  float residual_attack_ms = 2.0f;        // envelope attack
  float residual_release_ms = 120.0f;     // envelope release
  float residual_makeup_db = 0.0f;        // overall makeup gain after the expander (0..18 dB)
  float residual_limiter_ceiling_db = -1.0f;  // peak limiter output ceiling (dBFS)
  float residual_limiter_release_ms = 60.0f;  // limiter gain recovery time

  // ---- optional AI post-stage (Off by default) ----
  AiMode ai_mode = AiMode::Off;
  float ai_mix = 1.0f;              // 0 = dry, 1 = fully denoised
  bool ai_only_normal = true;       // only run the AI while the gate state is NORMAL
  std::uint32_t ai_timeout_us = 5000;  // per 20 ms block soft deadline for the RNNoise call
};

// Clamp every value to the valid range; invalid enum values become Off. Used by the engine and by the worker.
void normalize(AudioPostConfig &cfg);
bool same_post_config(const AudioPostConfig &a, const AudioPostConfig &b);

// All state is single-threaded on the audio worker. process() does no allocation and never waits.
class PostProcessor {
 public:
  explicit PostProcessor(double sample_rate = 48000.0);
  void reset();
  // A stream/gap/discontinuity: fade in the next audio from zero (after the caller has appended any fade-out tail).
  void on_discontinuity();
  void process(float *pcm, std::size_t frames, const AudioPostConfig &cfg, bool sidechain_ok);

  GateState state() const { return _state; }
  float gain() const { return _gain; }
  float last_rms_db() const { return _last_rms_db; }
  float last_hf_ratio() const { return _last_hf_ratio; }
  std::uint64_t pulses() const { return _pulses; }
  std::uint64_t state_changes() const { return _state_changes; }

 private:
  double _fs;
  GateState _state = GateState::Critical;
  GateState _candidate = GateState::Critical;
  double _candidate_ms = 0.0;
  std::uint64_t _state_changes = 0;

  bool _has_processed = false;
  float _gain = 0.0f;  // resets to Critical/zero so a new stream fades in after validation
  float _ramp_target = -1.0f;  // -1: recompute the target on the next process call
  float _ramp_step = 0.0f;
  std::uint32_t _ramp_left = 0;

  // pulse limiter
  float _pulse_env = 0.0f;
  bool _pulse_env_ready = false;
  float _pulse_gain = 1.0f;
  bool _pulse_active = false;
  std::uint64_t _pulses = 0;

  // gate features
  float _prev_sample = 0.0f;
  float _last_rms_db = -120.0f;
  float _last_hf_ratio = 0.0f;
};

}  // namespace arx::audio
