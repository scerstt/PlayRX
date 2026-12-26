// Local Play RX additions: an independent analog-FPV audio pipeline for one Radio.
//
//   video DSP thread: tap() only copies raw baseband samples into a lock-free SPSC ring (no lock, no allocation,
//                     no waiting; when full the audio chunk is dropped and video continues untouched)
//   audio worker:     band-pass / FM discriminator / 48 kHz decimation -> pure-DSP post (pulse limiter, noise /
//                     weak-signal gate) -> optional local RNNoise -> drift resampler -> timed PCM ring -> miniaudio
//                     playback (separate device callback thread)
//
// configure() is called from the engine thread (it only starts/stops the worker and updates atomics). tap() is the
// only hot-path call and is single-producer. Everything else in this header is reporting.
#pragma once

#include "audio_post.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace arx::audio {

struct AudioStats;

struct AudioConfig {
  int carrier_hz = 6500000;  // analog FPV sound subcarrier: 6.5 MHz (most VTXs) or 6.0 MHz
  int volume = 70;           // 0..100
  bool silent_output = false;  // skip the sound device and use the paced silent sink (headless/tests)
  AudioPostConfig post;      // pure-DSP gate/limiter + optional AI stage
  std::string noise_profile_path;  // optional on-disk background-noise profile (settings folder)
  // (audio_noise_reduce / strength / floor live in post above)
};

struct AudioStats {
  bool enabled = false;
  bool running = false;
  bool real_output = false;
  bool playing = false;
  int carrier_hz = 0;
  int volume = 0;
  std::string backend = "off";
  std::string output_error;

  // pure DSP gate metrics
  std::string post_state = "critical";  // normal / critical / mute
  double post_gain = 0.0;
  double post_rms_db = -120.0;
  double post_hf_ratio = 0.0;
  std::uint64_t pulses_suppressed = 0;
  std::uint64_t gate_state_changes = 0;

  // optional AI stage metrics
  std::string ai_state = "off";  // off / unavailable / active / warming / switching / auto_bypass / bypassed
  bool ai_available = false;
  bool ai_bypassed = true;
  double ai_mix = 1.0;
  double ai_latency_ms = 10.0;
  double ai_last_ms = 0.0;
  double ai_p99_ms = 0.0;
  std::uint64_t ai_calls = 0;
  std::uint64_t ai_fallbacks = 0;
  std::string ai_model_path;
  std::string ai_error;

  // sampled-noise-profile spectral suppressor
  bool noise_profile_ready = false;
  bool noise_capturing = false;
  bool noise_analyzing = false;
  bool noise_active = false;
  double noise_capture_progress = 0.0;
  double noise_latency_ms = 0.0;
  double noise_mean_gain_db = 0.0;
  std::string noise_error;

  // independent AI-learned noise profile source
  bool noise_ai_profile_ready = false;
  bool noise_ai_source_full = false;
  std::uint64_t noise_ai_source_bytes = 0;
  std::uint64_t noise_ai_source_records = 0;
  std::uint32_t noise_ai_limit_bytes = 500u * 1024u * 1024u;
  std::string noise_ai_error;

  // optional post-spectral residual cleanup readouts (gains in dB, <= 0)
  bool residual_active = false;
  double residual_expander_gain_db = 0.0;
  double residual_limiter_gain_db = 0.0;
  double residual_input_rms_db = -120.0;
  double residual_output_rms_db = -120.0;

  // independent processed-audio recording (state lives in the recorder thread, not in the audio pipeline metrics)
  bool audio_record_active = false;
  bool audio_record_busy = false;
  std::uint64_t audio_record_frames = 0;
  std::uint64_t audio_record_dropped = 0;
  std::string audio_record_path;
  std::string audio_record_error;

  // experimental AudioSep GPU sidecar (open-domain noise separation, high-latency)
  std::string audiosep_state = "off";  // off / waiting / warming / active / error
  bool audiosep_available = false;
  double audiosep_latency_ms = 0.0;
  double audiosep_last_ms = 0.0;
  double audiosep_p99_ms = 0.0;
  std::uint64_t audiosep_calls = 0, audiosep_fallbacks = 0;
  std::string audiosep_error;

  double tap_ms = 0, tap_peak_ms = 0;     // raw 20 MS/s baseband queue (DSP -> audio worker)
  double pcm_ms = 0, pcm_peak_ms = 0;     // 48 kHz PCM queue before the device callback
  double target_ms = 40;                  // drift controller target for pcm_ms
  double device_latency_ms = 0;           // estimated playback buffering added to audio_age_ms
  double ratio_ppm = 0;                   // last fractional resampling correction
  double load = 0;                        // audio worker busy fraction of one core, last ~1 s
  double audio_age_ms = -1;               // estimated steady-clock age of the next frame to be heard
  double last_input_age_ms = -1;          // ms since the last baseband tap, -1: none yet

  std::uint64_t input_samples = 0, input_chunks = 0;
  std::uint64_t blocks = 0;               // fixed 960-frame processing blocks
  std::uint64_t tap_drops = 0, tap_overflow_events = 0;
  std::uint64_t pcm_frames = 0, pcm_frames_played = 0;
  std::uint64_t pcm_drops = 0, pcm_overflows = 0;
  std::uint64_t underruns = 0, underrun_frames = 0;
  std::uint64_t underrun_fade_outs = 0, underrun_fade_ins = 0;
  std::uint64_t gap_fades = 0;
  std::uint64_t reanchors = 0, dropped_blocks = 0, stream_resets = 0;
};

class AudioPipeline {
 public:
  AudioPipeline();
  ~AudioPipeline();
  AudioPipeline(const AudioPipeline &) = delete;
  AudioPipeline &operator=(const AudioPipeline &) = delete;

  // Engine thread. Repeated calls with the same on/off state are cheap; odd calls start or stop the worker.
  void configure(bool enabled, const AudioConfig &config);
  void shutdown();  // stop worker/output now; called by Radio::close()

  // Name used for the OS/perf readout ("slot 1 audio"). Before enabling.
  void set_thread_name(std::string name);

  // Decode thread: latest video lock confidence (0..1), read atomically by the audio worker. No lock, no wait.
  void set_video_lock(float lock_recent);
  // Reset the RNNoise state (next packet restarts the model). Safe from the engine thread; no video work.
  void reset_ai_state();
  // Start a background noise-profile capture from raw demodulated PCM for the next seconds (clamped 1..8).
  void request_noise_capture(double seconds);
  // Delete the independent AI source/archive so it can be rebuilt; the manual profile is unaffected.
  void request_ai_noise_clear();
  // Independent processed-audio recorder (48 kHz mono 16-bit PCM WAV). Start is non-blocking; returns false when
  // an earlier file is still being finalised or the audio worker is not configured.
  bool start_audio_recording(const std::string &path);
  void stop_audio_recording();

  // Video DSP thread only. samples are read-only; they are copied immediately. n may be larger than one chunk.
  // discontinuity: the next sample does not follow the previous one (retune/watch change; the audio worker resets).
  // This function never waits and never allocates.
  void tap(const float *samples, std::size_t n, double t_s, double sample_rate, bool discontinuity);

  bool enabled() const;
  AudioStats stats() const;

  // JSON for the slot state. Video values only annotate A/V offset and are not changed by audio.
  std::string status_json(double video_age_ms, std::uint64_t video_dropped,
                          std::uint64_t video_decode_dropped) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> _impl;
};

}  // namespace arx::audio