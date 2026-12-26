// Local Play RX additions: optional sampled-noise-profile spectral suppressor.
//
// This is a non-AI denoiser intended for stationary electrical/hiss noise in analog FPV audio. The user presses
// "开始采样" while no deliberate external sound is near the VTX microphone; duration is 1..1800 s. We collect raw
// PCM before the post/AI stages, average the power spectrum of all STFT frames (including occasional louder
// electrical bursts), and store it as the noise profile. During playback a 50%-overlap sqrt-Hann WOLA STFT subtracts it per
// frequency bin with a configurable over-subtraction strength and a minimum gain floor.
//
// Capture analysis runs on a private background thread: 1800 s of audio needs ~180000 FFTs and must never block the
// audio worker. The audio thread only copies raw blocks into a preallocated buffer and polls a lock-free result flag.
// Latency: window 960, hop 480 at 48 kHz = 10 ms one-hop WOLA delay when engaged. Off (or no profile) is an exact
// untouched dry branch. The stage fades dry->wet and wet->dry over two hops so toggling it does not click.
#pragma once

#include "audio_post.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arx::audio {

class SpectralNoiseReducer {
 public:
  explicit SpectralNoiseReducer(std::uint32_t sample_rate = 48000);
  ~SpectralNoiseReducer();
  SpectralNoiseReducer(const SpectralNoiseReducer &) = delete;
  SpectralNoiseReducer &operator=(const SpectralNoiseReducer &) = delete;

  // Profile file is loaded at worker start. Returns true if a valid profile was read.
  bool set_profile_path(const std::string &path);
  bool profile_ready() const { return _profile_ready; }
  // Independent second source learned from AudioSep noise estimates. Same PSD format as the manual profile.
  bool set_ai_profile_paths(const std::string &profile_path, const std::string &source_path);
  bool ai_profile_ready() const { return _ai_ready.load(std::memory_order_relaxed); }
  void set_ai_recording(bool enabled, std::uint32_t max_bytes);
  // Called on the AudioSep worker thread with its 48 kHz noise-estimate window.
  void observe_ai_noise(const float *noise, std::uint32_t frames);
  bool clear_ai_source();
  std::uint64_t ai_source_bytes() const { return _ai_source_bytes.load(std::memory_order_relaxed); }
  std::uint64_t ai_source_records() const { return _ai_source_records.load(std::memory_order_relaxed); }
  std::uint32_t ai_limit_bytes() const { return _ai_limit_bytes.load(std::memory_order_relaxed); }
  bool ai_source_full() const { return _ai_source_full.load(std::memory_order_relaxed); }
  std::string ai_error() const;

  // Capture control (call on the audio worker). observe_raw() gets pre-post, pre-AI PCM every processed block.
  // Returns false if an analysis or another capture is still in progress.
  bool start_capture(double seconds);
  void observe_raw(const float *pcm, std::uint32_t frames);
  // Called from the audio worker: if the background analysis has finished, adopt its profile. Never waits for a
  // running analysis (only does a short lock after the ready flag was published).
  bool poll_analysis();
  bool capturing() const { return _capturing.load(std::memory_order_relaxed); }
  bool analyzing() const { return _analyzing.load(std::memory_order_relaxed); }
  double capture_progress() const { return _progress.load(std::memory_order_relaxed); }

  // In-place. enabled is the UI switch; strength/floor are only used if a profile exists. frames should be a
  // multiple of 480 (pipeline uses 960). Allocation-free in steady state.
  // enabled = manual profile source switch; ai_enabled = AI profile source switch. With both on the profile is
  // the per-bin max of the two complete noise estimates (not two sequential subtractions).
  void process(float *pcm, std::uint32_t frames, bool enabled, float strength, float floor_gain, bool ai_enabled = false);
  bool active() const { return _engaged && _mix > 0.001f; }
  double latency_ms() const { return active() ? 10.0 : 0.0; }
  double mean_gain() const { return _last_mean_gain; }
  const std::string &error() const { return _error; }

 private:
  static constexpr std::uint32_t kWindow = 960;
  static constexpr std::uint32_t kHop = 480;
  static constexpr std::uint32_t kFft = 1024;
  static constexpr std::uint32_t kBins = kFft / 2 + 1;
  std::uint32_t _rate = 48000;

  bool _profile_ready = false;
  std::string _profile_path;
  std::string _error;
  std::array<float, kBins> _profile{};
  std::array<float, kBins> _gain_smooth{};
  std::array<float, kFft> _window{};

  // WOLA state: one hop of lookahead -> 10 ms algorithm latency.
  bool _engaged = false;
  bool _warm = false;
  float _mix = 0.0f;
  float _last_mean_gain = 1.0f;
  std::array<float, kHop> _prev_hop{};
  std::array<float, kHop> _tail{};
  std::array<float, kFft> _re{};
  std::array<float, kFft> _im{};
  std::array<float, kWindow> _frame{};
  std::vector<float> _dry_block;

  // Capture state (audio worker only, up to 1800 s; both buffers are allocated once in the constructor).
  std::atomic<bool> _capturing{false};
  std::atomic<bool> _analyzing{false};
  std::atomic<double> _progress{0.0};
  std::uint32_t _capture_target = 0;
  std::vector<float> _capture_samples;

  // Background analysis hand-off. _job_samples is the full capture buffer; it and _job_mu are owned by the
  // analysis thread while _analyzing is true. Audio thread never blocks on _job_mu while analysis is running.
  std::thread _analysis_thread;
  std::mutex _job_mu;
  std::condition_variable _job_cv;
  bool _quit = false;
  bool _job_pending = false;
  std::uint32_t _job_target = 0;
  std::vector<float> _job_samples;
  std::array<float, kBins> _pending_profile{};
  std::string _pending_error;
  bool _pending_ok = false;
  std::atomic<bool> _result_ready{false};

  // AI-learned noise profile source. observe_ai_noise runs on the AudioSep stage thread; process runs on the audio
  // worker. _ai_mu only guards a 513-float snapshot update, while _ai_io_mu serialises appends/clear with disk I/O.
  std::atomic<bool> _ai_ready{false};
  std::atomic<bool> _ai_record_enabled{false};
  std::atomic<std::uint32_t> _ai_limit_bytes{500u * 1024u * 1024u};
  std::atomic<std::uint64_t> _ai_source_bytes{0};
  std::atomic<std::uint64_t> _ai_source_records{0};
  std::atomic<bool> _ai_source_full{false};
  std::atomic<bool> _ai_source_valid{true};
  mutable std::mutex _ai_mu;
  std::mutex _ai_io_mu;
  std::array<float, kBins> _ai_profile{};
  std::array<double, kBins> _ai_sum{};
  std::uint64_t _ai_records = 0;
  std::string _ai_profile_path, _ai_source_path, _ai_error;

  void reset_wola();
  void analysis_loop();
  bool load_profile_file();
  bool save_profile_file(const std::array<float, kBins> &profile, std::string &error) const;
  bool load_ai_profile_file();
  bool rebuild_ai_profile_from_source();
  bool save_ai_profile_file(const std::array<float, kBins> &profile, std::string &error) const;
  void fft(bool inverse);
};

}  // namespace arx::audio
