// Local Play RX addition: independent recorder for the processed 48 kHz mono audio.
//
// The audio worker only copies processed samples into a bounded pending buffer. A private writer thread writes a
// standard 48 kHz / 16-bit mono PCM WAV file and patches its header on stop. No file I/O, encoder or allocation runs
// on the audio worker, so recording cannot delay playback or the video path. If disk I/O falls behind, the oldest
// samples are retained and new samples are dropped/counted; the audio worker never waits.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arx::audio {

class AudioRecorder {
 public:
  AudioRecorder();
  ~AudioRecorder();
  AudioRecorder(const AudioRecorder &) = delete;
  AudioRecorder &operator=(const AudioRecorder &) = delete;

  // Start a new recording. Returns false if the previous file is still finishing, or path is empty.
  // Called from the UI/API thread; no audio worker synchronization is needed.
  bool start(const std::string &path, std::uint32_t sample_rate = 48000);
  // Stop accepting samples and let the writer flush/finalise the WAV. Returns immediately.
  void stop();
  // Called from the audio worker after all processing and before monitor volume. Never blocks on disk I/O.
  void process(const float *pcm, std::uint32_t frames);
  // Stop accepting and join the writer; finalises the current WAV. Called by the pipeline destructor.
  void shutdown();

  bool accepting() const { return _accepting.load(std::memory_order_acquire); }
  bool busy() const { return _busy.load(std::memory_order_acquire); }
  std::uint64_t recorded_frames() const { return _frames_written.load(std::memory_order_relaxed); }
  std::uint64_t dropped_frames() const { return _frames_dropped.load(std::memory_order_relaxed); }
  std::string output_path() const;
  std::string error() const;

 private:
  static constexpr std::size_t kMaxPendingFrames = 48000u * 5u;  // five seconds of CPU-side backpressure only
  void run();
  void set_error(const std::string &error);

  std::atomic<bool> _accepting{false};
  std::atomic<bool> _busy{false};
  std::atomic<std::uint64_t> _frames_written{0};
  std::atomic<std::uint64_t> _frames_dropped{0};
  mutable std::mutex _mu;
  std::condition_variable _cv;
  std::thread _thread;
  bool _quit = false;
  std::string _path;
  std::string _error;
  std::uint32_t _rate = 48000;
  std::vector<float> _pending;
};

}  // namespace arx::audio
