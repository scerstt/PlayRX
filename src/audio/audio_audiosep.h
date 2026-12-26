// Experimental AudioSep (open-domain sound separation) GPU sidecar stage.
//
// AudioSep runs in a separate Python process on the local GPU (Python + torch-directml, or CUDA when available).
// This class is the audio-thread front end: it never waits for inference and never blocks on a socket. It appends
// 20 ms blocks to an input queue, the dedicated sidecar thread sends overlapping 1 s windows to Python, and the audio
// thread pops noise-cancelled output blocks. Until the first 1 s window has been processed the caller emits zeroes
// (warm-up); after that the delivered audio is naturally delayed by one window plus inference time.
//
// The model is queried for its target sound: electrical noise / hiss. Its returned waveform is treated as a noise
// estimate and subtracted from the aligned original window. If the GPU service is not connected the stage returns
// pass-through and the rest of the CPU DSP path continues unchanged.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arx::audio {

struct AudioSepMetrics {
  std::string state = "off";  // off / waiting / warming / active / error
  bool available = false;
  std::string error;
  double latency_ms = 0.0;
  double last_ms = 0.0;
  double p99_ms = 0.0;
  std::uint64_t calls = 0;
  std::uint64_t fallbacks = 0;
  double mean_reduction_db = 0.0;
};

class AudioSepStage {
 public:
  explicit AudioSepStage(std::uint32_t rate = 48000, std::uint16_t port = 17666);
  ~AudioSepStage();
  AudioSepStage(const AudioSepStage &) = delete;
  AudioSepStage &operator=(const AudioSepStage &) = delete;

  // Called on the audio worker for every 960-frame block. want is true when ai_mode == AudioSep.
  // Returns true when pcm was replaced (cleaned or warm-up silence), false when pcm is left as pass-through.
  bool process(float *pcm, std::uint32_t frames, bool want, float strength);
  // Optional observer invoked on the AudioSep worker thread after each accepted noise-estimate window.
  // The pointer is valid only for the call; install it once before enabling AudioSep.
  void set_noise_estimate_callback(std::function<void(const float *, std::uint32_t)> fn) { _noise_cb = std::move(fn); }
  // Baseband gap/retune/stream re-anchor: discard queued audio and start a new aligned stream.
  void on_discontinuity();
  AudioSepMetrics metrics() const;

  // The AudioSep process listens on this loopback port. Exposed for the launcher.
  static constexpr std::uint16_t kPort = 17666;

 private:
  enum StateCode : int { Off = 0, Waiting = 1, Warming = 2, Active = 3, Error = 4 };
  static constexpr std::uint32_t kWindowSeconds = 1;
  static constexpr std::uint32_t kHopSecondsHalf = 1;  // hop is half a window
  std::uint32_t _rate = 48000;
  std::uint16_t _port = 17666;
  std::uint32_t _window = 48000;
  std::uint32_t _hop = 24000;

  // Audio-worker state / shared queues.
  mutable std::mutex _mu;
  std::condition_variable _cv;
  bool _wanted = false;    // under _mu: current ai_mode is AudioSep
  bool _feeding = false;   // audio-thread only: currently streaming into the stage
  bool _was_available = false;
  std::uint64_t _generation = 0;  // under _mu: increment on any stream reset / disable
  std::vector<float> _incoming;   // under _mu, raw 48 kHz blocks not yet consumed by the sliding window
  std::deque<float> _outgoing;    // under _mu, cleaned 48 kHz samples waiting for the audio worker
  std::vector<float> _acc;        // under _mu, weighted noise-estimate accumulator, length _window
  std::vector<float> _wsum;       // under _mu, accumulated window weights, length _window
  std::vector<float> _window_fn;  // immutable Hann window
  std::uint64_t _in_total = 0;     // audio-thread counters (for latency)
  std::uint64_t _source_out_total = 0;
  std::atomic<float> _strength{1.0f};  // last subtraction strength from the audio worker

  std::function<void(const float *, std::uint32_t)> _noise_cb;
  std::thread _thread;
  std::atomic<bool> _quit{false};
  std::atomic<bool> _available{false};
  std::atomic<std::intptr_t> _sock{-1};
  std::atomic<int> _state{Off};
  std::atomic<int> _has_output{0};  // 0 = warming up, 1 = at least one cleaned block delivered
  std::atomic<double> _latency_ms{0.0};
  std::atomic<double> _last_ms{0.0};
  std::atomic<double> _p99_ms{0.0};
  std::atomic<std::uint64_t> _calls{0};
  std::atomic<std::uint64_t> _fallbacks{0};
  std::atomic<double> _in_rms_db{0.0};   // for mean reduction estimate (EMA)
  std::atomic<int> _last_error_set{0};
  mutable std::mutex _err_mu;
  std::string _error;

  // Thread-only latency history (protected by _err_mu).
  std::vector<double> _hist_ms;
  void set_error(const std::string &e);
  void run();
  void drop_locked(bool reset_wanted);
  bool connect_service();
  void close_service();
  bool recv_all(void *buf, std::size_t n);
  bool send_all(const void *buf, std::size_t n);
  void push_outputs_locked(const std::vector<float> &window, const std::vector<float> &y, float strength);
};

}  // namespace arx::audio
