#include "audio_drift.h"

#include <algorithm>
#include <cmath>

namespace arx::audio {

void DriftController::reset() {
  _was_playing = false;
  _in_high = false;
  _low_counted = false;
}

DriftDecision DriftController::on_block(double fill_ms, bool playing) {
  DriftDecision d;
  if (!playing) {
    // Waiting for the initial prefill or for an underrun re-prime: do not touch the audio clock.
    _was_playing = false;
    _in_high = false;
    _low_counted = false;
    return d;
  }
  if (!_was_playing) {
    // First block after the output started consuming at the target fill: start at unity until we can measure.
    _was_playing = true;
    _in_high = false;
    _low_counted = false;
    return d;
  }

  if (_in_high) {
    // Draining after a hard-high re-anchor: drop whole incoming blocks until fill is at target + deadband or less.
    if (fill_ms > _cfg.target_ms + _cfg.deadband_ms) {
      d.drop_block = true;
      return d;
    }
    _in_high = false;
  }

  if (fill_ms > _cfg.hard_high_ms) {
    // A burst, a stalled worker, or the output was paused: do not let latency creep up. Drop incoming audio only
    // and reset the fractional resampler (a truncated splice, never a timing change of the video).
    _in_high = true;
    d.drop_block = true;
    d.reanchor = true;
    return d;
  }

  if (fill_ms < _cfg.hard_low_ms && !_low_counted) {
    // The output callback will report an underrun and re-prime on its own; also reset the resampler once.
    _low_counted = true;
    d.reanchor = true;
  }
  if (fill_ms >= _cfg.target_ms) _low_counted = false;

  // Sign: too little audio in the ring -> play faster (more output frames per input frame), and the other way
  // around. Deadband suppresses constant speed changes on a normal jittery fill.
  const double error_ms = _cfg.target_ms - fill_ms;
  if (std::fabs(error_ms) <= _cfg.deadband_ms) {
    d.ratio = 1.0;
  } else {
    const double ppm = std::clamp(error_ms * _cfg.gain_ppm_per_ms, -_cfg.max_ppm, _cfg.max_ppm);
    d.ratio = 1.0 + ppm * 1e-6;
  }
  return d;
}

DriftResampler::DriftResampler() { _pending.reserve(4096); }

void DriftResampler::reset() {
  _pending.clear();
  _next_pos = 0.0;
  _pending_pts = 0.0;
}

void DriftResampler::process(const float *in, size_t n, double ratio, double first_pts_s, std::vector<float> &out,
                            std::vector<double> *out_pts) {
  if (n == 0) return;
  if (!(ratio > 0.5 && ratio < 2.0)) ratio = 1.0;  // defensive: the controller only sends 1 +/- 0.0025
  // ratio is output frames per input frame; _next_pos is an input-sample position, so advance by its inverse.
  const double step = 1.0 / ratio;
  if (_pending.empty()) _pending_pts = first_pts_s;
  _pending.insert(_pending.end(), in, in + n);

  for (;;) {
    const size_t i = static_cast<size_t>(std::floor(_next_pos));
    if (i + 2 >= _pending.size()) break;  // need samples i-1, i, i+1, i+2; there is no future block to borrow from
    const double t = _next_pos - static_cast<double>(i);
    const float p0 = i >= 1 ? _pending[i - 1] : _pending[i];
    const float p1 = _pending[i];
    const float p2 = _pending[i + 1];
    const float p3 = _pending[i + 2];
    // Catmull-Rom cubic. At t=0 it is exactly p1 and at t=1 exactly p2; dc and low frequencies are preserved.
    const float a0 = -0.5f * p0 + 1.5f * p1 - 1.5f * p2 + 0.5f * p3;
    const float a1 = p0 - 2.5f * p1 + 2.0f * p2 - 0.5f * p3;
    const float a2 = -0.5f * p0 + 0.5f * p2;
    const float a3 = p1;
    const float tf = static_cast<float>(t);
    out.push_back(((a0 * tf + a1) * tf + a2) * tf + a3);
    if (out_pts) out_pts->push_back(_pending_pts + _next_pos / kSourceRate);
    _next_pos += step;
  }

  if (_next_pos > 1.0) {
    // Keep the sample before the next interpolation point as history; everything older is no longer needed.
    size_t k = static_cast<size_t>(std::floor(_next_pos)) - 1;
    k = std::min(k, _pending.size());
    if (k > 0) {
      _pending.erase(_pending.begin(), _pending.begin() + static_cast<std::ptrdiff_t>(k));
      _pending_pts += static_cast<double>(k) / kSourceRate;
      _next_pos -= static_cast<double>(k);
    }
  }
}

}  // namespace arx::audio
