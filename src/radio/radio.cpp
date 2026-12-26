#include "radio.h"
#include "audio_pipeline.h"
#include "mmcss.h"
#include "perf.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sstream>
#include <stdexcept>

#include "log.h"
#include "receiver.h"
#include "spectrum.h"
#include "stream88xx.h"

#include <sys/resource.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace kp {

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

namespace {
constexpr double kFs = 40e6;
constexpr double kEdge = 16.5e6;     // usable +- span at 40 MS/s (BW40 DFIR is flat to ~17 MHz)
constexpr double kStep = 20e6;       // a hump up to ~13 MHz wide is fully inside some step's span
constexpr double kCapture = 0.09;    // s of IQ per scan step (60 ms acquisition + ~300 lines)
constexpr double kPsdSpan = 0.012;   // s of it for the spectrum
constexpr int kSettleBanks = 40;     // ~8 ms after a retune (chip AGC)

// Raise this thread's priority (the USB stream thread must never miss a chip deadline; the DSP thread
// must keep up). Best effort: logs what the OS allowed.
void boost_thread(const char *what) {
#ifdef __APPLE__
  // macOS has no per-thread nice: the highest quality-of-service class instead (Apple silicon also keeps such a
  // thread on the performance cores)
  const int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  KP_LOGI("radio: %s thread QoS user-interactive: %s", what, rc == 0 ? "ok" : "refused");
#else
  const int tid = static_cast<int>(gettid());
  const int rc = setpriority(PRIO_PROCESS, tid, -10);
  KP_LOGI("radio: %s thread %d nice -10: %s", what, tid, rc == 0 ? "ok" : "refused");
#endif
}

// The decoder's own threads, at their start: "decode 2" (two-core decoding) raised like the decoding thread, as
// before; each named after its radio ("slot 2 decode 2", "slot 2 pictures") for the CPU readout.
void decoder_thread(const char *what) {
  if (std::strcmp(what, "decode 2") == 0) boost_thread(what);
  const char *tag = thread_tag();
  arx::perf::name_thread(std::string(tag ? tag : "radio") + " " + what);
}

std::vector<double> scan_plan() {
  std::vector<double> p;
  // the common analog bands first (A, B, E, F, R: 5645..5945), then the low band (L: 5362..5621)
  for (double c = 5652e6; c <= 5940e6; c += kStep) p.push_back(c);
  for (double c = 5370e6; c <= 5630e6; c += kStep) p.push_back(c);
  return p;
}
}  // namespace

Radio::Radio(FrameSink frames, LineSink lines, StaticSink statics)
    : _frames(std::move(frames)), _lines(std::move(lines)), _statics(std::move(statics)) {
  _audio = std::make_unique<arx::audio::AudioPipeline>();
}

Radio::~Radio() { close(); }

bool Radio::is_idle() {
  std::lock_guard<std::mutex> l(_m);
  return _mode == Mode::Idle;
}

void Radio::lowlat_thread() {
  thread_local int was = 0;
  const int on = _lowlat.load(std::memory_order_relaxed) ? 1 : 0;
  if (on == was) return;
  was = on;
  arx::mmcss_thread(on);
}

bool Radio::is_open() const {
  std::lock_guard<std::mutex> l(_m);
  return _open;
}

bool Radio::superspeed() const {
  std::lock_guard<std::mutex> l(_m);
  return _superspeed;
}

void Radio::open(int bus, const std::string &port) {
  close();
  if (_audio) _audio->set_thread_name(_tag + " audio");
  auto log = std::make_shared<Logger>();
  auto rx = std::make_unique<wsdr::Receiver>(log);
  wsdr::RxSettings s;
  s.freq = 5769e6;
  s.rate_sel = 1;  // 40 MS/s
  s.wide = true;
  s.agc = true;
  KP_LOGI("radio: opening adapter %s", bus < 0 ? "(first found)" : (std::to_string(bus) + "-" + port).c_str());
  rx->open(wsdr::kPid8812bu, s, bus, port, -1);
  const auto caps = rx->caps();
  KP_LOGI("radio: %s, USB %s, fastest continuous rate %.1f MS/s", caps.chip.c_str(), caps.superspeed ? "3" : "2",
          wsdr::Receiver::rate_of(caps.min_rate_sel) / 1e6);
  if (!caps.superspeed) {
    // 40 MS/s does not stream on USB 2; open at a rate it can, so the stream still comes up for diagnostics
    s.rate_sel = caps.min_rate_sel;
    rx->set(s);
  }
  {
    std::lock_guard<std::mutex> l(_m);
    _superspeed = caps.superspeed;
    _chip = caps.chip;
    _open = true;
    _mode = Mode::Idle;
    _mode_epoch++;
    _req_hz = s.freq;
    _req_rate = s.rate_sel;
  }
  _banks = 0;
  _bytes = 0;
  _dropped = 0;
  _reopen_req = false;
  _stop = false;
  _rx = std::move(rx);
  _fdab.new_adapter();
  _comb.forget();  // (no DSP thread yet) another adapter may be here now: its antennas' time offset is its own
  _ddropped = 0;
  _dsp = std::thread([this] { dsp_loop(); });
  kp::set_thread_hook(decoder_thread);  // two-core decoding: the second decoding thread raised like this one; names
  _decoder = std::thread([this] { decode_loop(); });
  _rx->start([this](const uint8_t *b, size_t n, const wsdr::BankMeta &m) {
    on_bank(b, n, m.seq, m.gen, m.fs, m.centre_hz, m.shift_hz);
  });
}

void Radio::close() {
  _stop = true;
  _qcv.notify_all();
  if (_rx) _rx->stop();
  if (_dsp.joinable()) _dsp.join();
  _dqcv.notify_all();
  if (_decoder.joinable()) _decoder.join();
  if (_audio) _audio->shutdown();  // after the DSP thread has stopped, so no audio tap can still be in flight
  {
    std::lock_guard<std::mutex> l(_dqm);
    _dq.clear();
  }
  stop_hdz();
  _fe.reset();
  _fd.reset();
  if (_rx) {
    _rx->close();
    _rx.reset();
    KP_LOGI("radio: closed");
  }
  std::lock_guard<std::mutex> l(_m);
  _open = false;
  _mode = Mode::Idle;
  std::lock_guard<std::mutex> q(_qm);
  _q.clear();
}

// Receiver stream thread: copy only.
void Radio::on_bank(const uint8_t *b, size_t n, uint64_t seq, uint32_t gen, double fs, double centre, double shift) {
  thread_local bool boosted = false;
  if (!boosted) {
    boosted = true;
    boost_thread("usb stream");
#ifdef ANALOGRX_SIM
    arx::perf::name_thread(_tag + " sim signal");  // the simulator makes the radio signal on this thread
#else
    arx::perf::name_thread(_tag + " usb");
#endif
  }
  lowlat_thread();
  std::vector<uint8_t> v;
  {
    std::lock_guard<std::mutex> l(_qm);
    if (!_pool.empty()) {
      v = std::move(_pool.back());
      _pool.pop_back();
    }
  }
  v.assign(b, b + n);
  {
    std::lock_guard<std::mutex> l(_qm);
    const double t_s = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    // full (100 ms); low latency: also banks over 8 ms old (a backlog: dropped, not shown late; a burst is kept)
    while (!_q.empty() && (_q.size() >= _qcap || (_lowlat && t_s - _q.front().t_s > 0.008))) {
      _pool.push_back(std::move(_q.front().data));
      _q.pop_front();
      _dropped++;
    }
    _q.push_back(Bank{std::move(v), seq, gen, fs, centre, shift, t_s});
  }
  _banks++;
  _bytes += n;
  _qcv.notify_one();
}

// Watching: the hardware centre on the 5 MHz grid whose offset from the pilot is nearest kAim (either side), so
// the video's swing (about +-2.5 MHz around the carrier) stays clear of the chip's DC point and inside the band.
static double offset_centre(double hz, double fs) {
  const double aim = fs >= 40e6 ? 6e6 : 4e6;
  const double c0 = std::round(hz / 5e6) * 5e6;
  double best = c0, err = 1e18;
  for (int k = -3; k <= 3; k++) {
    const double c = c0 + k * 5e6, e = std::fabs(std::fabs(hz - c) - aim);
    if (e < err) err = e, best = c;
  }
  return best;
}

bool Radio::set_offset_tuning(bool on) {
  std::lock_guard<std::mutex> l(_m);
  if (_offset == on) return false;
  _offset = on;
  return true;
}

void Radio::tune(double hz, int rate_sel, bool watching, bool hdz) {
  wsdr::RxSettings s = _rx->settings();
  s.freq = hz;
  {
    std::lock_guard<std::mutex> l(_m);
    // HDZero fills 23.4 MHz of the 40: it stays in the middle (its decoder takes the chip's DC filter out)
    s.centre = watching && _offset && !hdz ? offset_centre(hz, wsdr::Receiver::rate_of(rate_sel)) : 0;
  }
  if (s.centre > 0) KP_LOGI("radio: hardware centre %.0f MHz (pilot %+.1f MHz beside it, off the DC point)", s.centre / 1e6, (hz - s.centre) / 1e6);
  s.rate_sel = rate_sel;
  s.wide = true;
  s.allow_gapped = rate_sel == 0;  // 80 MS/s only gapped (timing only: a wide view of several channels)
  {
    std::lock_guard<std::mutex> l(_m);
    s.agc = _gain_db < 0;
    if (_gain_db >= 0) s.gain_db = _gain_db;
    if (hdz) s.agc = false, s.gain_db = _hgain;  // HDZero: its own gain (the chip's AGC steps upset its equalizer)
  }
  _rx->set(s);
  std::lock_guard<std::mutex> l(_m);
  _req_hz = hz;
  _req_rate = rate_sel;
}

void Radio::scan() {
  std::lock_guard<std::mutex> l(_m);
  _resume_hz = _mode == Mode::Watch ? _watch_hz : 0;
  _mode = Mode::Scan;
  _mode_epoch++;
}

void Radio::time_channels(const std::vector<double> &hz) {
  std::lock_guard<std::mutex> l(_m);
  _time_req_hz.assign(hz.begin(), hz.begin() + std::min<size_t>(hz.size(), kMaxTimed));
  _mode = Mode::Timing;
  _mode_epoch++;
}

void Radio::analyse(std::shared_ptr<arx::Analyser> an) {
  std::lock_guard<std::mutex> l(_m);
  if (_mode == Mode::Analyse && _an_req == an) return;  // already at it
  _an_req = std::move(an);
  _mode = Mode::Analyse;
  _mode_epoch++;
}

void Radio::watch(double hz, Kind kind) {
  std::lock_guard<std::mutex> l(_m);
  _watch_hz = hz;
  _watch_kind = kind;
  _mode = Mode::Watch;
  _mode_epoch++;
}

Kind Radio::watch_kind() const {
  std::lock_guard<std::mutex> l(_m);
  return _watch_kind;
}

void Radio::idle() {
  std::lock_guard<std::mutex> l(_m);
  _mode = Mode::Idle;
  _mode_epoch++;
}

void Radio::set_watch_rate(int rate_sel) {
  std::lock_guard<std::mutex> l(_m);
  _watch_rate = rate_sel;
}

void Radio::set_gain(double db) {
  std::lock_guard<std::mutex> l(_m);
  _gain_db = db;
}

void Radio::set_combine(bool on, bool fusion) {
  _fusion = fusion;
  _combine = on;
}

namespace {
unsigned fpvd_bits(const arx::FpvdOpts &o) {
  return o.comb | o.smooth << 1 | o.recover << 2 | o.noise << 3 | o.hold << 4 | o.levels << 5;
}
arx::FpvdOpts fpvd_opts(unsigned b) {
  arx::FpvdOpts o;
  o.comb = b & 1, o.smooth = b & 2, o.recover = b & 4, o.noise = b & 8, o.hold = b & 16, o.levels = b & 32;
  return o;
}
// fpvDROID's decoder's state as ours tells it: what the status, the log and the static (snow.h) go by
DecoderStats fpvd_stats(const arx::FpvdStats &f) {
  DecoderStats s;
  s.acquiring = f.acquiring;
  s.sign = f.sign, s.tip = f.tip, s.blank = f.blank;
  s.lines = f.lines, s.lines_locked = f.lines_locked, s.fields = f.fields, s.frames = f.frames;
  s.vfree = f.fields_coasted;
  s.acquisitions = f.acquisitions, s.losses = f.losses, s.rephases = f.rephases;
  s.lines_kept = f.rows_held;
  s.line_us = f.line_us;
  // a weak signal's lines held by their fold: in place, though few find their own sync. Not while nothing is there.
  s.lock_recent = f.holding ? (f.coasting ? 0.f : std::max(f.lock_recent, 0.6f)) : f.lock_recent;
  s.colour = f.colour, s.burst_err = f.burst_err;
  s.wide = f.wide;
  s.std_name = f.pal ? "PAL" : "NTSC";
  return s;
}
}  // namespace

void Radio::set_fpvd(bool on, const arx::FpvdOpts &o) {
  _fpvd_opts = fpvd_bits(o);
  _fpvd = on;
}

void Radio::record(double seconds, const std::string &prefix) {
  std::lock_guard<std::mutex> l(_m);
  _rec_req_s = seconds;
  _rec_req_prefix = prefix;
}

void Radio::set_audio(bool on, int carrier_hz, int volume) {
  arx::audio::AudioConfig cfg;
  cfg.carrier_hz = carrier_hz;
  cfg.volume = volume;
  set_audio(on, cfg);
}

void Radio::set_audio(bool on, const arx::audio::AudioConfig &cfg) {
  if (!_audio) return;
  _audio->configure(on, cfg);
}

void Radio::audio_capture_noise(double seconds) {
  if (_audio) _audio->request_noise_capture(seconds);
}

void Radio::audio_clear_ai_noise_source() {
  if (_audio) _audio->request_ai_noise_clear();
}

bool Radio::audio_start_recording(const std::string &path) {
  return _audio ? _audio->start_audio_recording(path) : false;
}

void Radio::audio_stop_recording() {
  if (_audio) _audio->stop_audio_recording();
}

arx::audio::AudioStats Radio::audio_stats() const {
  if (!_audio) return {};
  return _audio->stats();
}

std::string Radio::audio_status_json() const {
  if (!_audio) return "{\"enabled\":false}";
  return _audio->status_json(_video_decode_age_ms.load(std::memory_order_relaxed), _dropped.load(std::memory_order_relaxed),
                             _ddropped.load(std::memory_order_relaxed));
}

std::vector<Pilot> Radio::pilots() {
  std::lock_guard<std::mutex> l(_m);
  return _pilots;
}

void Radio::unpack(const Bank &b, std::vector<cf> &out) {
  const size_t ns = b.data.size() / 8;
  out.resize(ns);
  const uint8_t *p = b.data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    out[i] = cf(static_cast<float>(wsdr::la_i(w)), static_cast<float>(wsdr::la_q(w)));
  }
}

void Radio::unpack_b(const Bank &b, std::vector<cf> &out) {
  const size_t ns = b.data.size() / 8;
  out.resize(ns);
  const uint8_t *p = b.data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    // path B: I [35:24], Q [47:36] (kDmaBothPaths8822b), sign-extended like la_i / la_q
    out[i] = cf(static_cast<float>(static_cast<int64_t>(w << 28) >> 52), static_cast<float>(static_cast<int64_t>(w << 16) >> 52));
  }
}

void Radio::dsp_loop() {
  boost_thread("dsp");
  arx::perf::name_thread(_tag + " demod");
  Bank b;
  _load_t0_ms = now_ms();
  while (!_stop) {
    {
      std::unique_lock<std::mutex> l(_qm);
      _qcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_q.empty() || _stop; });
      if (_q.empty()) {
        if (_rx && !_rx->status().running) {
          KP_LOGE("radio: receiver stopped: %s", _rx->status().error.c_str());
          break;
        }
        continue;
      }
      b = std::move(_q.front());
      _q.pop_front();
    }
    const auto t0 = std::chrono::steady_clock::now();
    Mode mode;
    uint64_t epoch;
    {
      std::lock_guard<std::mutex> l(_m);
      mode = _mode;
      epoch = _mode_epoch;
    }
    const bool fresh = epoch != _epoch_seen;
    _epoch_seen = epoch;
    if (fresh) {
      // a mode change: set the radio up for it (a new watch builds a new decoder)
      _fe.reset();
      _fd.reset();
      _fe_gen = ~0u;
      reset_hdz();
      _live_kind = Kind::Analog;
      _heard = _flat_tries = 0, _flat_since = 0, _fe_renew = false;
      _lv_comp_db = _lv_comp_next = 0;
      _lv_comp_delay = 0;
      if (mode == Mode::Watch) {
        std::lock_guard<std::mutex> l(_m);
        _live_kind = _watch_kind;
      }
      if (mode == Mode::Watch && _live_kind == Kind::Hdz) {
        double hz;
        {
          std::lock_guard<std::mutex> l(_m);
          hz = _watch_hz;
        }
        begin_watch_hdz();
        KP_LOGI("radio: watch %.3f MHz as HDZero at 40 MS/s, gain %.0f dB", hz / 1e6, _hgain);
        tune(hz, 1, true, true);
      } else if (mode == Mode::Watch) {
        double hz;
        {
          std::lock_guard<std::mutex> l(_m);
          hz = _watch_hz;
        }
        // Watch at 40 MS/s with the chip's AGC. At 20 MS/s (20 MHz channel) the X200 Pro's adapter streams
        // runs of 120 frozen samples (~3900/s with AGC: grey streaks with a coloured tail); fixed gain avoids
        // them only below saturation. 40 MS/s: none, and 60 s with colour decoding: 0 bank-deadline restarts.
        KP_LOGI("radio: watch %.3f MHz", hz / 1e6);
        int rate;
        {
          std::lock_guard<std::mutex> l(_m);
          rate = _watch_rate;
        }
        tune(hz, rate, true);
      } else if (mode == Mode::Scan) {
        _plan = scan_plan();
        _step = 0;
        _cap.clear();
        _settle = -1;
        KP_LOGI("radio: scan, %zu steps", _plan.size());
        tune(_plan[0], 1);
      } else if (mode == Mode::Analyse) {
        {
          std::lock_guard<std::mutex> l(_m);
          _an = _an_req;
          _vstats = DecoderStats{};  // no video in this mode
          _fps = 0;
        }
        KP_LOGI("radio: signal analyser");
        if (_an) analyse_tune();
      } else if (mode == Mode::Timing) {
        {
          std::lock_guard<std::mutex> l(_m);
          _time_hz = _time_req_hz;
          _vstats = DecoderStats{};  // no video in this mode: no stale picture numbers in the status
          _fps = 0;
        }
        if (!_time_hz.empty()) {
          const auto [lo, hi] = std::minmax_element(_time_hz.begin(), _time_hz.end());
          const double span = *hi - *lo;
          _time_centre = (*lo + *hi) / 2;
          _time_rate = _time_hz.size() == 1 ? 2 : span <= 20e6 ? 1 : 0;  // 20 MS/s, 40 MS/s, 80 MS/s gapped
          _time_settle = -1;
          _tl_n = 0;
          _tl_last = 0;
          std::string list;
          for (double h : _time_hz) list += (list.empty() ? "" : ", ") + std::to_string(static_cast<int>(h / 1e6));
          KP_LOGI("radio: timing only, %s MHz at %s", list.c_str(),
                  _time_rate == 2 ? "20 MS/s" : _time_rate == 1 ? "40 MS/s" : "80 MS/s gapped");
          // one channel: beside it (off the DC point) like watch; several: the middle (between the carriers)
          tune(_time_hz.size() == 1 ? _time_hz[0] : _time_centre, _time_rate, _time_hz.size() == 1);
        }
      }
    }
    switch (mode) {
    case Mode::Watch:
      if (_live_kind == Kind::Hdz) handle_watch_hdz(b);
      else handle_watch(b);
      break;
    case Mode::Scan: handle_scan(b); break;
    case Mode::Timing: handle_timing(b); break;
    case Mode::Analyse: handle_analyse(b); break;
    case Mode::Idle: break;
    }
    {
      std::lock_guard<std::mutex> l(_qm);
      if (_pool.size() < _qcap) _pool.push_back(std::move(b.data));
    }
    _busy_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const int64_t t = now_ms();
    if (t - _load_t0_ms >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      _load = _busy_s / ((t - _load_t0_ms) / 1000.0);
      _busy_s = 0;
      _load_t0_ms = t;
      if (++_status_ticks % 5 == 0 && _mode == Mode::Watch && _watch_kind == Kind::Hdz)
        KP_LOGI("status: watch %.1f MHz HDZero, cpu dsp %.0f%% front end %.0f%% equalize+decode %.0f%%, dropped usb %llu "
                "front end %llu equalize %llu, restarts %llu, %s carrier %.0f Hz clock %.1f ppm evm %.1f dB, fps %.0f, "
                "gain %.0f dB level %.0f", _watch_hz / 1e6, _load * 100, _hfload * 100, _heload * 100,
                (unsigned long long)_dropped.load(), (unsigned long long)_hfdropped.load(),
                (unsigned long long)_hedropped.load(), (unsigned long long)(_rx ? _rx->status().restarts : 0),
                _hstat.locked ? "locked" : "searching", _hstat.carrier_hz, _hstat.clock_ppm, _hstat.evm_db, _hfps,
                _hgain_status, _hlevel_rms);
      else if (_status_ticks % 5 == 0 && _mode == Mode::Watch)
        KP_LOGI("status: watch %.1f MHz, cpu demod %.0f%% decode %.0f%%, dropped usb %llu decode %llu, restarts %llu, "
                "%s %s lock %.2f fps %.0f, acq %llu lost %llu rephase %llu, fields kept going %llu, gaps bridged %llu cut %llu", _watch_hz / 1e6, _load * 100, _dload * 100,
                (unsigned long long)_dropped.load(), (unsigned long long)_ddropped.load(),
                (unsigned long long)(_rx ? _rx->status().restarts : 0), _vstats.std_name,
                _vstats.colour ? "colour" : "grey", _vstats.lock_recent, _fps,
                (unsigned long long)_vstats.acquisitions, (unsigned long long)_vstats.losses,
                (unsigned long long)_vstats.rephases, (unsigned long long)_vstats.vfree, (unsigned long long)_vstats.bridged,
                (unsigned long long)_vstats.vgaps);
    }
  }
}

// fpvDROID's decoder for this stream
void Radio::new_fpvd(const Bank &b) {
  arx::FpvdEngine::LineSink lines;
  if (_lines) lines = [this](const arx::FpvdLine &l) {
    if (_snow.shown() || !_static_lines.load(std::memory_order_relaxed))
      _lines({l.data, l.width, l.row, l.field, l.active, l.pal ? &kPal : &kNtsc, _dec_t});
  };
  _fd = std::make_shared<arx::FpvdEngine>(b.fs, b.shift_hz, [this](const arx::FpvdPicture &p) {
    const Frame f{p.data, p.width, p.height, p.pal ? &kPal : &kNtsc};
    if (_snow.picture()) _frames(f);
    else if (_statics) _statics(f, true);
  }, std::move(lines), [this] {
    set_thread_tag(_tag.c_str());
    run_thread_hook("pictures");
  });
#ifdef ANALOGRX_SIM
  _fdab.set_repair(false);  // (its signal never went through the chip: nothing to undo)
#endif
  _fdab.reset(b.fs, b.shift_hz);
  KP_LOGI("radio: analog by fpvDROID's decoder, both antennas");
}

void Radio::handle_watch(Bank &b) {
  lowlat_thread();  // the DSP thread
  double req;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
  }
  // ignore banks from before the retune
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3) return;
  // banks missing before this one (dropped from the full queue when the PC fell behind, a late bank, a restart): the
  // decoder is told, so it doesn't draw on across the hole as if the samples were continuous (which shifts the picture)
  bool gap = false;
  uint64_t lost = 0;  // samples at the decoder's rate, 0: not known
  bool new_stream = false;  // a fresh video decoder for a new watch/restart: the audio tap gets a discontinuity too
  const bool fpvd = _fpvd.load();
  if (!(fpvd ? _fd != nullptr : _fe != nullptr) || b.fs != _fe_fs || b.shift_hz != _fe_shift || (_fe_renew && b.gen != _fe_gen)) {
    _fe_renew = false;
    new_stream = true;
    _fe.reset(), _fd.reset();
    if (fpvd) new_fpvd(b);
    else {
    DecoderOpts o;  // AnalogRX low latency: every line to _lines
    if (_lines) o.lines = [this](const Line &l) {  // stamped with when its samples came in from USB
      Line c = l;
      c.t_s = _dec_t;
      if (_snow.shown() || !_static_lines.load(std::memory_order_relaxed)) _lines(c);
    };
    _fe = std::make_shared<FrontEnd>(b.fs, b.shift_hz, [this](const Frame &f) {
      if (_snow.picture()) _frames(f);
      else if (_statics) _statics(f, true);
    }, o);
    }
    _fe_fs = b.fs;
    _fe_shift = b.shift_hz;
  } else if (b.gen != _fe_gen) {
    gap = true;
    // same settings: keep the decoder; it re-phases onto the restarted stream within a few lines
    std::string why;
    if (_rx) why = _rx->status().last_fault;
    KP_LOGW("radio: stream restarted (gen %u, %s), decoder keeps going", b.gen, why.c_str());
  } else if (b.seq != _dsp_last_seq + 1) {
    gap = true;
    if (b.seq > _dsp_last_seq)
      lost = static_cast<uint64_t>(static_cast<double>((b.seq - _dsp_last_seq - 1) * (b.data.size() / 8)) * (fpvd ? _fd->fs_demod() : _fe->fs_demod()) / b.fs);
  }
  _dsp_last_seq = b.seq;
  _fe_gen = b.gen;
  if (_fe) {  // HD (steady picture, channel filter) and Sharp OSD (clean colour at sharp edges, still weave)
    PictureOpts po;
    po.denoise = po.channel_filter = _hd.load();
    po.edge_colour = po.still_weave = _osd.load();
    _fe->set_picture(po);
  }
  unpack(b, _iq);
  const bool comb = !fpvd && _combine.load();
  unpack_b(b, _iqb);  // always: cheap
  measure(b);
  record_bank(b);  // both paths as they came in
  if (comb != _combine_was || b.fs != _comb_fs) {
    _comb.reset(b.fs);
    if (comb != _combine_was && !fpvd) KP_LOGI("radio: video antennas %s", comb ? "A + B combined" : "A only");
    _combine_was = comb;
    _comb_fs = b.fs;
  } else if (b.seq != _comb_seq + 1 || b.gen != _comb_gen) {
    _comb.cut();
    _fdab.cut();
  }
  _comb_seq = b.seq;
  _comb_gen = b.gen;
  _comb.set_fusion(_fusion.load());
  if (comb) _comb.process(_iq.data(), _iqb.data(), std::min(_iq.size(), _iqb.size()));
  if (fpvd) {
    double gain;
    {
      std::lock_guard<std::mutex> l(_m);
      gain = _gain_db;
    }
    flush_denormals();
    _fdab.process(_iq.data(), _iqb.data(), std::min(_iq.size(), _iqb.size()), gain);
  }
  const int64_t tnow = now_ms();
  if (tnow - _comb_t0_ms >= 1000) {
    _comb_t0_ms = tnow;
    ComboStatus cs;
    cs.on = comb || fpvd;
    if (comb) cs.s = _comb.take_stats();
    if (fpvd) {
      const auto s = _fdab.take_stats();
      cs.s.snr_a_db = s.snr_a_db, cs.s.snr_b_db = s.snr_b_db, cs.s.snr_c_db = s.snr_c_db, cs.s.b_share = s.b_share;
      cs.s.a_fade = s.a_fade, cs.s.rescued = s.rescued, cs.s.coherence = s.coherence, cs.s.lag = s.lag, cs.s.lag_measured = s.lag_measured;
    }
    if (cs.on && cs.s.lag_measured && (cs.s.lag != _comb_lag || !_comb_lag_said)) {
      _comb_lag = cs.s.lag, _comb_lag_said = true;
      KP_LOGI("radio: antenna B is %+d samples ahead of A at %.0f MS/s%s", _comb_lag, b.fs / 1e6, _comb_lag ? ": lined up" : "");
    }
    std::lock_guard<std::mutex> l(_m);
    _comb_status = cs;
  }
  if (fpvd) {
    _fd->set(fpvd_opts(_fpvd_opts.load()));
    DBlock blk;
    blk.fd = _fd;
    blk.fb = _fd->demod(_iq.data(), _iq.size(), gap, lost);
    blk.t_s = b.t_s;
    if (_audio) {  // local audio tap: read-only copy of the discriminator output, no video allocation, no wait
      const auto &ds = arx::FpvdEngine::samples(*blk.fb);
      _audio->tap(ds.data(), ds.size(), b.t_s, _fd->fs_demod(), gap || new_stream);
    }
    queue_block(std::move(blk));
    return;
  }
  std::vector<float> d;
  {
    std::lock_guard<std::mutex> l(_dqm);
    if (!_dpool.empty()) {
      d = std::move(_dpool.back());
      _dpool.pop_back();
    }
  }
  std::vector<uint8_t> bad;
  _fe->demod(_iq.data(), _iq.size(), d, &bad);
  if (_audio)  // local audio tap at the DSP output: only copies into the lock-free ring (or drops when audio is behind)
    _audio->tap(d.data(), d.size(), b.t_s, _fe->fs_demod(), gap || new_stream);
  DBlock blk;
  blk.fe = _fe, blk.d = std::move(d), blk.bad = std::move(bad), blk.t_s = b.t_s, blk.gap = gap, blk.lost = lost;
  queue_block(std::move(blk));
}

// A block to the decode thread; what waits too long is dropped, and the block after it told
void Radio::queue_block(DBlock blk) {
  {
    std::lock_guard<std::mutex> l(_dqm);
    // ~26 ms behind (low latency: over 8 ms since the oldest arrived): drop the oldest (the decoder re-phases)
    const double tq = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    while (!_dq.empty() && (_dq.size() >= 128 || (_lowlat && tq - _dq.front().t_s > 0.008))) {
      DBlock &old = _dq.front(), &next = _dq.size() > 1 ? _dq[1] : blk;  // the block after it carries the gap
      if (old.fd) {
        if (next.fd == old.fd) old.fd->drop(std::move(old.fb), *next.fb);
      } else {
        const bool known = (!old.gap || old.lost) && (!next.gap || next.lost);
        next.lost = known ? next.lost + old.lost + old.d.size() : 0;
        next.gap = true;
        _dpool.push_back(std::move(old.d));
      }
      _dq.pop_front();
      _ddropped++;
    }
    _dq.push_back(std::move(blk));
  }
  _dqcv.notify_one();
}

// AnalogRX: the power on each antenna path (~1 ms points) and an averaged spectrum of path A (~10/s).
// Total power of the stream, i.e. of the ~35 MHz the chip passes around the pilot's channel; the next
// raceband channel (37 MHz away) is mostly outside it.
void Radio::measure(const Bank &b) {
  const size_t ns = b.data.size() / 8;
  const uint8_t *p = b.data.data();
  double pa = 0, pb = 0;
  int64_t dc[4] = {};
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    const int ai = wsdr::la_i(w), aq = wsdr::la_q(w);
    // path B: I [35:24], Q [47:36] (kDmaBothPaths8822b), sign-extended like la_i / la_q
    const int bi = static_cast<int>(static_cast<int64_t>(w << 28) >> 52);
    const int bq = static_cast<int>(static_cast<int64_t>(w << 16) >> 52);
    pa += ai * ai + aq * aq;
    pb += bi * bi + bq * bq;
    dc[0] += ai, dc[1] += aq, dc[2] += bi, dc[3] += bq;
  }
  for (int k = 0; k < 4; k++) _lv_dc[k] += dc[k];
  // HDZero: the gain moves with the signal; the levels stay on the gate gain's scale (a change lands ~6 banks on)
  if (_lv_comp_delay > 0 && --_lv_comp_delay == 0) _lv_comp_db = _lv_comp_next;
  if (_lv_n == 0) _lv_t = b.t_s;
  _lv_acc_a += pa;
  _lv_acc_b += pb;
  _lv_n += ns;
  if (++_lv_banks >= 5) {  // 5 banks of 8192 at 40 MS/s ~ 1 ms
    constexpr double fs2 = 2048.0 * 2048.0;  // 12-bit full scale
    auto db = [](double pw) { return static_cast<float>(10 * std::log10(pw / fs2 + 1e-12)); };
    const Level lv{_lv_t, db(_lv_acc_a / _lv_n) + _lv_comp_db, db(_lv_acc_b / _lv_n) + _lv_comp_db};
    const auto still = [&](int k) {  // the level that does not move: the chip's own DC
      const double i = static_cast<double>(_lv_dc[k]) / _lv_n, q = static_cast<double>(_lv_dc[k + 1]) / _lv_n;
      return i * i + q * q;
    };
    deaf_watch(db(std::max(0.0, _lv_acc_a / _lv_n - still(0))), db(std::max(0.0, _lv_acc_b / _lv_n - still(2))));
    std::fill(std::begin(_lv_dc), std::end(_lv_dc), 0);
    std::lock_guard<std::mutex> l(_lm);
    _levels.push_back(lv);
    while (_levels.size() > 30000) _levels.pop_front();
    _lv_acc_a = _lv_acc_b = 0;
    _lv_n = 0;
    _lv_banks = 0;
  }
  // spectrum: a Hann-windowed 1024-point FFT of the start of every 4th bank, averaged, published every ~100 ms
  constexpr int kN = 1024;
  if ((_psd_banks++ & 3) == 0 && _iq.size() >= static_cast<size_t>(kN)) {
    if (_sp_win.empty()) {
      _sp_win.resize(kN);
      _sp_acc.assign(kN, 0.0);
      for (int i = 0; i < kN; i++) _sp_win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * M_PI * i / kN));
    }
    _sp_tmp.resize(kN);
    for (int i = 0; i < kN; i++) _sp_tmp[i] = _iq[i] * _sp_win[i];
    fft_inplace(_sp_tmp.data(), kN);
    for (int i = 0; i < kN; i++) _sp_acc[i] += std::norm(_sp_tmp[i]);
    _sp_frames++;
  }
  const int64_t t = now_ms();
  if (t - _psd_t0_ms >= 100 && _sp_frames > 0) {
    // dBFS: a full-scale carrier (amplitude 2048) in one bin reads 0 dB (Hann coherent gain: sum = N/2)
    const double ref = std::pow(2048.0 * kN / 2, 2) * _sp_frames;
    std::vector<float> db(kN);
    for (int k = 0; k < kN; k++)
      db[k] = static_cast<float>(10 * std::log10(_sp_acc[(k + kN / 2) % kN] / ref + 1e-15));  // fftshift
    std::fill(_sp_acc.begin(), _sp_acc.end(), 0.0);
    _sp_frames = 0;
    _psd_t0_ms = t;
    std::lock_guard<std::mutex> l(_lm);
    _spectrum.centre_hz = b.centre_hz;
    _spectrum.fs = b.fs;
    _spectrum.db = std::move(db);
    _spectrum.seq++;
  }
}

// A receiver gone deaf. Seen in flight by Uncle-Wade on an 8812BU: the picture black at once with no static, both
// antennas together, for 35-45 s and through stream restarts, the adapter streaming all along. wifi-sdr has measured
// the same (Session::tune): the chip's synth has to latch its channel again, which only a tuning does. The watch and
// the reprogramming are after Uncle-Wade's fork of Play RX (GPL-2.0); how deaf is told is our own.
//
// A receiver that works always has its own noise, and that grows with the gain. Measured on an 8812BU (2026-12-23,
// 5658 and 5880 MHz, 20 and 40 MS/s, fixed gain 0 / 10 / 20 / 30 / 45 dB), what moves on the quieter path was -63 / -56 /
// -47 / -41 / -25 dBFS. The limit runs 8 dB or more under that, so no transmitter (static) is never deaf. (A limit
// that asks for a set distance below the chip's DC, as in the fork, calls that adapter deaf at gain 0.) And only a radio
// that has been heard since its watch began can go deaf: an adapter quieter than the one measured is left alone.
//  - both paths under the limit for 60 ms: the radio reprogrammed (a hole of ~78 ms), again 300 ms later
//  - still deaf after two: the adapter opened again (~2 s), at most every 10 s, 20 s, 40 s, then a minute
namespace {
std::atomic<int> g_deaf_reopens{0};  // in a row, of any radio (a radio opened again is a new Radio)
std::atomic<int64_t> g_deaf_reopen_ms{0};
}

void Radio::deaf_watch(float a_db, float b_db) {
  constexpr int64_t kFlatMs = 60, kRetryMs = 300;
  constexpr int kTries = 2, kHeard = 200;  // kHeard: ~0.2 s
#ifdef ANALOGRX_SIM
  const float limit = -75;  // the simulator's noise does not follow the gain
#else
  double gain;
  {
    std::lock_guard<std::mutex> l(_m);
    gain = _live_kind == Kind::Hdz ? _hgain : _gain_db;
  }
  if (gain < 0) gain = 20;  // the chip's own gain control: not known, and high when there is little to hear
  const float limit = static_cast<float>(-76 + 0.9 * gain);
#endif
  if (_reopen_req) return;
  if (a_db > limit || b_db > limit) {
    _flat_since = 0;
    if (_heard < kHeard) _heard++;
    if (_flat_tries && now_ms() - _reprogram_ms > 1000) {
      KP_LOGI("radio: hearing again after reprogramming (%d)", _flat_tries);
      _flat_tries = 0;
    }
    if (g_deaf_reopens && now_ms() - g_deaf_reopen_ms > 120000) g_deaf_reopens = 0;
    return;
  }
  if (_heard < kHeard) return;
  const int64_t t = now_ms();
  if (!_flat_since) _flat_since = t;
  if (t - _flat_since < kFlatMs || (_flat_tries && t - _reprogram_ms < kRetryMs)) return;
  if (_flat_tries < kTries) {
    _flat_tries++;
    _reprogram_ms = t;
    _reprograms++;
    _fe_renew = true;
    KP_LOGW("radio: gone deaf (moving A %.1f B %.1f dBFS, under %.1f): reprogramming it (%d)", a_db, b_db, limit, _flat_tries);
    if (_rx) _rx->reprogram();
    return;
  }
  const int n = g_deaf_reopens;
  if (n && t - g_deaf_reopen_ms < std::min<int64_t>(10000LL << std::min(n - 1, 3), 60000)) return;
  g_deaf_reopens = n + 1;
  g_deaf_reopen_ms = t;
  KP_LOGW("radio: still deaf after reprogramming: the adapter is opened again");
  _reopen_req = true;
}

std::vector<Radio::Level> Radio::levels_since(double after_s) {
  std::lock_guard<std::mutex> l(_lm);
  std::vector<Level> out;
  auto it = std::upper_bound(_levels.begin(), _levels.end(), after_s,
                             [](double t, const Level &lv) { return t < lv.t_s; });
  out.assign(it, _levels.end());
  return out;
}

std::vector<Radio::Level> Radio::levels_since(double after_s, int ch) {
  std::lock_guard<std::mutex> l(_lm);
  std::vector<Level> out;
  if (ch < 0 || ch >= kMaxTimed) return out;
  const auto &q = _tlevels[ch];
  auto it = std::upper_bound(q.begin(), q.end(), after_s, [](double t, const Level &lv) { return t < lv.t_s; });
  out.assign(it, q.end());
  return out;
}

// Timing only: each channel's power on both antenna paths, about one point per millisecond (gapped: one per
// capture, ~1.6 ms apart). One channel: the whole band (no FFT); several: an FFT of part of each bank, the power
// within +-kHalf of each carrier. dBFS like measure(): the mean power per sample in that band.
void Radio::handle_timing(Bank &b) {
  if (_time_hz.empty()) return;
  const double req = _time_hz.size() == 1 ? _time_hz[0] : _time_centre;
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3) return;  // still the previous tuning
  if (_time_settle < 0) _time_settle = 20;  // the tuner and filters settle
  if (_time_settle > 0) {
    _time_settle--;
    return;
  }
  const size_t ns = b.data.size() / 8;
  const uint8_t *p = b.data.data();
  const size_t nch = _time_hz.size();
  auto sx = [](uint64_t w, int sh) { return static_cast<int>(static_cast<int64_t>(w << sh) >> 52); };
  if (nch == 1) {
    double pa = 0, pb = 0;
    for (size_t i = 0; i < ns; i++) {
      uint64_t w;
      std::memcpy(&w, p + 8 * i, 8);
      const int ai = wsdr::la_i(w), aq = wsdr::la_q(w), bi = sx(w, 28), bq = sx(w, 16);
      pa += ai * ai + aq * aq;
      pb += bi * bi + bq * bq;
    }
    if (_tl_n == 0) _tl_t = b.t_s;
    _tl_acc_a[0] += pa / std::max<size_t>(ns, 1);
    _tl_acc_b[0] += pb / std::max<size_t>(ns, 1);
  } else {
    // one FFT look per ~1 ms is plenty for timing: a continuous 40 MS/s stream (~5000 banks a second) is thinned
    // to that, so the load stays small (gapped banks are ~1.6 ms apart: all of them)
    if (b.t_s - _tl_last < 0.0009) return;
    _tl_last = b.t_s;
    constexpr int kN = 1024;
    if (_tl_win.empty()) {
      _tl_win.resize(kN);
      for (int i = 0; i < kN; i++) _tl_win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * M_PI * i / kN));
    }
    _tl_fa.resize(kN);
    _tl_fb.resize(kN);
    double win2 = 0;
    for (float v : _tl_win) win2 += static_cast<double>(v) * v;
    const double fs = b.fs, bin_hz = fs / kN;
    // each carrier's band: +-9 MHz holds most of an analog FM video signal, so its power hardly depends on the
    // picture; narrower when channels sit closer (never past halfway to the neighbour)
    double kHalf = 9e6;
    for (size_t c1 = 0; c1 < nch; c1++)
      for (size_t c2 = c1 + 1; c2 < nch; c2++) kHalf = std::min(kHalf, 0.45 * std::fabs(_time_hz[c1] - _time_hz[c2]));
    const int segs = static_cast<int>(std::max<size_t>(1, ns / kN));  // the whole bank: a short capture is noisy
    double ea[kMaxTimed] = {}, eb[kMaxTimed] = {};
    int done = 0;
    for (int sgi = 0; sgi < segs && static_cast<size_t>(sgi + 1) * kN <= ns; sgi++, done++) {
      const size_t off = static_cast<size_t>(sgi) * kN;
      for (int i = 0; i < kN && off + i < ns; i++) {
        uint64_t w;
        std::memcpy(&w, p + 8 * (off + i), 8);
        _tl_fa[i] = cf(static_cast<float>(wsdr::la_i(w)), static_cast<float>(wsdr::la_q(w))) * _tl_win[i];
        _tl_fb[i] = cf(static_cast<float>(sx(w, 28)), static_cast<float>(sx(w, 16))) * _tl_win[i];
      }
      fft_inplace(_tl_fa.data(), kN);
      fft_inplace(_tl_fb.data(), kN);
      for (size_t c = 0; c < nch; c++) {
        const double off_hz = _time_hz[c] - b.centre_hz;
        const int k0 = static_cast<int>(std::floor((off_hz - kHalf) / bin_hz)), k1 = static_cast<int>(std::ceil((off_hz + kHalf) / bin_hz));
        for (int k = k0; k <= k1; k++) {
          if (k <= -kN / 2 || k >= kN / 2) continue;  // outside the capture
          const int bin = (k + kN) % kN;
          ea[c] += std::norm(_tl_fa[bin]);
          eb[c] += std::norm(_tl_fb[bin]);
        }
      }
    }
    if (done == 0) return;
    if (_tl_n == 0) _tl_t = b.t_s;
    // Parseval with the window: band energy / (N * sum w^2) = the band's mean power per sample
    for (size_t c = 0; c < nch; c++) {
      _tl_acc_a[c] += ea[c] / (kN * win2 * done);
      _tl_acc_b[c] += eb[c] / (kN * win2 * done);
    }
  }
  _tl_n++;
  // a point per ~1 ms of arrivals (gapped banks are further apart: one each)
  // one point per ~5 ms (several captures averaged: an analog picture's power wanders line by line); one
  // channel (the whole band, every sample): per ~1 ms like watch
  if (b.t_s - _tl_t < (nch == 1 ? 0.001 : 0.005)) return;
  constexpr double fs2 = 2048.0 * 2048.0;  // 12-bit full scale
  auto db = [](double pw) { return static_cast<float>(10 * std::log10(pw / fs2 + 1e-12)); };
  {
    std::lock_guard<std::mutex> l(_lm);
    for (size_t c = 0; c < nch; c++) {
      _tlevels[c].push_back({_tl_t, db(_tl_acc_a[c] / _tl_n), db(_tl_acc_b[c] / _tl_n)});
      while (_tlevels[c].size() > 30000) _tlevels[c].pop_front();
    }
  }
  for (size_t c = 0; c < nch; c++) _tl_acc_a[c] = _tl_acc_b[c] = 0;
  _tl_n = 0;
}

// The next step of the sweep: 40 MS/s at one fixed gain (the chip's own gain control would put every step on another scale)
void Radio::analyse_tune() {
  wsdr::RxSettings s = _rx->settings();
  s.freq = _an_hz = _an->next_centre();
  s.centre = 0;
  s.rate_sel = 1;
  s.wide = true;
  s.allow_gapped = false;
  s.agc = false;
  s.gain_db = arx::Analyser::kGainDb;
  _an_step.gain_db = s.gain_db;
  _an_step.overload = false;
  _an_step.a.clear();
  _an_step.b.clear();
  _an_settle = kSettleBanks;
  _an_t0 = std::chrono::steady_clock::now(), _an_t1 = {};
  _an_again = 0;
  _rx->set(s);
  std::lock_guard<std::mutex> l(_m);
  _req_hz = s.freq;
  _req_rate = s.rate_sel;
}

void Radio::handle_analyse(Bank &b) {
  if (!_an || std::fabs(b.centre_hz + b.shift_hz - _an_hz) > 1e3 || b.fs != kFs) return;  // still the step before
  auto &st = _an_step;
  const bool cut = b.seq != _an_seq + 1;
  const int64_t gap = static_cast<int64_t>(b.seq) - static_cast<int64_t>(_an_seq) - 1;
  _an_seq = b.seq;
  if (_an_t1.time_since_epoch().count() == 0) _an_t1 = std::chrono::steady_clock::now();
  if (_an_settle > 0) {
    _an_settle--;
    return;
  }
  // a few banks lost (USB): carry on over the gap; more than that and this step starts again from here
  const bool bridge = cut && gap > 0 && gap <= 8 && !st.a.empty();
  if (!st.a.empty() && cut && !bridge) st.a.clear(), st.b.clear(), _an_again++;
  const size_t ja = st.a.size(), jb = st.b.size();
  if (st.a.empty()) {
    st.a.reserve(arx::Analyser::kCapture);
    st.b.reserve(arx::Analyser::kCaptureB);
    st.centre_hz = b.centre_hz;
  }
  const size_t ns = b.data.size() / 8;
  const uint8_t *p = b.data.data();
  int clipped = 0;
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    const int ai = wsdr::la_i(w), aq = wsdr::la_q(w);
    clipped += std::abs(ai) >= 2040 || std::abs(aq) >= 2040;
    if (st.a.size() < arx::Analyser::kCapture) st.a.emplace_back(static_cast<int16_t>(ai), static_cast<int16_t>(aq));
    if (st.b.size() < arx::Analyser::kCaptureB)
      st.b.emplace_back(static_cast<int16_t>(static_cast<int64_t>(w << 28) >> 52), static_cast<int16_t>(static_cast<int64_t>(w << 16) >> 52));
  }
  if (bridge) arx::Analyser::join(st.a, ja), arx::Analyser::join(st.b, jb);
  if (clipped > static_cast<int>(ns / 100)) {  // more than the adapter can take: this step at a lower gain
    if (st.gain_db > 1) {
      st.gain_db = std::max(0.0, st.gain_db - 10);
      wsdr::RxSettings s = _rx->settings();
      s.gain_db = st.gain_db;
      _rx->set(s);
      st.a.clear(), st.b.clear();
      _an_settle = kSettleBanks;
      return;
    }
    st.overload = true;
  }
  if (st.a.size() < arx::Analyser::kCapture) return;
  const auto now = std::chrono::steady_clock::now();
  using msd = std::chrono::duration<double, std::milli>;
  KP_LOGD("analyser: %.0f MHz, tuned in %.0f ms, heard in %.0f ms (started again %d), gain %.0f dB", st.centre_hz / 1e6, msd(_an_t1 - _an_t0).count(), msd(now - _an_t1).count(), _an_again, st.gain_db);
  arx::Analyser::Step done = std::move(st);
  st = {};
  analyse_tune();  // the chip moves on while this step is worked out
  _an->add(done);
  done.a.clear(), done.b.clear();
  st.a.swap(done.a), st.b.swap(done.b);  // the buffers, for the next step
}

Radio::Spectrum Radio::spectrum() {
  std::lock_guard<std::mutex> l(_lm);
  return _spectrum;
}

double Radio::gain_db() {
  std::lock_guard<std::mutex> l(_m);
  return _gain_db;
}

// Debug recording: the watched IQ as int16 (LA value << 4, as wsdr_probe writes .cs16), whole banks.
void Radio::record_bank(const Bank &b) {
  if (!_rec) {
    double secs;
    std::string prefix;
    {
      std::lock_guard<std::mutex> l(_m);
      secs = _rec_req_s;
      prefix = _rec_req_prefix;
      _rec_req_s = 0;
    }
    if (secs <= 0) return;
    _rec = std::fopen((prefix + ".cs16").c_str(), "wb");
    if (!_rec) {
      KP_LOGE("record: cannot open %s.cs16", prefix.c_str());
      return;
    }
    std::setvbuf(_rec, nullptr, _IOFBF, 1 << 20);
    _rec_b = std::fopen((prefix + "_b.cs16").c_str(), "wb");
    if (_rec_b) std::setvbuf(_rec_b, nullptr, _IOFBF, 1 << 20);
    _rec_prefix = prefix;
    _rec_left = static_cast<uint64_t>(secs * b.fs);
    _rec_samples = 0;
    _rec_fs = b.fs;
    _rec_centre = b.centre_hz;
    _rec_shift = b.shift_hz;
    KP_LOGI("record: %.1f s at %.0f MS/s -> %s.cs16", secs, b.fs / 1e6, prefix.c_str());
  }
  const size_t ns = std::min<uint64_t>(_iq.size(), _rec_left);
  std::vector<int16_t> buf(2 * ns);
  for (size_t i = 0; i < ns; i++) {
    buf[2 * i] = static_cast<int16_t>(static_cast<int>(_iq[i].real()) * 16);
    buf[2 * i + 1] = static_cast<int16_t>(static_cast<int>(_iq[i].imag()) * 16);
  }
  std::fwrite(buf.data(), 4, ns, _rec);
  if (_rec_b && _iqb.size() >= ns) {
    for (size_t i = 0; i < ns; i++) {
      buf[2 * i] = static_cast<int16_t>(static_cast<int>(_iqb[i].real()) * 16);
      buf[2 * i + 1] = static_cast<int16_t>(static_cast<int>(_iqb[i].imag()) * 16);
    }
    std::fwrite(buf.data(), 4, ns, _rec_b);
  }
  _rec_left -= ns;
  _rec_samples += ns;
  if (_rec_left == 0) {
    std::fclose(_rec);
    _rec = nullptr;
    if (_rec_b) std::fclose(_rec_b), _rec_b = nullptr;
    if (FILE *j = std::fopen((_rec_prefix + ".json").c_str(), "w")) {
      std::fprintf(j, "{\"format\":\"cs16\",\"sample_rate\":%.0f,\"centre_hz\":%.0f,\"shift_hz\":%.0f,\"samples\":%llu,"
                   "\"source\":\"kepyur watch\",\"path_b\":\"%s_b.cs16\"}\n", _rec_fs, _rec_centre, _rec_shift, (unsigned long long)_rec_samples,
                   _rec_prefix.substr(_rec_prefix.find_last_of("/\\") + 1).c_str());
      std::fclose(j);
    }
    KP_LOGI("record: done, %llu samples -> %s.cs16", (unsigned long long)_rec_samples, _rec_prefix.c_str());
  }
}

void Radio::decode_loop() {
  boost_thread("decode");
  set_thread_tag(_tag.c_str());  // the decoder's own threads (decode 2, pictures) carry it
  arx::perf::name_thread(_tag + " decode");
  std::shared_ptr<FrontEnd> cur;
  std::shared_ptr<arx::FpvdEngine> fd;  // one or the other
  double busy = 0;
  int64_t t0 = now_ms();
  while (!_stop) {
    DBlock blk;
    {
      std::unique_lock<std::mutex> l(_dqm);
      _dqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_dq.empty() || _stop; });
      if (_dq.empty()) continue;
      blk = std::move(_dq.front());
      _dq.pop_front();
    }
    lowlat_thread();
    const auto ta = std::chrono::steady_clock::now();
    if (blk.fe != cur || blk.fd != fd) {
      cur = blk.fe, fd = blk.fd;
      _frames_at_last = 0;
      _fps_t0_ms = now_ms();
    }
    // whole pictures built on a thread of their own: low latency, and two-core decoding (a third core for them)
    const bool async = _lowlat.load(std::memory_order_relaxed) || kp::two_core_decode_on();
    const bool statics = _static.load(std::memory_order_relaxed) && _statics;
    _dec_t = blk.t_s;
    if (fd) {
      flush_denormals();
      fd->set_async(async);
      if (statics) blk.d = arx::FpvdEngine::samples(*blk.fb);  // (the static is drawn from them below)
      fd->decode(std::move(blk.fb));
    } else {
      cur->set_async_frames(async);
      if (blk.gap) cur->gap(blk.lost);
      cur->decode(blk.d.data(), blk.d.size(), blk.bad.size() == blk.d.size() ? blk.bad.data() : nullptr);
    }
    // For the audio report only: age from USB bank arrival to the end of video decode. An atomic store costs the
    // video path almost nothing and gives the A/V-offset estimate a same-clock video number to compare against.
    {
      const double now_s = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
      _video_decode_age_ms.store(static_cast<float>((now_s - blk.t_s) * 1000.0), std::memory_order_relaxed);
    }
    const auto stats = [&] { return fd ? fpvd_stats(fd->stats()) : cur->stats(); };
    if (statics) {
      const double fs = fd ? fd->fs_demod() : cur->fs_demod();
      _snow.update(stats(), blk.d.size(), fs);
      _snow.feed(blk.d.data(), blk.d.size(), fs, blk.t_s, [this](const Frame &f) { _statics(f, false); },
                 _static_lines.load(std::memory_order_relaxed) ? &_lines : nullptr);
    } else {
      _snow.reset();
    }
    busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - ta).count();
    {
      std::lock_guard<std::mutex> l(_dqm);
      if (_dpool.size() < 256) _dpool.push_back(std::move(blk.d));
    }
    const int64_t t = now_ms();
    if (t - _fps_t0_ms >= 1000) {
      const auto s = stats();
      std::lock_guard<std::mutex> l(_m);
      _vstats = s;
      if (_audio) _audio->set_video_lock(s.lock_recent);  // atomic sidechain hint for the audio post gate
      _fps = static_cast<float>((s.frames - _frames_at_last) * 1000.0 / (t - _fps_t0_ms));
      _frames_at_last = s.frames;
      _fps_t0_ms = t;
    }
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      _dload = busy / ((t - t0) / 1000.0);
      busy = 0;
      t0 = t;
    }
  }
}

void Radio::handle_scan(Bank &b) {
  if (_step >= _plan.size()) return;
  const double req = _plan[_step];
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != kFs) return;
  if (_settle < 0) {
    _settle = kSettleBanks;
    _cap.clear();
    _cap_need = static_cast<size_t>(kPsdSpan * kFs);  // first just enough for the spectrum
    _humps.clear();
  }
  if (_settle > 0) {
    _settle--;
    _cap_last_seq = b.seq;
    return;
  }
  if (!_cap.empty() && b.seq != _cap_last_seq + 1) _cap.clear();  // a gap: start the capture over
  _cap_last_seq = b.seq;
  _cap_centre = b.centre_hz;
  const size_t ns = b.data.size() / 8;
  const uint8_t *p = b.data.data();
  for (size_t i = 0; i < ns && _cap.size() < _cap_need; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    _cap.emplace_back(static_cast<int16_t>(wsdr::la_i(w)), static_cast<int16_t>(wsdr::la_q(w)));
  }
  if (_cap.size() < _cap_need) return;
  if (_cap_need < static_cast<size_t>(kCapture * kFs)) {
    // spectrum first: a step with no candidate is done now; otherwise keep capturing for the sync check
    std::vector<cf> x(_cap.size());
    for (size_t i = 0; i < _cap.size(); i++) x[i] = cf(_cap[i].real(), _cap[i].imag());
    Psd psd(1024);
    psd.add(x.data(), x.size());
    _humps = find_humps(psd.db(), kFs, kEdge);
    if (!_humps.empty()) {
      _cap_need = static_cast<size_t>(kCapture * kFs);
      return;
    }
  }
  scan_step_done();
}

void Radio::scan_step_done() {
  const double centre = _cap_centre;  // the samples are centred on the hardware centre, not the request
  // start the next retune now; the chip settles while this step is analysed
  _step++;
  if (_step < _plan.size()) {
    tune(_plan[_step], 1);
    _settle = -1;
  }
  std::vector<cf> x(_humps.empty() ? 0 : _cap.size());
  for (size_t i = 0; i < x.size(); i++) x[i] = cf(_cap[i].real(), _cap[i].imag());
  const auto humps = _humps;
  std::vector<Pilot> found;
  for (const auto &h : humps) {
    const auto vc = check_video(x.data(), x.size(), kFs, h.offset_hz);
    const double mhz = (centre + h.offset_hz) / 1e6;
    KP_LOGI("scan: %.1f MHz hump %+.2f MHz (%.1f MHz wide, %.1f dB) -> %s %s lock %.2f", centre / 1e6,
            h.offset_hz / 1e6, h.width_hz / 1e6, h.snr_db, vc.video ? "VIDEO" : "no video", vc.std_name, vc.lock);
    if (!vc.video) continue;
    Pilot pl;
    pl.mhz = mhz;
    const auto *ch = nearest_channel(mhz);
    pl.name = ch ? ch->name : "";
    pl.std_name = vc.std_name;
    pl.snr_db = h.snr_db;
    pl.lock = vc.lock;
    pl.seen_ms = now_ms();
    found.push_back(pl);
  }
  bool done = _step >= _plan.size();
  double next_watch = 0;
  {
    std::lock_guard<std::mutex> l(_m);
    for (const auto &f : found) {
      auto it = std::find_if(_pilots.begin(), _pilots.end(), [&](const Pilot &p) { return std::fabs(p.mhz - f.mhz) < 4; });
      if (it == _pilots.end()) _pilots.push_back(f);
      else if (f.snr_db >= it->snr_db - 3) *it = f;  // prefer the newer sighting unless much weaker
      else it->seen_ms = f.seen_ms;
    }
    std::sort(_pilots.begin(), _pilots.end(), [](const Pilot &a, const Pilot &b) { return a.snr_db > b.snr_db; });
    if (done) {
      // after a scan: the pilot watched before, if still there, else the strongest seen in this scan
      const int64_t scan_start = now_ms() - 60000;
      for (const auto &p : _pilots)
        if (_resume_hz > 0 && std::fabs(p.mhz * 1e6 - _resume_hz) < 4e6) next_watch = p.mhz * 1e6;
      if (next_watch == 0)
        for (const auto &p : _pilots)
          if (p.seen_ms >= scan_start) {
            next_watch = p.mhz * 1e6;
            break;
          }
      if (next_watch == 0 && _resume_hz > 0) next_watch = _resume_hz;
      KP_LOGI("scan: done, %zu pilot(s)%s", _pilots.size(), next_watch > 0 ? ", watching" : "");
      if (next_watch > 0) {
        _watch_hz = next_watch;
        _watch_kind = Kind::Analog;  // (the scan finds analog pilots)
        _mode = Mode::Watch;
      } else {
        _mode = Mode::Idle;
      }
      _mode_epoch++;
    }
  }
  _cap.clear();
}

static std::string jstr(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}

std::string Radio::status_json() {
  std::ostringstream o;
  wsdr::RxStatus rs;
  if (_rx) rs = _rx->status();
  std::lock_guard<std::mutex> l(_m);
  static const char *modes[] = {"idle", "scan", "watch", "timing", "analyse"};
  o << "{\"open\":" << (_open ? "true" : "false") << ",\"usb3\":" << (_superspeed ? "true" : "false")
    << ",\"chip\":" << jstr(_chip) << ",\"rx_state\":" << jstr(_reopen_req ? "error" : wsdr::rx_state_name(rs.state))
    << ",\"rx_error\":" << jstr(_reopen_req ? "the receiver went deaf" : rs.error) << ",\"last_fault\":" << jstr(rs.last_fault)
    << ",\"mode\":\"" << modes[static_cast<int>(_mode)] << "\",\"freq_hz\":" << _req_hz
    << ",\"watch_hz\":" << _watch_hz << ",\"fs\":" << rs.fs << ",\"banks\":" << _banks.load() << ",\"bytes\":" << _bytes.load()
    << ",\"dropped\":" << _dropped.load() << ",\"decode_dropped\":" << _ddropped.load()
    << ",\"restarts\":" << rs.restarts << ",\"reprograms\":" << _reprograms.load() << ",\"rx_banks\":" << rs.banks << ",\"unwedged\":" << rs.unwedged << ",\"port_resets\":" << rs.port_resets
    << ",\"mid_drops\":" << rs.mid_drops << ",\"start_drops\":" << rs.start_late_skips
    << ",\"start_retries\":" << rs.start_retries << ",\"gapped\":" << (rs.gapped ? "true" : "false") << ",\"dsp_load\":" << _load << ",\"decode_load\":" << _dload;
  if (_mode == Mode::Scan) o << ",\"scan_step\":" << _step << ",\"scan_steps\":" << _plan.size();
  o << ",\"kind\":\"" << kind_name(_watch_kind) << "\"";
  if (_mode == Mode::Watch && _watch_kind == Kind::Hdz) status_hdz(o);
  else o << ",\"video\":{\"locked\":" << (!_vstats.acquiring && _vstats.lock_recent > 0.5f ? "true" : "false")
    << ",\"lock\":" << _vstats.lock_recent << ",\"std\":" << jstr(_vstats.std_name) << ",\"fps\":" << _fps
    << ",\"acquisitions\":" << _vstats.acquisitions << ",\"losses\":" << _vstats.losses
    << ",\"rephases\":" << _vstats.rephases << ",\"clicks_repaired\":" << _vstats.clicks_repaired
    << ",\"lines_kept\":" << _vstats.lines_kept << ",\"colour\":" << (_vstats.colour ? "true" : "false") << ",\"wide\":" << _vstats.wide << "}";
  {
    const auto &d = _comb_status.s;
    o << ",\"antennas\":{\"combine\":" << (_comb_status.on ? "true" : "false") << ",\"snr_a\":" << d.snr_a_db
      << ",\"snr_b\":" << d.snr_b_db << ",\"snr_c\":" << d.snr_c_db << ",\"b_share\":" << d.b_share
      << ",\"a_fade\":" << d.a_fade << ",\"rescued\":" << d.rescued << ",\"coherence\":" << d.coherence
      << ",\"fused\":" << d.fused << ",\"lag\":" << d.lag << ",\"lag_measured\":" << (d.lag_measured ? "true" : "false") << "}";
  }
  o << ",\"pilots\":[";
  const int64_t t = now_ms();
  for (size_t i = 0; i < _pilots.size(); i++) {
    const auto &p = _pilots[i];
    o << (i ? "," : "") << "{\"mhz\":" << p.mhz << ",\"name\":" << jstr(p.name) << ",\"std\":" << jstr(p.std_name)
      << ",\"snr\":" << p.snr_db << ",\"age_s\":" << (t - p.seen_ms) / 1000 << "}";
  }
  o << "],\"audio\":" << audio_status_json() << "}";
  return o.str();
}

}  // namespace kp
