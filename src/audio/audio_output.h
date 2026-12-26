// Local Play RX additions: small-low-latency playback of the 48 kHz mono PCM ring.
//
// AudioOutput uses miniaudio (WASAPI on Windows, ALSA/PulseAudio on Linux) with a 10 ms period and two periods
// requested. If no sound device can be opened it falls back to a paced silent consumer so the decoder, drift
// controller and metrics keep working (status says backend "silent" and carries the error). PcmOutputState is
// the real-time-safe consumer: prefill, read the ring, count audio-only underruns, re-prime, timestamp playout.
#pragma once

#include "audio_ring.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace arx::audio {

class PcmOutputState {
 public:
  PcmOutputState(PcmRing &ring, double prefill_ms, double latency_ms);
  void reset();  // only while no callback is running
  void set_latency_ms(double ms) { _latency_ms.store(ms, std::memory_order_relaxed); }
  double latency_ms() const { return _latency_ms.load(std::memory_order_relaxed); }
  // 5..50 ms (clamped). Used for the callback's underflow fade-out and post-prefill fade-in. Atomic: engine thread.
  void set_fade_ms(double ms) {
    const double v = ms < 0.0 ? 0.0 : ms > 50.0 ? 50.0 : ms;
    _fade_frames.store(static_cast<std::uint32_t>(v * kPcmRate / 1000.0 + 0.5), std::memory_order_relaxed);
  }

  // Called from the audio device callback (or the paced silent fallback). dst is mono, frames long. Returns how
  // many frames were actually written from the ring; the rest of dst is zero. No locks, no allocations.
  std::uint32_t pull_mono(float *dst, std::uint32_t frames);
  // Same, duplicated to stereo float for the device callback. dst has frames * 2 floats.
  void pull_stereo(float *dst, std::uint32_t frames);

  bool playing() const { return _playing.load(std::memory_order_acquire); }
  std::uint64_t underruns() const { return _underruns.load(std::memory_order_relaxed); }
  std::uint64_t underrun_frames() const { return _underrun_frames.load(std::memory_order_relaxed); }
  std::uint64_t pulled_frames() const { return _pulled_frames.load(std::memory_order_relaxed); }
  std::uint64_t fade_outs() const { return _fade_outs.load(std::memory_order_relaxed); }
  std::uint64_t fade_ins() const { return _fade_ins.load(std::memory_order_relaxed); }
  double age_ms() const { return _age_ms.load(std::memory_order_relaxed); }
  std::uint32_t prefill_frames() const { return _prefill_frames; }

 private:
  PcmRing &_ring;
  std::vector<float> _scratch;  // 4096 mono frames, used only by pull_stereo
  std::uint32_t _prefill_frames = 0;
  std::atomic<double> _latency_ms{0.0};
  std::atomic<bool> _playing{false};
  std::atomic<std::uint64_t> _underruns{0};
  std::atomic<std::uint64_t> _underrun_frames{0};
  std::atomic<std::uint64_t> _pulled_frames{0};
  std::atomic<std::uint64_t> _fade_outs{0};
  std::atomic<std::uint64_t> _fade_ins{0};
  std::atomic<std::uint32_t> _fade_frames{480};
  std::uint32_t _fade_in_remaining = 0;  // callback thread only
  std::atomic<double> _age_ms{-1.0};
};

// Playback with miniaudio on Windows/Linux; on platforms without the vendored backend (macOS for now) it uses the
// silent consumer. start() always leaves a consumer running: returns true for a real device, false for silent.
class AudioOutput {
 public:
  explicit AudioOutput(PcmOutputState &state, std::uint32_t period_frames = 480, std::uint32_t periods = 2);
  ~AudioOutput();
  AudioOutput(const AudioOutput &) = delete;
  AudioOutput &operator=(const AudioOutput &) = delete;

  // allow_device=false: skip miniaudio and start the paced silent consumer (keeps metrics/drift alive).
  bool start(bool allow_device = true);
  void stop();
  bool running() const;
  bool real_device() const;
  std::string backend() const;
  std::string error() const;
  std::uint32_t period_frames() const { return _period_frames; }
  std::uint32_t periods() const { return _periods; }
  double estimated_latency_ms() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> _impl;
  std::uint32_t _period_frames, _periods;
};

}  // namespace arx::audio
