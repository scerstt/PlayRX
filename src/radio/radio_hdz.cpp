// Play League: the HDZero half of the radio. Its watch runs upstream kepyur's HDZero decoder (third_party/kepyur
// native/dsp/hdz, from kepyur-hd; GPL-2.0) the way upstream's radio does (native/radio/watch_hdz.cpp), on fewer
// threads: the DSP thread unpacks a bank, follows the signal level with the gain and resamples it (40 -> 27 MS/s,
// the carrier to 0 Hz); the front-end thread finds the symbols (sync, FFT); the equalizer thread equalizes them,
// reads the data link and decodes each whole frame (block decode + colour, ~1.5 ms) to the FrameSink.
// One antenna (path A) for now.
#include "radio.h"
#include "perf.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sstream>

#include "blocks.h"
#include "log.h"
#include "receiver.h"
#include "stream88xx.h"
#include "tables.h"

#include <sys/resource.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace kp {

namespace {
constexpr int kAvgCycles = 8;        // scattered-pilot cycles the front end's channel estimate averages
constexpr int kGainBanks = 488;      // the gain controller's stretch: 100 ms at 40 MS/s
constexpr double kGainStart = 12;    // dB a watch starts at (upstream)
constexpr double kTarget = 150, kLow = 85, kHigh = 260;  // rms of the samples, 12-bit ADC units (upstream rules.h)
constexpr double kUp = 6, kDown = 18;                    // dB per change at most
constexpr int64_t kHdzHuntMs = 2000;  // no frame this long: try the other band (Radio::_hnarrow)

void boost(const char *what) {
#ifdef __APPLE__
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  (void)what;
#else
  const int rc = setpriority(PRIO_PROCESS, static_cast<int>(gettid()), -10);
  KP_LOGI("radio: %s thread nice -10: %s", what, rc == 0 ? "ok" : "refused");
#endif
}

// One bank of LA words -> int16 I, Q as wsdr_probe writes .cs16 (the LA value x 16): what the decoder was checked on.
void unpack16(const std::vector<uint8_t> &data, std::vector<int16_t> &out) {
  const size_t ns = data.size() / 8;
  out.resize(2 * ns);
  const uint8_t *p = data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    out[2 * i] = static_cast<int16_t>(wsdr::la_i(w) * 16);
    out[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w) * 16);
  }
}
}  // namespace

void Radio::start_hdz() {
  if (_hdz_started) return;
  _hdz_started = true;
  _hquit = false;
  _hfront = std::thread([this] { hdz_frontend_loop(); });
  _heqz = std::thread([this] { hdz_equalize_loop(); });
  KP_LOGI("radio: HDZero threads started");
}

void Radio::stop_hdz() {
  if (!_hdz_started) return;
  _hquit = true;
  _hfqcv.notify_all();
  _heqcv.notify_all();
  if (_hfront.joinable()) _hfront.join();
  if (_heqz.joinable()) _heqz.join();
  _hdz_started = false;
  {
    std::lock_guard<std::mutex> l(_hfqm);
    _hfq.clear();
  }
  {
    std::lock_guard<std::mutex> l(_heqm);
    _heq.clear();
  }
  _hrs.reset();
}

void Radio::reset_hdz() {
  _hrs.reset();
  {
    std::lock_guard<std::mutex> l(_hfqm);
    for (auto &f : _hfq)
      if (_hfpool.size() < 2 * kHdzFeQueue) _hfpool.push_back(std::move(f.y));
    _hfq.clear();
  }
  {
    std::lock_guard<std::mutex> l(_heqm);
    for (auto &e : _heq)
      if (_hepool.size() < kHdzEqQueue) _hepool.push_back(std::move(e.syms));
    _heq.clear();
  }
  std::lock_guard<std::mutex> l(_m);
  _hstat = {};
  _hfps = 0;
  _hosd = {};
}

void Radio::begin_watch_hdz() {
  start_hdz();
  _hwatch++;
  _hg_pow = 0;
  _hg_banks = 0;
  _hg_skip = false;
  _hgain_max = _rx ? _rx->caps().gain_max : 45;
  if (_hgain_max <= 0) _hgain_max = 45;
  std::lock_guard<std::mutex> l(_m);
  _hgain_ref = _gain_db >= 0 ? _gain_db : 30;  // the gate's scale (AGC: as the default 30 dB)
  _hgain = std::min(kGainStart, _hgain_max);
  _hgain_status = _hgain;
  _hlast_frame_ms = -1;
  _hhunt_ms = now_ms();
  _hlevel_rms = 0;
  _lv_comp_db = _lv_comp_next = static_cast<float>(_hgain_ref - _hgain);
  _lv_comp_delay = 0;
}

// Every 100 ms of samples: the level, and the gain moved towards the clean range when it is outside it.
void Radio::hdz_gain(const Bank &b) {
  (void)b;
  for (size_t i = 0; i + 1 < _hiq.size(); i += 32) {  // every 16th sample
    const double a = _hiq[i] / 16.0, q = _hiq[i + 1] / 16.0;
    _hg_pow += a * a + q * q;
  }
  if (++_hg_banks < kGainBanks) return;
  const double n = static_cast<double>(kGainBanks) * (_hiq.size() / 32);
  const double rms = std::sqrt(_hg_pow / std::max(n, 1.0));
  _hg_pow = 0;
  _hg_banks = 0;
  {
    std::lock_guard<std::mutex> l(_m);
    _hlevel_rms = rms;
  }
  if (_hg_skip) {  // this stretch holds samples of both gains
    _hg_skip = false;
    return;
  }
  if (rms >= kLow && rms <= kHigh) return;
  const double want = 20 * std::log10(kTarget / std::max(rms, 1e-3));
  const double g = std::clamp(_hgain + std::round(std::clamp(want, -kDown, kUp)), 0.0, _hgain_max);
  if (g == _hgain) return;
  KP_LOGD("hdzero gain: level %.0f, %.0f -> %.0f dB", rms, _hgain, g);
  _hgain = g;
  _hg_skip = true;
  _lv_comp_next = static_cast<float>(_hgain_ref - g);
  _lv_comp_delay = 8;  // the stream applies it ~6 banks on
  wsdr::RxSettings s = _rx->settings();
  s.agc = false;
  s.gain_db = g;  // the gain alone: the running stream follows it (wifi-sdr-0003 live gain), no restart
  _rx->set(s);
  std::lock_guard<std::mutex> l(_m);
  _hgain_status = g;
}

void Radio::handle_watch_hdz(Bank &b) {
  double req;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
  }
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != 40e6) return;  // from before the retune
  {  // the band: normal (720p60, 540p90) or narrow (540p60), by trying; narrow frames: the carrier off centre
    const int64_t now = now_ms();
    bool framing, off;
    {
      std::lock_guard<std::mutex> l(_m);
      framing = _hlast_frame_ms >= 0 && now - _hlast_frame_ms < 1000;
      off = _hnarrow_tune;
    }
    if (framing) _hhunt_ms = now;
    bool retune = false;
    if (!framing && now - _hhunt_ms > kHdzHuntMs) {
      _hnarrow = !_hnarrow, _hhunt_ms = now, _hrs.reset();
      KP_LOGD("radio: HDZero, no picture: trying the %s band", _hnarrow ? "narrow (540p60)" : "normal");
      if (!_hnarrow && off) retune = true, off = false;  // back to the middle for the normal band
    } else if (framing && _hnarrow && !off && std::fabs(b.shift_hz) < 7.7e6) {
      retune = true, off = true;
      KP_LOGI("radio: HDZero narrow band (540p60): moving the carrier off the adapter's centre");
    }
    if (retune) {
      {
        std::lock_guard<std::mutex> l(_m);
        _hnarrow_tune = off;
      }
      tune(req, 1, true, true);
      return;
    }
  }
  if (!_hrs || b.shift_hz != _hrs_shift) {
    // the carrier sits at shift_hz (requested - hardware centre) in the samples
    _hrs = std::make_unique<hdz::Resampler>(b.shift_hz, _hnarrow);
    _hrs_shift = b.shift_hz;
    _hwatch++;
    KP_LOGI("radio: HDZero%s, carrier at %+.3f MHz of the centre %.1f MHz", _hnarrow ? " narrow" : "", b.shift_hz / 1e6, b.centre_hz / 1e6);
  } else if (b.gen != _fe_gen) {
    std::string why;
    if (_rx) why = _rx->status().last_fault;
    KP_LOGW("radio: stream restarted (gen %u, %s), HDZero front end keeps going", b.gen, why.c_str());
  }
  _fe_gen = b.gen;
  unpack16(b.data, _hiq);
  unpack(b, _iq);                   // the spectrum (measure) and a recording
  unpack_b(b, _iqb);                // both paths, for a recording
  measure(b);
  record_bank(b);
  hdz_gain(b);
  std::vector<std::complex<float>> y;
  {
    std::lock_guard<std::mutex> l(_hfqm);
    if (!_hfpool.empty()) {
      y = std::move(_hfpool.back());
      _hfpool.pop_back();
    }
  }
  const size_t pairs = _hiq.size() / 2;
  y.resize(pairs * hdz::Resampler::UP / hdz::Resampler::DOWN + 2);
  y.resize(_hrs->process(_hiq.data(), pairs, y.data()));
  {
    std::lock_guard<std::mutex> l(_hfqm);
    if (_hfq.size() >= kHdzFeQueue) {  // the front end is behind: drop the oldest block (it re-locks), never wait
      if (_hfpool.size() < 2 * kHdzFeQueue) _hfpool.push_back(std::move(_hfq.front().y));
      _hfq.pop_front();
      _hfdropped++;
    }
    _hfq.push_back(HBlock{std::move(y), _hwatch, _hrs->narrow(), _hrs_shift, b.t_s});
  }
  _hfqcv.notify_one();
}

void Radio::hdz_frontend_loop() {
  boost("hdz front end");
  arx::perf::name_thread(_tag + " hdz front end");
  std::shared_ptr<hdz::FrontEnd> fe;  // shared with the batches the equalizer thread still holds
  uint64_t watch = 0;
  double busy = 0;
  int64_t t0 = now_ms();
  while (!_hquit && !_stop) {
    HBlock blk;
    bool have = false;
    {
      std::unique_lock<std::mutex> l(_hfqm);
      _hfqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_hfq.empty() || _hquit || _stop; });
      if (!_hfq.empty()) {
        blk = std::move(_hfq.front());
        _hfq.pop_front();
        have = true;
      }
    }
    if (!have && fe) {  // 200 ms without samples: not watching HDZero now (or the stream stalled)
      fe.reset();
      std::lock_guard<std::mutex> l(_m);
      _hstat = {};
    }
    if (have) {
      const auto ta = std::chrono::steady_clock::now();
      if (!fe || blk.watch != watch) {
        fe = std::make_shared<hdz::FrontEnd>(blk.shift, kAvgCycles, 1, blk.narrow);
        watch = blk.watch;
      }
      std::vector<hdz::EqIn> syms;
      {
        std::lock_guard<std::mutex> l(_heqm);
        if (!_hepool.empty()) {
          syms = std::move(_hepool.back());
          _hepool.pop_back();
        }
      }
      syms.clear();
      fe->push_sync(blk.y.data(), blk.y.size(), syms);
      busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - ta).count();
      {
        std::lock_guard<std::mutex> l(_heqm);
        if (syms.empty()) {
          if (_hepool.size() < kHdzEqQueue) _hepool.push_back(std::move(syms));
        } else {
          if (_heq.size() >= kHdzEqQueue) {  // the equalizer is behind: drop the oldest batch, never wait
            _hepool.push_back(std::move(_heq.front().syms));
            _heq.pop_front();
            _hedropped++;
            if (!_heq.empty()) _heq.front().gap = true;
          }
          _heq.push_back(HBatch{fe, std::move(syms), false, blk.t_s});
        }
      }
      _heqcv.notify_one();
      std::lock_guard<std::mutex> l(_hfqm);
      if (_hfpool.size() < 2 * kHdzFeQueue) _hfpool.push_back(std::move(blk.y));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      if (fe) _hstat = fe->status();
      _hfload = busy / ((t - t0) / 1000.0);
      busy = 0;
      t0 = t;
    }
  }
}

void Radio::hdz_equalize_loop() {
  boost("hdz equalize");
  arx::perf::name_thread(_tag + " hdz decode");
  std::vector<uint8_t> rgbx(static_cast<size_t>(hdz::W) * hdz::H * 4);
  std::vector<std::vector<hdz::EqIn>> done;  // batches the equalizer gave back
  uint64_t frames_at = _hframes;
  double busy = 0;
  int64_t t0 = now_ms();
  uint64_t link_packets = 0;
  const void *link_fe = nullptr;
  double t_in = 0;  // when the samples of the batch in hand arrived
  // a frame's picture stream -> pixels -> the FrameSink (on this thread: ~1.5 ms a frame). Low latency: in strips of
  // 10 picture rows (80 lines) as they are equalized, each line at once to the LineSink (as two fields of 360 lines,
  // the way analog's come), the whole frame to the FrameSink with its last strip.
  // The format (60 fps 960 x 720, or 90 fps 720 x 536) is the front end's of the frame in hand; rgbx is sized for the larger.
  const hdz::FrontEnd *fe_now = nullptr;
  const hdz::FrontEnd::FrameFn on_cells = [&](const uint8_t *cells, size_t n, int row0, int row1) {
    const hdz::Format &f = fe_now->format();
    hdz::decode_rows(f, cells, n, rgbx.data(), row0, row1);
    if (_lines && _lowlat.load(std::memory_order_relaxed))
      for (int y = 8 * row0; y < 8 * row1; y++) {
        Line ln{rgbx.data() + static_cast<size_t>(y) * f.w * 4, f.w, y / 2, (y & 1) ? 0 : 1, f.h / 2, nullptr};
        ln.t_s = t_in;
        _lines(ln);
      }
    if (row1 != f.rows) return;
    _hframes++;
    if (_frames) _frames(Frame{rgbx.data(), f.w, f.h, nullptr});
    std::lock_guard<std::mutex> l(_m);
    _hlast_frame_ms = now_ms();
    _hmode = f.fps == 90 ? "540p90" : f.h == 720 ? "720p60" : "540p60";
  };
  while (!_hquit && !_stop) {
    HBatch b;
    {
      std::unique_lock<std::mutex> l(_heqm);
      _heqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_heq.empty() || _hquit || _stop; });
      if (!_heq.empty()) {
        b = std::move(_heq.front());
        _heq.pop_front();
      }
    }
    if (b.fe) {
      const auto ta = std::chrono::steady_clock::now();
      if (b.gap) b.fe->equalize_gap();  // symbols are missing: the frame in progress is dropped
      done.clear();
      b.fe->set_strips(_lowlat.load(std::memory_order_relaxed) ? 10 : 0);
      t_in = b.t_s;
      fe_now = b.fe.get();
      b.fe->equalize(std::move(b.syms), on_cells, done);  // (it keeps the batch a few rounds)
      if (const hdz::Osd &o = b.fe->osd(); o.packets != link_packets || b.fe.get() != link_fe) {
        std::lock_guard<std::mutex> l(_m);
        _hosd = o, link_packets = o.packets, link_fe = b.fe.get();
      }
      busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - ta).count();
      b.fe.reset();
      std::lock_guard<std::mutex> l(_heqm);
      for (auto &v : done)
        if (_hepool.size() < kHdzEqQueue) _hepool.push_back(std::move(v));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      const uint64_t f = _hframes;
      std::lock_guard<std::mutex> l(_m);
      _hfps = static_cast<float>((f - frames_at) * 1000.0 / (t - t0));
      frames_at = f;
      _heload = busy / ((t - t0) / 1000.0);
      busy = 0;
      t0 = t;
    }
  }
}

// The status's watch part while watching HDZero (under _m): the keys the analog watch has, for the UI, and HDZero's own.
void Radio::status_hdz(std::ostream &o) {
  // the front end's lock is its timing alone (it also comes and goes on a transmitter a channel away): locked
  // here means a picture, frames in the last second too
  const bool locked = _hstat.locked && _hfps > 0;
  const int64_t age = _hlast_frame_ms < 0 ? -1 : now_ms() - _hlast_frame_ms;
  o << ",\"video\":{\"locked\":" << (locked ? "true" : "false") << ",\"lock\":" << (locked ? 1 : 0)
    << ",\"std\":\"HDZero" << (locked && *_hmode ? " " : "") << (locked ? _hmode : "") << "\",\"fps\":" << _hfps << ",\"acquisitions\":0,\"losses\":0,\"rephases\":0"
    << ",\"clicks_repaired\":0,\"lines_kept\":0,\"colour\":true,\"hdz\":true"
    << ",\"sync\":" << (_hstat.locked ? "true" : "false") << ",\"carrier_hz\":" << _hstat.carrier_hz
    << ",\"clock_ppm\":" << _hstat.clock_ppm << ",\"evm_db\":" << _hstat.evm_db << ",\"frames\":" << _hstat.frames
    << ",\"dropped\":" << _hstat.dropped << ",\"frame_age_ms\":" << age << "}";
  o << ",\"antennas\":{\"combine\":false,\"snr_a\":0,\"snr_b\":0,\"snr_c\":0,\"b_share\":0,\"a_fade\":0,\"rescued\":0,"
       "\"coherence\":0}";
  o << ",\"hdz\":{\"fe_load\":" << _hfload << ",\"eq_load\":" << _heload << ",\"fe_dropped\":" << _hfdropped.load()
    << ",\"eq_dropped\":" << _hedropped.load() << ",\"gain_db\":" << _hgain_status << ",\"level\":" << _hlevel_rms;
  std::string fc;  // the flight controller's name as the VTX sends it ("BTFL"): bytes off the air
  for (int i = 1; i < 5 && _hosd.have_status; i++)
    if (_hosd.status[i] > 0x20 && _hosd.status[i] < 0x7f) fc += static_cast<char>(_hosd.status[i]);
  o << ",\"link_packets\":" << _hosd.packets << ",\"fc\":\"" << fc << "\",\"vtx_temp\":" << int(_hosd.status[6]) << "}";
}

}  // namespace kp
