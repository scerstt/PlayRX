#include "audio_post.h"

#include <algorithm>
#include <cmath>

namespace arx::audio {
namespace {

template <class T>
T finite_or(T v, T fallback) {
  return std::isfinite(static_cast<double>(v)) ? v : fallback;
}

float clampf(float v, float lo, float hi) {
  return std::max(lo, std::min(hi, finite_or(v, lo)));
}

}  // namespace

const char *ai_mode_name(AiMode mode) {
  switch (mode) {
    case AiMode::Off: return "off";
    case AiMode::RNNoise: return "rnnoise";
    case AiMode::Gtcrn: return "gtcrn";
    case AiMode::AudioSep: return "audiosep";
  }
  return "off";
}

const char *gate_state_name(GateState state) {
  switch (state) {
    case GateState::Normal: return "normal";
    case GateState::Critical: return "critical";
    case GateState::Mute: return "mute";
  }
  return "unknown";
}

void normalize(AudioPostConfig &c) {
  c.pulse_peak_ratio = clampf(c.pulse_peak_ratio, 1.25f, 32.0f);
  c.pulse_floor = clampf(c.pulse_floor, 0.0f, 0.5f);
  c.pulse_release_ms = clampf(c.pulse_release_ms, 0.5f, 200.0f);
  c.pulse_env_ms = clampf(c.pulse_env_ms, 5.0f, 5000.0f);

  c.gate_rms_mute_db = clampf(c.gate_rms_mute_db, -100.0f, -24.0f);
  c.gate_rms_open_db = clampf(c.gate_rms_open_db, -100.0f, -20.0f);
  if (c.gate_rms_open_db <= c.gate_rms_mute_db) c.gate_rms_open_db = c.gate_rms_mute_db + 1.0f;
  c.gate_hf_mute = clampf(c.gate_hf_mute, 0.05f, 2.0f);
  c.gate_hf_normal = clampf(c.gate_hf_normal, 0.0f, 2.0f);
  if (c.gate_hf_normal >= c.gate_hf_mute) c.gate_hf_normal = std::max(0.0f, c.gate_hf_mute - 0.05f);
  c.gate_critical_gain = clampf(c.gate_critical_gain, 0.0f, 1.0f);
  c.gate_hold_ms = clampf(c.gate_hold_ms, 0.0f, 5000.0f);
  c.fade_ms = clampf(c.fade_ms, 1.0f, 50.0f);
  c.noise_strength = clampf(c.noise_strength, 0.0f, 4.0f);
  c.noise_floor = clampf(c.noise_floor, 0.02f, 1.0f);
  if (c.noise_ai_max_mb < 1) c.noise_ai_max_mb = 1;
  if (c.noise_ai_max_mb > 500) c.noise_ai_max_mb = 500;
  c.residual_threshold_db = clampf(c.residual_threshold_db, -90.0f, -6.0f);
  c.residual_ratio = clampf(c.residual_ratio, 1.0f, 6.0f);
  c.residual_max_cut_db = clampf(c.residual_max_cut_db, 0.0f, 40.0f);
  c.residual_attack_ms = clampf(c.residual_attack_ms, 0.1f, 50.0f);
  c.residual_release_ms = clampf(c.residual_release_ms, 10.0f, 1000.0f);
  c.residual_makeup_db = clampf(c.residual_makeup_db, 0.0f, 18.0f);
  c.residual_limiter_ceiling_db = clampf(c.residual_limiter_ceiling_db, -24.0f, -0.1f);
  c.residual_limiter_release_ms = clampf(c.residual_limiter_release_ms, 1.0f, 1000.0f);
  c.ai_mix = clampf(c.ai_mix, 0.0f, 1.0f);
  if (static_cast<unsigned>(c.ai_mode) > static_cast<unsigned>(AiMode::AudioSep)) c.ai_mode = AiMode::Off;
  if (c.ai_timeout_us < 1) c.ai_timeout_us = 1;
  if (c.ai_timeout_us > 100000) c.ai_timeout_us = 100000;
}

bool same_post_config(const AudioPostConfig &a, const AudioPostConfig &b) {
  return a.pulse_enabled == b.pulse_enabled && a.pulse_peak_ratio == b.pulse_peak_ratio &&
         a.pulse_floor == b.pulse_floor && a.pulse_release_ms == b.pulse_release_ms &&
         a.pulse_env_ms == b.pulse_env_ms && a.gate_enabled == b.gate_enabled &&
         a.gate_rms_open_db == b.gate_rms_open_db && a.gate_rms_mute_db == b.gate_rms_mute_db &&
         a.gate_hf_normal == b.gate_hf_normal && a.gate_hf_mute == b.gate_hf_mute &&
         a.gate_critical_gain == b.gate_critical_gain && a.gate_hold_ms == b.gate_hold_ms &&
         a.fade_ms == b.fade_ms && a.gate_sidechain == b.gate_sidechain && a.ai_mode == b.ai_mode &&
         a.ai_mix == b.ai_mix && a.ai_only_normal == b.ai_only_normal && a.ai_timeout_us == b.ai_timeout_us &&
         a.noise_reduce == b.noise_reduce && a.noise_ai_reduce == b.noise_ai_reduce && a.noise_ai_record == b.noise_ai_record &&
         a.noise_ai_max_mb == b.noise_ai_max_mb && a.noise_strength == b.noise_strength && a.noise_floor == b.noise_floor &&
         a.residual_enabled == b.residual_enabled && a.residual_threshold_db == b.residual_threshold_db &&
         a.residual_ratio == b.residual_ratio && a.residual_max_cut_db == b.residual_max_cut_db &&
         a.residual_attack_ms == b.residual_attack_ms && a.residual_release_ms == b.residual_release_ms &&
         a.residual_makeup_db == b.residual_makeup_db && a.residual_limiter_ceiling_db == b.residual_limiter_ceiling_db &&
         a.residual_limiter_release_ms == b.residual_limiter_release_ms;
}
PostProcessor::PostProcessor(double sample_rate) : _fs(sample_rate > 0.0 ? sample_rate : 48000.0) { reset(); }

void PostProcessor::reset() {
  _state = GateState::Critical;
  _candidate = GateState::Critical;
  _candidate_ms = 0.0;
  _state_changes = 0;
  _has_processed = false;

  _gain = 0.0f;
  _ramp_target = -1.0f;
  _ramp_step = 0.0f;
  _ramp_left = 0;

  _pulse_env = 0.0f;
  _pulse_env_ready = false;
  _pulse_gain = 1.0f;
  _pulse_active = false;
  _pulses = 0;

  _prev_sample = 0.0f;
  _last_rms_db = -120.0f;
  _last_hf_ratio = 0.0f;
}

void PostProcessor::on_discontinuity() {
  // Fail open after a hole: reset the feature continuity, fade the new stream in from zero, then use the
  // carrier/video sidechain only to decide whether transport is really lost.
  _state = GateState::Normal;
  _candidate = _state;
  _candidate_ms = 0.0;

  _gain = 0.0f;
  _ramp_target = -1.0f;
  _ramp_step = 0.0f;
  _ramp_left = 0;

  _pulse_env = 0.0f;
  _pulse_env_ready = false;
  _pulse_gain = 1.0f;
  _pulse_active = false;
  _prev_sample = 0.0f;
}

void PostProcessor::process(float *pcm, std::size_t frames, const AudioPostConfig &raw_cfg, bool sidechain_ok) {
  if (!pcm || frames == 0) return;
  AudioPostConfig cfg = raw_cfg;
  normalize(cfg);

  // A: pulse limiter. A one-pole slow mean-absolute envelope is the reference. A fast peak above the threshold
  // immediately pulls the gain down to limit/peak; gain recovers smoothly over pulse_release_ms. This is a limiter
  // with soft release, not a hard clip, and adds no lookahead latency.
  if (cfg.pulse_enabled) {
    const float rel_alpha = static_cast<float>(1.0 - std::exp(-1.0 / (cfg.pulse_release_ms * 0.001 * _fs)));
    const float env_alpha = static_cast<float>(1.0 - std::exp(-1.0 / (cfg.pulse_env_ms * 0.001 * _fs)));
    const float floor_limit = cfg.pulse_floor;
    for (std::size_t i = 0; i < frames; ++i) {
      const float x = pcm[i];
      const float a = std::fabs(x);
      if (!_pulse_env_ready) {
        _pulse_env = a;
        _pulse_env_ready = true;
      }
      // Reference envelope: instant attack, slow release. The detection below uses the envelope from before this
      // sample, so a clean loud onset raises the reference at the same rate as the signal and is not mistaken for a
      // click; a transient over a low established background is limited before the envelope catches up.
      const bool have_reference = _pulse_env >= 1.0e-4f;
      float limit = floor_limit;
      if (have_reference) limit = std::max(floor_limit, _pulse_env * cfg.pulse_peak_ratio);
      bool attacked = false;
      if (have_reference && a > limit && a > 1.0e-9f) {
        const float g = limit / a;
        if (g < _pulse_gain) {
          _pulse_gain = g;
          attacked = true;
        }
      }
      float y = x * _pulse_gain;
      pcm[i] = y;
      if (attacked && !_pulse_active) {
        _pulse_active = true;
        ++_pulses;
      }
      if (_pulse_gain < 0.9995f) {
        _pulse_gain += (1.0f - _pulse_gain) * rel_alpha;
        if (_pulse_gain >= 0.9995f) {
          _pulse_gain = 1.0f;
          _pulse_active = false;
        }
      } else {
        _pulse_gain = 1.0f;
        _pulse_active = false;
      }
      if (a > _pulse_env) _pulse_env = a;
      else _pulse_env += (a - _pulse_env) * env_alpha;
    }
  } else {
    // Turning the limiter off is an exact bypass for this stage; re-arm the reference on the next enable.
    _pulse_env = 0.0f;
    _pulse_env_ready = false;
    _pulse_gain = 1.0f;
    _pulse_active = false;
  }

  // B: short-time features after the pulse limiter. The high-frequency ratio is a cheap first-difference
  // approximation: ~0 for bass tones, ~1 for full-band white noise. It detects hiss/static; low-frequency hum is
  // handled by the RMS and carrier/video sidechain criteria instead of being mistaken for "noise" on its own.
  double sx2 = 0.0, sd2 = 0.0;
  float prev = _prev_sample;
  for (std::size_t i = 0; i < frames; ++i) {
    const float x = pcm[i];
    const double d = static_cast<double>(x) - static_cast<double>(prev);
    sx2 += static_cast<double>(x) * static_cast<double>(x);
    sd2 += d * d;
    prev = x;
  }
  _prev_sample = prev;
  const double mean2 = sx2 / static_cast<double>(frames);
  _last_rms_db = static_cast<float>(10.0 * std::log10(mean2 + 1.0e-20));
  _last_hf_ratio = static_cast<float>(sd2 / (2.0 * sx2 + 1.0e-12));

  // The old RMS/HF gate is deliberately gone: on real FPV audio (where persistent hiss can be louder than quiet
  // speech) it locked MUTE and made normal pickup impossible. RMS/HF remain diagnostics only. When the user enables
  // the optional "Transport gate", it mutes only on a failed carrier/video sidechain and recovers as soon as the
  // sidechain is healthy again.
  const bool sc = !cfg.gate_sidechain || sidechain_ok;
  const bool healthy = sc;
  const bool bad = !sc;

  if (!cfg.gate_enabled) {
    _state = GateState::Normal;
    _candidate = _state;
    _candidate_ms = 0.0;
  }
  GateState desired = _state;
  if (cfg.gate_enabled) {
    if (_state == GateState::Normal) desired = bad ? GateState::Mute : GateState::Normal;
    else if (_state == GateState::Critical) desired = bad ? GateState::Mute : healthy ? GateState::Normal : GateState::Critical;
    else desired = bad ? GateState::Mute : GateState::Normal;
  }

  if (desired != _state) {
    if (desired != _candidate) {
      _candidate = desired;
      _candidate_ms = 0.0;
    }
    _candidate_ms += 1000.0 * static_cast<double>(frames) / _fs;
    if (_candidate_ms + 1.0e-9 >= cfg.gate_hold_ms) {
      _state = desired;
      ++_state_changes;
      _candidate = _state;
      _candidate_ms = 0.0;
    }
  } else {
    _candidate = _state;
    _candidate_ms = 0.0;
  }

  float target = 1.0f;
  if (cfg.gate_enabled) {
    target = _state == GateState::Normal ? 1.0f : _state == GateState::Critical ? cfg.gate_critical_gain : 0.0f;
  }
  if (!_has_processed) {
    _has_processed = true;
    if (!cfg.gate_enabled) {  // pure-DSP bypass: no start fade when the gate is explicitly off
      _gain = target;
      _ramp_target = target;
      _ramp_left = 0;
      _ramp_step = 0.0f;
    }
  }
  if (std::fabs(target - _ramp_target) > 1.0e-7f) {
    _ramp_target = target;
    const auto n = static_cast<std::uint32_t>(
        std::max<long long>(1, std::llround(cfg.fade_ms * _fs / 1000.0)));
    _ramp_left = n;
    _ramp_step = (target - _gain) / static_cast<float>(n);
  }
  for (std::size_t i = 0; i < frames; ++i) {
    if (_ramp_left > 0) {
      _gain += _ramp_step;
      if (--_ramp_left == 0) _gain = _ramp_target;
    } else {
      _gain = _ramp_target;
    }
    pcm[i] *= _gain;
  }
  if (_gain < 1.0e-7f) _gain = 0.0f;
}

}  // namespace arx::audio
