// AnalogRX: kepyur's radio (third_party/kepyur/native/radio, GPL-2.0), copied to pick one of several adapters
// by USB bus/port (open(bus, port)) instead of an Android usbfs fd. Otherwise unchanged.
//
// kepyur radio: one RTL8812BU (wifi-sdr Receiver) + a DSP thread. Modes:
//   scan   - sweep the analog FPV bands at 40 MS/s, list pilots (humps that pass a sync check)
//   watch  - tune to one pilot and decode its video (frames to the FrameSink)
//   timing - no video: the signal level of up to 3 neighbouring channels, for lap timing (AnalogRX)
// Play League: a watch decodes analog or HDZero (radio_hdz.cpp: upstream kepyur's HDZero decoder, dsp/hdz).
// The Receiver's sink only copies banks into a queue (wifi-sdr rule); everything else runs on the DSP thread.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "analyse.h"
#include "combine.h"
#include "fpvd.h"
#include "hdz.h"
#include "snow.h"
#include "spectrum.h"
#include "video.h"

namespace wsdr {
class Receiver;
}

namespace arx::audio {
struct AudioConfig;
struct AudioStats;
class AudioPipeline;
}

namespace kp {

// Play League: the video system a watch decodes. HDZero: always 40 MS/s, 960 x 720 frames, or 720 x 536 from a
// 90 fps camera (Frame::std null).
enum class Kind { Analog, Hdz };
inline const char *kind_name(Kind k) { return k == Kind::Hdz ? "hdzero" : "analog"; }

struct Pilot {
  double mhz = 0;        // measured carrier
  std::string name;      // nearest standard channel ("R4"), "" if none
  std::string std_name;  // NTSC / PAL
  float snr_db = 0;
  float lock = 0;
  int64_t seen_ms = 0;   // steady-clock ms of the last scan that saw it
};

class Radio {
public:
  // lines (AnalogRX low latency): every picture line as it is drawn, on the decoding thread (empty = none)
  // statics (set_static): what is on while there is no steady picture. The static itself, or (picture = true) one of the
  // decoder's own stray pictures, which are kept from `frames` meanwhile
  using StaticSink = std::function<void(const Frame &, bool picture)>;
  explicit Radio(FrameSink frames, LineSink lines = {}, StaticSink statics = {});
  ~Radio();
  Radio(const Radio &) = delete;
  Radio &operator=(const Radio &) = delete;

  // The 8812BU at this USB bus / port path ("3" or "3.1"); bus -1 = the first one found.
  // Blocking (~5 s chip bring-up). Throws std::exception with a user-presentable message.
  void open(int bus = -1, const std::string &port = {});
  void close();
  bool is_open() const;
  bool superspeed() const;
  // Whose radio this is ("slot 2", "scanner"): its threads are named "<tag> usb", "<tag> demod", "<tag> decode", ...
  // (arx::perf: the CPU readout, and the names Windows' tools show). Before open().
  void set_tag(const std::string &tag) { _tag = tag; }

  void scan();               // then watch the previous pilot again, or the strongest found
  void watch(double hz, Kind kind = Kind::Analog);
  Kind watch_kind() const;
  void idle();
  // AnalogRX timing only: no video; the signal level of each of these channels (up to kMaxTimed, all within
  // ~64 MHz of each other) for lap timing. One channel: 20 MS/s, the whole band's power (like watch). Several:
  // one wide capture holding them all (40 MS/s when they are within ~20 MHz, else 80 MS/s gapped: ~77 MHz),
  // each channel's power from an FFT. Their levels: levels_since(t, channel index).
  static constexpr int kMaxTimed = 4;
  static constexpr double kMaxTimedSpanHz = 64e6;
  void time_channels(const std::vector<double> &hz);
  // The signal analyser: sweep the bands `an` asks for, a capture of each step to it, until the next mode change.
  void analyse(std::shared_ptr<arx::Analyser> an);
  // Debug: the rate watch uses (1 = 40 MS/s, the default; 2 = 20 MS/s); takes effect on the next watch().
  void set_watch_rate(int rate_sel);
  // Debug: gain for the next tune: < 0 = the chip's AGC, else fixed gain in dB (CCA off, IGI pinned).
  void set_gain(double db);
  // AnalogRX: watch with the hardware centre ~4 MHz (20 MS/s) / ~6 MHz (40 MS/s) to one side of the pilot, so the
  // video never sits on the chip's DC point: its DC filter eats whatever brightness lands there and rings when
  // the picture moves off it (stripes at the left edge, ghost outlines). Returns true when it changed (retune).
  bool set_offset_tuning(bool on);
  // AnalogRX: two-antenna video: true = paths A and B combined before demodulation (combine.h), false = A only.
  // fusion: through a short filter per path (fuse.h) instead of one weight. Takes effect at once (no retune).
  void set_combine(bool on, bool fusion = false);
  // Analog by fpvDROID's decoder and its own way of combining both antennas (fpvd.h), in place of set_combine()'s and
  // kepyur's decoder. Takes effect at once: a new decoder, which finds the picture again within a few frames.
  void set_fpvd(bool on, const arx::FpvdOpts &o);
  // HD picture (steady picture, channel filter) and Sharp OSD (clean colour at sharp edges, still weave); any thread
  void set_hd(bool on) { _hd = on; }
  bool hd() const { return _hd; }
  void set_sharp_osd(bool on) { _osd = on; }
  // HDZero: blocks received badly keep what was shown there before for a frame or two, and stray ones are repaired
  void set_hdz_clean(bool on) { _hclean = on; }
  // Analog, no signal: pictures of static (snow.h) to the statics sink; lines: and line by line to the line sink too
  void set_static(bool on, bool lines) { _static = on, _static_lines = lines; }
  // AnalogRX low latency (this radio feeds the low latency window): whole pictures built on a thread of their own,
  // the bank and decode queues kept short (a backlog is dropped, not drawn late) and the USB, DSP and decode threads
  // in the "Pro Audio" class (Windows). Takes effect at once.
  void set_low_latency(bool on) { _lowlat = on; }
  bool is_idle();  // idle() and nothing since
  struct ComboStatus {
    bool on = false;
    arx::Combiner::Stats s;  // the last second
  };
  // Debug: save the next `seconds` of watched IQ as PREFIX.cs16 + PREFIX.json (kp_replay reads them).
  void record(double seconds, const std::string &prefix);

  // Local addition: analog-FPV audio on its own CPU thread. On = start the audio worker/playback, off = stop it.
  // carrier_hz is 6500000 or 6000000, volume 0..100. Repeated calls are cheap and may come every UI tick.
  void set_audio(bool on, int carrier_hz, int volume);
  // Full configuration (incl. deterministic post and optional RNNoise settings); same call is safe every tick.
  void set_audio(bool on, const arx::audio::AudioConfig &config);
  // Start a raw-PCM background-noise profile capture on this radio (the selected audio feed), in seconds.
  void audio_capture_noise(double seconds);
  // Delete the AI-learned noise profile/archive; manual profile is untouched and an enabled recorder starts over.
  void audio_clear_ai_noise_source();
  // Independent processed-audio recorder (current feed). Start is non-blocking; false when busy/unavailable.
  bool audio_start_recording(const std::string &path);
  void audio_stop_recording();
  // JSON for the slots API: audio queue watermarks, underruns, drift, estimated A/V offset and the video counters
  // beside them. Reads atomics only; safe while watching.
  std::string audio_status_json() const;
  arx::audio::AudioStats audio_stats() const;

  std::string status_json();   // for the UI (polled)
  std::vector<Pilot> pilots();

  // ---- AnalogRX additions: signal levels and spectrum while watching ----
  // Power of each antenna path (A: the video input, B: the second input, e.g. a gate antenna), in dBFS,
  // one point per ~1 ms of IQ. `t_s` is the steady-clock time (s) the samples arrived from USB.
  struct Level {
    double t_s;
    float a_db, b_db;
  };
  // Points newer than `after_s` (at most the last ~30 s).
  std::vector<Level> levels_since(double after_s);
  // timing only: channel ch of the time_channels() list
  std::vector<Level> levels_since(double after_s, int ch);
  struct Spectrum {
    double centre_hz = 0, fs = 0;
    std::vector<float> db;  // fftshifted: bin 0 = centre - fs/2
    uint64_t seq = 0;       // bumps on every new spectrum (~10 per second)
  };
  Spectrum spectrum();
  double gain_db();  // < 0: the chip's AGC

private:
  std::string _tag = "radio";
  enum class Mode { Idle, Scan, Watch, Timing, Analyse };
  Kind _watch_kind = Kind::Analog;  // under _m
  Kind _live_kind = Kind::Analog;   // DSP thread: what the watch in hand decodes
  struct Bank {
    std::vector<uint8_t> data;
    uint64_t seq;
    uint32_t gen;
    double fs, centre_hz, shift_hz;
    double t_s;  // arrival (steady clock, s)
  };
  void measure(const Bank &b);  // levels + spectrum (DSP thread, watch mode)
  // A receiver gone deaf (DSP thread, about every ms, both video systems): what moves on each antenna path, in dBFS.
  void deaf_watch(float moving_a_db, float moving_b_db);
  int64_t _flat_since = 0, _reprogram_ms = 0;
  int _heard = 0, _flat_tries = 0;
  bool _fe_renew = false;  // a fresh decoder for the stream after a reprogram (the old one tried to lock on nothing)
  std::atomic<uint64_t> _reprograms{0};
  std::atomic<bool> _reopen_req{false};  // the app opens the adapter again (status_json: rx_state "error")
  void dsp_loop();
  void decode_loop();
  void on_bank(const uint8_t *b, size_t n, uint64_t seq, uint32_t gen, double fs, double centre, double shift);
  void tune(double hz, int rate_sel, bool watching = false, bool hdz = false);
  void handle_watch(Bank &b);
  void record_bank(const Bank &b);
  void handle_scan(Bank &b);
  void handle_timing(Bank &b);
  void handle_analyse(Bank &b);
  void analyse_tune();
  void scan_step_done();
  void unpack(const Bank &b, std::vector<cf> &out);
  void unpack_b(const Bank &b, std::vector<cf> &out);  // path B

  FrameSink _frames;
  LineSink _lines;
  StaticSink _statics;
  std::atomic<bool> _static{false}, _static_lines{false};
  arx::Snow _snow;  // decode thread (picture(): also the decoder's own picture thread)
  std::atomic<bool> _lowlat{false};
  double _dec_t = 0;  // decode thread: arrival of the block being decoded (stamped on its lines)
  void lowlat_thread();  // the calling thread into / out of the Pro Audio class as _lowlat changes
  // Local audio line: constructed with the Radio, but its ring is only allocated and its worker only started when
  // audio is enabled. Owned here so closing/reopening the radio also quiesces the audio tap.
  std::unique_ptr<arx::audio::AudioPipeline> _audio;
  std::atomic<float> _video_decode_age_ms{0};  // decode thread -> audio status (estimated video pipeline age)
  std::unique_ptr<wsdr::Receiver> _rx;
  mutable std::mutex _m;  // mode, pilots, status fields below
  Mode _mode = Mode::Idle;
  uint64_t _mode_epoch = 0;  // bumped on every mode change; the DSP thread restarts its state
  double _watch_hz = 0, _req_hz = 0;
  int _req_rate = 1;
  int _watch_rate = 1;
  double _gain_db = -1;
  bool _offset = true;
  // recording (DSP thread writes; the request is under _m)
  double _rec_req_s = 0;
  std::string _rec_req_prefix;
  FILE *_rec = nullptr, *_rec_b = nullptr;  // path A (PREFIX.cs16) and B (PREFIX_b.cs16)
  std::string _rec_prefix;
  uint64_t _rec_left = 0, _rec_samples = 0;
  double _rec_fs = 0, _rec_centre = 0, _rec_shift = 0;
  std::vector<Pilot> _pilots;
  bool _superspeed = false, _open = false;
  std::string _chip;

  // bank queue
  std::mutex _qm;
  std::condition_variable _qcv;
  std::deque<Bank> _q;
  std::vector<std::vector<uint8_t>> _pool;
  size_t _qcap = 512;  // 100 ms at 40 MS/s
  std::atomic<uint64_t> _banks{0}, _dropped{0}, _bytes{0};  // _bytes: IQ bytes from USB (speed test)

  std::thread _dsp;
  std::atomic<bool> _stop{false};

  // decode thread: watch mode runs demod on the DSP thread and the video decoder here (two cores)
  struct DBlock {
    std::shared_ptr<FrontEnd> fe;
    std::shared_ptr<arx::FpvdEngine> fd;  // ... or fpvDROID's decoder, and its block (d, bad: empty)
    arx::FpvdEngine::BlockPtr fb;
    std::vector<float> d;
    std::vector<uint8_t> bad;  // sparkle repair marks (empty when it is off)
    double t_s = 0;            // when its bank arrived from USB (steady clock, s)
    bool gap = false;          // samples were lost just before this block (decoder: FrontEnd::gap) ...
    uint64_t lost = 0;         // ... how many (0: not known)
  };
  std::thread _decoder;
  std::mutex _dqm;
  std::condition_variable _dqcv;
  std::deque<DBlock> _dq;
  std::vector<std::vector<float>> _dpool;
  std::atomic<uint64_t> _ddropped{0};
  double _dload = 0;

  // DSP-thread state
  uint64_t _epoch_seen = ~0ull;
  std::shared_ptr<FrontEnd> _fe;
  std::shared_ptr<arx::FpvdEngine> _fd;  // fpvDROID's decoder in place of it (one of the two at a time)
  arx::FpvdAntennas _fdab;
  std::atomic<bool> _fpvd{false};
  std::atomic<unsigned> _fpvd_opts{~0u};  // fpvd_bits()
  void new_fpvd(const Bank &b);
  void queue_block(DBlock blk);
  uint32_t _fe_gen = ~0u;
  double _fe_fs = 0, _fe_shift = 0;
  std::vector<cf> _iq, _iqb;
  // two-antenna video
  std::atomic<bool> _combine{false}, _fusion{false};
  std::atomic<bool> _hd{false}, _osd{false};
  bool _combine_was = false;  // DSP thread: what the last bank did (reset the combiner on a change)
  arx::Combiner _comb;
  double _comb_fs = 0;          // DSP thread, as the four below: the stream the combiner is following
  uint64_t _comb_seq = 0;
  uint32_t _comb_gen = 0;
  int _comb_lag = 0;            // the antennas' time offset last logged
  bool _comb_lag_said = false;
  int64_t _comb_t0_ms = 0;
  ComboStatus _comb_status;  // under _m
  // scan
  std::vector<double> _plan;
  size_t _step = 0;
  int _settle = 0;
  uint64_t _cap_last_seq = 0;
  uint64_t _dsp_last_seq = 0;  // the last bank demodulated, to spot banks lost before the next one
  std::vector<std::complex<int16_t>> _cap;
  size_t _cap_need = 0;
  double _cap_centre = 0;
  std::vector<Hump> _humps;  // this step's candidates (from the first kPsdSpan of the capture)  // hardware centre of the capture (humps are measured from it)
  double _resume_hz = 0;
  // load
  double _busy_s = 0, _load = 0;
  int64_t _load_t0_ms = 0;
  uint64_t _status_ticks = 0;
  // video stats for status
  DecoderStats _vstats;
  uint64_t _frames_at_last = 0;
  int64_t _fps_t0_ms = 0;
  float _fps = 0;
  // levels + spectrum (DSP thread writes, readers take _lm)
  std::mutex _lm;
  std::deque<Level> _levels;
  double _lv_acc_a = 0, _lv_acc_b = 0, _lv_t = 0;
  int64_t _lv_dc[4] = {};  // sums of I and Q, path A then B
  size_t _lv_n = 0;
  int _lv_banks = 0;
  std::vector<float> _sp_win;
  std::vector<cf> _sp_tmp;
  std::vector<double> _sp_acc;
  int _sp_frames = 0;
  int64_t _psd_t0_ms = 0;
  uint64_t _psd_banks = 0;
  Spectrum _spectrum;
  // timing only (requests under _m; the DSP thread's working copy below)
  std::vector<double> _time_req_hz;
  std::vector<double> _time_hz;
  double _time_centre = 0;
  int _time_rate = 2, _time_settle = 0;
  std::deque<Level> _tlevels[kMaxTimed];  // under _lm
  double _tl_acc_a[kMaxTimed] = {}, _tl_acc_b[kMaxTimed] = {}, _tl_t = 0, _tl_last = 0;
  int _tl_n = 0;
  std::vector<float> _tl_win;
  std::vector<cf> _tl_fa, _tl_fb;

  // signal analyser (the request under _m; the rest DSP thread)
  std::shared_ptr<arx::Analyser> _an_req, _an;
  arx::Analyser::Step _an_step;
  double _an_hz = 0;
  int _an_settle = 0;
  uint64_t _an_seq = 0;
  std::chrono::steady_clock::time_point _an_t0, _an_t1;  // this step: asked for, first bank of it
  int _an_again = 0;                                     // times it was started again

  // ---- HDZero (radio_hdz.cpp): DSP thread (unpack, gain, resampler) -> front-end thread (sync, FFT) ->
  // equalizer thread (equalizer, data link, block decode, colour; whole frames to _frames). The two threads start
  // with the first HDZero watch and end with close().
  void handle_watch_hdz(Bank &b);
  void begin_watch_hdz();  // DSP thread: a new HDZero watch
  void reset_hdz();        // DSP thread: a mode change (what is queued is of the watch before)
  void start_hdz();
  void stop_hdz();
  void hdz_frontend_loop();
  void hdz_equalize_loop();
  void hdz_gain(const Bank &b);
  void status_hdz(std::ostream &o);
  bool _hdz_started = false;  // DSP thread / close()
  std::unique_ptr<hdz::Resampler> _hrs;
  double _hrs_shift = 0;
  uint64_t _hwatch = 0;  // bumped by every new HDZero watch (a new front end)
  // HDZero's narrow band (540p60: the same OFDM on a 17 MHz clock, ~15 MHz wide) is found by trying: no frame for
  // kHdzHuntMs, the other band. Kept from watch to watch (the same quad is likely next).
  bool _hnarrow = false;       // DSP thread
  int64_t _hhunt_ms = 0;       // DSP thread: when the band was last chosen or last gave frames
  std::vector<int16_t> _hiq, _hiqb;
  std::atomic<bool> _hclean{true};    // set_hdz_clean
  uint64_t _hseq = 0;                 // DSP thread: the last bank's seq (a gap: placeholders stand in for the banks lost)
  std::atomic<uint64_t> _hfilled{0};  // banks stood in for
  std::atomic<uint64_t> _hblocks{0}, _hbad{0}, _hrepaired{0};  // blocks judged, received badly, and strays repaired
  void hdz_send(size_t pairs, bool two, bool lost, double t_s);  // _hiq (and _hiqb) to the front end
  std::unique_ptr<hdz::Resampler> _hrs_b;  // the second antenna's (Diversity on), else null
  struct HBlock {
    std::vector<std::complex<float>> y;  // 27 MS/s (narrow: 17), the carrier at 0 Hz
    std::vector<std::complex<float>> yb;  // the second antenna's, as many (empty: one antenna)
    uint64_t watch;
    bool narrow;
    double shift;
    double t_s;  // when its bank arrived
    bool lost;   // placeholders for samples the stream lost
  };
  static constexpr size_t kHdzFeQueue = 256;  // ~50 ms of banks
  std::thread _hfront;
  std::mutex _hfqm;
  std::condition_variable _hfqcv;
  std::deque<HBlock> _hfq;
  std::vector<std::vector<std::complex<float>>> _hfpool;
  struct HBatch {
    std::shared_ptr<hdz::FrontEnd> fe;
    std::vector<hdz::EqIn> syms;
    bool gap;  // batches before this one were dropped: the frame in progress is lost
    double t_s;
  };
  static constexpr size_t kHdzEqQueue = 256;  // ~50 ms, about 5 symbols each
  std::thread _heqz;
  std::mutex _heqm;
  std::condition_variable _heqcv;
  std::deque<HBatch> _heq;
  std::vector<std::vector<hdz::EqIn>> _hepool;
  std::atomic<bool> _hquit{false};
  std::atomic<uint64_t> _hfdropped{0}, _hedropped{0}, _hframes{0};
  // status (under _m)
  hdz::Status _hstat{};
  float _hfps = 0;
  double _hfload = 0, _heload = 0;
  int64_t _hlast_frame_ms = -1;
  const hdz::Mode *_hmode = nullptr;  // the last frame's
  hdz::Osd _hosd{};
  // gain: the level of the samples kept in the receiver's clean range (upstream rules.h GainControl: every 100 ms,
  // outside rms 85..260 towards 150, at most 6 dB up / 18 down, the stretch after a change skipped). The levels
  // for lap timing are moved by the difference to the slot's gate gain, so the gate sees one steady scale.
  double _hgain = 12;      // dB now (DSP thread; copy under _m for status)
  double _hgain_ref = 30;  // the slot's gate gain (the scale of the levels)
  double _hgain_max = 0;
  double _hg_pow = 0;
  int _hg_banks = 0;
  bool _hg_skip = false;
  double _hlevel_rms = 0;      // status
  float _lv_comp_db = 0;       // added to the levels measure() publishes (DSP thread)
  float _lv_comp_next = 0;
  int _lv_comp_delay = 0;      // banks until _lv_comp_next applies (the stream takes ~6 banks to change the gain)
  double _hgain_status = -1;   // under _m
};

int64_t now_ms();

}  // namespace kp
