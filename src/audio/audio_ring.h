// Local Play RX audio additions: allocation-free SPSC rings between the video DSP, the audio worker and the
// playback callback. One producer and one consumer each; no mutex is ever taken by the sample paths.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace arx::audio {

constexpr uint32_t kPcmRate = 48000;
constexpr uint32_t kPcmBlockFrames = 960;  // 20 ms fixed processing block

// A bank from FrontEnd::demod is at most 8192 samples at 20 MS/s (the same number at 40 MS/s becomes 4096 after
// FrontEnd's halfband). Keeping the maximum as a fixed array means the DSP thread copies into memory that already
// exists: no allocation, no lock, and no operation that can wait for the audio thread.
constexpr size_t kBasebandChunkMax = 8192;
constexpr size_t kBasebandChunkCount = 256;  // 256 * 8192 / 20 MS/s = 105 ms worst case (52 ms at 40 MS/s input)
static_assert((kBasebandChunkCount & (kBasebandChunkCount - 1)) == 0, "chunk count must be a power of two");

struct BasebandChunk {
  alignas(64) float samples[kBasebandChunkMax]{};
  uint32_t frames = 0;
  bool gap = false;  // this chunk does not follow the previous one: the demodulator must restart
  double t_s = 0;    // steady-clock time of the first sample (same clock as Radio's Bank::t_s)
  double fs = 0;     // samples per second (20e6 for an analog watch)
};

class BasebandRing {
 public:
  BasebandRing() : _slots(kBasebandChunkCount) {}

  // Producer (the video DSP thread). Returns null when full: the caller drops this audio chunk, never waits.
  BasebandChunk *write_slot() {
    const uint64_t tail = _tail.load(std::memory_order_relaxed);
    if (tail - _head.load(std::memory_order_acquire) >= kBasebandChunkCount) return nullptr;
    return &_slots[tail & (kBasebandChunkCount - 1)];
  }

  // Publish a slot obtained from write_slot(), after filling frames, gap, t_s and fs. A release store makes the
  // slot visible to the audio thread; it never observes a partially written chunk.
  void commit(BasebandChunk *slot) {
    _buffered.fetch_add(slot->frames, std::memory_order_relaxed);
    _tail.fetch_add(1, std::memory_order_release);
  }

  // Consumer (the audio worker thread). The slot stays valid until release(); the producer cannot reuse it first.
  BasebandChunk *peek() {
    const uint64_t head = _head.load(std::memory_order_relaxed);
    if (head == _tail.load(std::memory_order_acquire)) return nullptr;
    return &_slots[head & (kBasebandChunkCount - 1)];
  }

  void release() {
    const uint64_t head = _head.load(std::memory_order_relaxed);
    const BasebandChunk &slot = _slots[head & (kBasebandChunkCount - 1)];
    _buffered.fetch_sub(slot.frames, std::memory_order_relaxed);
    _head.store(head + 1, std::memory_order_release);
  }

  bool has_data() const { return _head.load(std::memory_order_relaxed) != _tail.load(std::memory_order_acquire); }
  uint64_t queued_samples() const { return _buffered.load(std::memory_order_relaxed); }
  static constexpr size_t capacity_chunks() { return kBasebandChunkCount; }

  // Only when there is no producer and no consumer (after both were quiesced by AudioPipeline).
  void reset_no_concurrency() {
    _head.store(0, std::memory_order_relaxed);
    _tail.store(0, std::memory_order_relaxed);
    _buffered.store(0, std::memory_order_relaxed);
  }

 private:
  std::vector<BasebandChunk> _slots;
  alignas(64) std::atomic<uint64_t> _head{0};  // consumer index
  alignas(64) std::atomic<uint64_t> _tail{0};  // producer index
  alignas(64) std::atomic<uint64_t> _buffered{0};  // frames in unconsumed chunks (for the watermark)
};

class PcmRing {
 public:
  static constexpr size_t kCapacityFrames = 16384;  // 341 ms at 48 kHz; the controller's high limit is far below this
  static_assert((kCapacityFrames & (kCapacityFrames - 1)) == 0, "capacity must be a power of two");

  PcmRing() : _samples(kCapacityFrames), _pts(kCapacityFrames) {}

  // Producer: audio worker thread. pts is one capture timestamp per frame. Returns the number written; a short
  // write is an audio-only loss and the caller counts it (the video thread is never involved).
  size_t write(const float *pcm, const double *pts, size_t n) {
    const uint64_t w = _write.load(std::memory_order_relaxed);
    const uint64_t r = _read.load(std::memory_order_acquire);
    const size_t used = static_cast<size_t>(w - r);
    if (used >= kCapacityFrames) return 0;
    n = std::min(n, kCapacityFrames - used);
    size_t at = static_cast<size_t>(w) & (kCapacityFrames - 1);
    size_t first = std::min(n, kCapacityFrames - at);
    std::copy_n(pcm, first, _samples.data() + at);
    std::copy_n(pts, first, _pts.data() + at);
    if (n > first) {
      std::copy_n(pcm + first, n - first, _samples.data());
      std::copy_n(pts + first, n - first, _pts.data());
    }
    _write.store(w + n, std::memory_order_release);
    return n;
  }

  // Consumer: playback callback (or a test). The first popped frame's timestamp is returned in *first_pts.
  size_t read(float *pcm, double *first_pts, size_t n) {
    const uint64_t r = _read.load(std::memory_order_relaxed);
    const uint64_t w = _write.load(std::memory_order_acquire);
    const size_t avail = static_cast<size_t>(w - r);
    n = std::min(n, avail);
    if (n == 0) return 0;
    size_t at = static_cast<size_t>(r) & (kCapacityFrames - 1);
    size_t first = std::min(n, kCapacityFrames - at);
    std::copy_n(_samples.data() + at, first, pcm);
    if (first_pts) *first_pts = _pts[at];
    if (n > first) std::copy_n(_samples.data(), n - first, pcm + first);
    _read.store(r + n, std::memory_order_release);
    return n;
  }

  size_t fill_frames() const {
    const uint64_t w = _write.load(std::memory_order_acquire);
    const uint64_t r = _read.load(std::memory_order_acquire);
    return w > r ? static_cast<size_t>(w - r) : 0;
  }

  // Only when there is no producer and no consumer.
  void reset_no_concurrency() {
    _write.store(0, std::memory_order_relaxed);
    _read.store(0, std::memory_order_relaxed);
  }

 private:
  std::vector<float> _samples;
  std::vector<double> _pts;
  alignas(64) std::atomic<uint64_t> _write{0};
  alignas(64) std::atomic<uint64_t> _read{0};
};

}  // namespace arx::audio
