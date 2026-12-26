#include "audio_residual.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace arx::audio {
namespace {

double one_pole_coeff(double ms, std::uint32_t rate) {
  if (!(ms > 0.0)) return 1.0;
  return 1.0 - std::exp(-1.0 / (ms * 0.001 * static_cast<double>(rate)));
}

double db_to_linear(double db) { return std::pow(10.0, db / 20.0); }

}  // namespace

ResidualEnhancer::ResidualEnhancer(std::uint32_t sample_rate) : _rate(sample_rate ? sample_rate : 48000) {
  _dry_block.resize(4096);
}

void ResidualEnhancer::on_discontinuity() {
  _env_started = false;
  _env_power = 0.0;
  _limiter_gain = 1.0;
}

void ResidualEnhancer::process(float *pcm, std::uint32_t frames, const AudioPostConfig &cfg, bool allowed) {
  if (!pcm || frames == 0) return;
  // Always measure the post-spectral input, even while bypassed, so the UI can show the residual level for tuning
  // a manual threshold. This read-only metering is the only work done while fully off.
  double input_energy = 0.0;
  for (std::uint32_t i = 0; i < frames; ++i) input_energy += static_cast<double>(pcm[i]) * static_cast<double>(pcm[i]);
  _last_input_rms_db = 10.0 * std::log10(input_energy / static_cast<double>(frames) + 1.0e-20);
  const bool want = allowed && cfg.residual_enabled;
  if (!want && !_engaged) {
    _last_expander_gain_db = 0.0;
    _last_limiter_gain_db = 0.0;
    _last_output_rms_db = _last_input_rms_db;
    return;
  }
  if (frames > _dry_block.size()) return;

  std::memcpy(_dry_block.data(), pcm, static_cast<std::size_t>(frames) * sizeof(float));
  if (want && !_engaged) {
    _engaged = true;
    _mix = 0.0;
    on_discontinuity();
  }

  const double threshold = std::clamp(static_cast<double>(cfg.residual_threshold_db), -90.0, -6.0);
  const double ratio = std::clamp(static_cast<double>(cfg.residual_ratio), 1.0, 6.0);
  const double max_cut = std::clamp(static_cast<double>(cfg.residual_max_cut_db), 0.0, 40.0);
  const double makeup_lin = db_to_linear(std::clamp(static_cast<double>(cfg.residual_makeup_db), 0.0, 18.0));
  const double ceiling_lin = db_to_linear(std::clamp(static_cast<double>(cfg.residual_limiter_ceiling_db), -24.0, -0.1));
  const double attack = one_pole_coeff(std::clamp(static_cast<double>(cfg.residual_attack_ms), 0.1, 50.0), _rate);
  const double release = one_pole_coeff(std::clamp(static_cast<double>(cfg.residual_release_ms), 10.0, 1000.0), _rate);
  const double limiter_release = one_pole_coeff(std::clamp(static_cast<double>(cfg.residual_limiter_release_ms), 1.0, 1000.0), _rate);
  const double fade_samples = std::max(1.0, static_cast<double>(cfg.fade_ms) * 0.001 * static_cast<double>(_rate));
  const double fade_step = 1.0 / fade_samples;
  constexpr double kKneeDb = 4.0;
  const double slope = ratio > 1.0001 ? 1.0 - 1.0 / ratio : 0.0;

  double output_energy = 0.0;
  double exp_gain_db_sum = 0.0;
  double min_limiter_gain = 1.0;

  for (std::uint32_t i = 0; i < frames; ++i) {
    const double dry = static_cast<double>(_dry_block[i]);

    // Envelope of the post-spectral signal (pre-expander). Power smoothing makes a soft, RMS-like detector.
    const double power = dry * dry;
    if (!_env_started) {
      _env_started = true;
      _env_power = power;
    } else if (power > _env_power) {
      _env_power += attack * (power - _env_power);
    } else {
      _env_power += release * (power - _env_power);
    }
    _env_power = std::max(0.0, _env_power);
    const double level_db = 10.0 * std::log10(_env_power + 1.0e-20);

    // Soft-knee downward expansion: below the threshold the gain falls as slope*(threshold - level),
    // bounded by max_cut; over the 4 dB knee it joins 0 dB continuously. Ratio=1 or max_cut=0 disables it.
    double attenuation_db = 0.0;
    if (slope > 0.0 && max_cut > 0.0) {
      const double low = threshold - 0.5 * kKneeDb;
      if (level_db <= low) {
        attenuation_db = slope * (threshold - level_db);
      } else if (level_db < threshold + 0.5 * kKneeDb) {
        const double x = level_db - low;
        attenuation_db = slope * (kKneeDb - x) * (kKneeDb - x) / (2.0 * kKneeDb);
      }
      attenuation_db = std::clamp(attenuation_db, 0.0, max_cut);
    }
    const double expander_gain = db_to_linear(-attenuation_db);

    // Makeup gain after the expander, then the zero-latency feed-forward limiter. The required gain is applied
    // immediately on peaks (no overshoot) and recovers smoothly with the configured release time.
    const double pre_limiter = dry * expander_gain * makeup_lin;
    const double peak = std::fabs(pre_limiter);
    const double target_gain = peak > ceiling_lin ? ceiling_lin / peak : 1.0;
    if (target_gain < _limiter_gain) _limiter_gain = target_gain;
    else _limiter_gain += limiter_release * (target_gain - _limiter_gain);
    _limiter_gain = std::clamp(_limiter_gain, 0.0, 1.0);
    const double wet = pre_limiter * _limiter_gain;

    if (want) _mix = std::min(1.0, _mix + fade_step);
    else _mix = std::max(0.0, _mix - fade_step);
    const double out = dry * (1.0 - _mix) + wet * _mix;
    pcm[i] = static_cast<float>(out);
    output_energy += out * out;
    exp_gain_db_sum -= attenuation_db;
    min_limiter_gain = std::min(min_limiter_gain, _limiter_gain);
  }

  _last_expander_gain_db = exp_gain_db_sum / static_cast<double>(frames);
  _last_limiter_gain_db = 20.0 * std::log10(std::max(min_limiter_gain, 1.0e-9));
  _last_output_rms_db = 10.0 * std::log10(output_energy / static_cast<double>(frames) + 1.0e-20);
  if (!want && _mix <= 0.0) {
    _engaged = false;
    _mix = 0.0;
  }
}

}  // namespace arx::audio
