// Local Play RX additions: audio-only drift control around the output ring.
//
// The 48 kHz source and the sound device have slightly different clocks, and scheduler jitter moves the buffer
// fill around. Nothing here touches video or its timing: it only changes the number of audio frames put into the
// output ring (fractional resampling), drops incoming audio if the ring gets far too full, and lets the output
// re-prime after an underrun.
#pragma once

#include <cstddef>
#include <vector>

namespace arx::audio {

struct DriftConfig {
  double target_ms = 40.0;       // wanted PCM ring fill (before the device callback takes a period)
  double deadband_ms = 4.0;      // no resampling while fill is within target +- this
  double hard_high_ms = 120.0;   // above this: drop incoming audio blocks until back near the target
  double hard_low_ms = 12.0;     // below this while playing: reset the resampler (underrun re-prime follows)
  double gain_ppm_per_ms = 100.0;  // error of 1 ms -> correct playback rate by 100 ppm
  double max_ppm = 2500.0;       // maximum fractional speed change (+-0.25 %)
};

struct DriftDecision {
  double ratio = 1.0;     // output frames per input frame for this block (1 + ppm * 1e-6)
  bool drop_block = false;  // hard-high: do not queue this block at all
  bool reanchor = false;    // reset the drift resampler's history/phase now
};

// Pure decision logic (no threads, no I/O), so the limits and signs can be unit-tested. It sees the fill before a
// block is added and whether the output is currently allowed to consume (prefill reached / not in an underrun).
class DriftController {
 public:
  explicit DriftController(DriftConfig cfg = {}) : _cfg(cfg) {}
  void reset();
  DriftDecision on_block(double fill_ms, bool playing);
  const DriftConfig &config() const { return _cfg; }

 private:
  DriftConfig _cfg;
  bool _was_playing = false;
  bool _in_high = false;
  bool _low_counted = false;
};

// Streaming cubic (Catmull-Rom) resampler used for the tiny rate corrections. It keeps a few source samples
// across block boundaries so there is no zero-padding at the 20 ms block edge. feed() takes the 48 kHz source
// block and its first-frame timestamp; output samples and, if asked, their source timestamps are appended.
class DriftResampler {
 public:
  DriftResampler();
  void reset();
  void process(const float *in, size_t n, double ratio, double first_pts_s, std::vector<float> &out,
               std::vector<double> *out_pts);
  static constexpr double kSourceRate = 48000.0;

 private:
  std::vector<float> _pending;
  double _next_pos = 0.0;
  double _pending_pts = 0.0;
};

}  // namespace arx::audio
