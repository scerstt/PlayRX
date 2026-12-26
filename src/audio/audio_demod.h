// Local Play RX additions: analog FPV audio demodulator.
//
// Input: the MHz-valued discriminator output of the analog video front end, 20 MS/s. That baseband contains the
// composite video and, at 6.0 or 6.5 MHz, an FM sound subcarrier. The chain is
//
//   complex bandpass at the chosen subcarrier: NCO + two low-pass decimations 20 MS/s -> 2 MS/s -> 400 kS/s
//   -> FM discriminator (Hz) -> DC blocker -> low-pass decimation (400 -> 80 kS/s)
//   -> rational resampler 3/5 (80 -> 48 kS/s) -> mono float PCM in [-1, 1].
// A short envelope squelch mutes the discriminator noise of a wrong/missing carrier.
//
// The normalization is 50 kHz peak deviation = 1.0. All state is single-threaded (owned by the audio worker);
// the video DSP thread never calls into this object.
#pragma once

#include <cstddef>
#include <memory>
#include <vector>

namespace arx::audio {

class AudioDemod {
 public:
  static constexpr double kInputRate = 20000000.0;
  static constexpr double kOutputRate = 48000.0;
  static constexpr double kDefaultDeviationHz = 50000.0;

  explicit AudioDemod(double carrier_hz = 6500000.0, double deviation_hz = kDefaultDeviationHz);
  ~AudioDemod();
  AudioDemod(const AudioDemod &) = delete;
  AudioDemod &operator=(const AudioDemod &) = delete;

  // Forget filter/discriminator history (stream change, retune, overflow). Coefficients stay.
  void reset();
  void set_carrier(double hz);
  double carrier_hz() const;

  // Group delay of the whole chain in seconds (what a sample coming out now represents relative to the input).
  double group_delay_s() const;
  // Smoothed 0..1 subcarrier envelope squelch from the latest process() call (a sidechain input for the post gate).
  float carrier_gate() const;
  // Frames to discard after a reset for the filter transients to die down (about 2 ms).
  size_t warmup_frames() const;

  // Consume n input samples (MHz, 20 MS/s). Appends the 48 kHz normalized mono frames to out; out is cleared first.
  // No allocations once out has enough capacity. n may be any size; internally it is clipped to chunks.
  void process(const float *input, size_t n, std::vector<float> &out);

 private:
  struct Impl;
  std::unique_ptr<Impl> _impl;
};

}  // namespace arx::audio
