#include "audio_demod.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace arx::audio {
namespace {

using cf = std::complex<float>;
using cd = std::complex<double>;

constexpr double kPi = 3.14159265358979323846;
constexpr double kFs0 = AudioDemod::kInputRate;   // 20 MS/s
constexpr double kFsA = 2000000.0;                // after the first complex band-pass decimation (/10)
constexpr double kFs1 = 400000.0;                 // FM discriminator rate, after the second complex decimation (/5)
constexpr double kFs2 = 80000.0;                  // after real audio decimation (/5)
constexpr double kFsUp = kFs2 * 3.0;              // 240 kS/s, interpolation rate of the 3/5 resampler
constexpr int kDA = 10;
constexpr int kDB = 5;
constexpr int kDC = 5;
constexpr int kUp = 3;
constexpr int kDown = 5;
constexpr size_t kMaxProcess = 8192;

double bessel_i0(double x) {
  // Modified Bessel function I0, series form. x is only the Kaiser beta (about 8.6), so this converges in a few dozen
  // terms and the whole filter design runs once per demodulator.
  const double x2 = x * x * 0.25;
  double term = 1.0, sum = 1.0;
  for (int k = 1; k < 80; k++) {
    term *= x2 / (static_cast<double>(k) * k);
    sum += term;
    if (term < sum * 1e-16) break;
  }
  return sum;
}

// Symmetric odd-length Kaiser-windowed sinc low-pass with unity DC gain. Taps are ordered h[0] newest ... h[T-1]
// oldest, as applied by the decimators below.
std::vector<float> design_lowpass(size_t taps, double cutoff_hz, double fs_hz, double beta = 8.6) {
  if ((taps & 1u) == 0) throw std::invalid_argument("low-pass tap count must be odd");
  std::vector<float> h(taps);
  const double m = static_cast<double>(taps - 1) * 0.5;
  const double fc = cutoff_hz / fs_hz;
  const double i0b = bessel_i0(beta);
  double sum = 0.0;
  for (size_t i = 0; i < taps; i++) {
    const double x = static_cast<double>(i) - m;
    const double s = x == 0.0 ? 1.0 : std::sin(kPi * 2.0 * fc * x) / (kPi * 2.0 * fc * x);
    const double r = x / m;
    const double arg = beta * std::sqrt(std::max(0.0, 1.0 - r * r));
    const double w = bessel_i0(arg) / i0b;
    h[i] = static_cast<float>(2.0 * fc * s * w);
    sum += h[i];
  }
  for (float &v : h) v = static_cast<float>(v / sum);
  return h;
}

// Complex low-pass then keep one of every factor samples. Symmetric taps halve the multiplies. Processing is
// sample-by-sample on a ring history, so the same state continues exactly across arbitrary block sizes.
class ComplexDecimator {
 public:
  void init(int factor, std::vector<float> h) {
    _factor = factor;
    _h = std::move(h);
    _taps = _h.size();
    _hist.assign(_taps, cf(0, 0));
    reset();
  }
  void reset() {
    std::fill(_hist.begin(), _hist.end(), cf(0, 0));
    _write = 0;
    _phase = 0;
  }
  void process(const cf *in, size_t n, std::vector<cf> &out) {
    if (_taps == 0 || (n == 0)) return;
    const size_t half = _taps / 2;
    for (size_t i = 0; i < n; i++) {
      _hist[_write] = in[i];
      if (++_write == _taps) _write = 0;
      if (++_phase != _factor) continue;
      _phase = 0;
      // _write is the oldest sample in the ring; _write-1 is the newest. The newest+oldest, next-newest+
      // next-oldest ... pairs share one symmetric coefficient.
      size_t a = _write;
      size_t b = _write == 0 ? _taps - 1 : _write - 1;
      size_t c = _write + half;
      if (c >= _taps) c -= _taps;
      float sr = _h[half] * _hist[c].real();
      float si = _h[half] * _hist[c].imag();
      for (size_t k = 0; k < half; k++) {
        const float hk = _h[k];
        sr += hk * (_hist[a].real() + _hist[b].real());
        si += hk * (_hist[a].imag() + _hist[b].imag());
        if (++a == _taps) a = 0;
        if (b == 0) b = _taps - 1;
        else --b;
      }
      out.emplace_back(sr, si);
    }
  }

 private:
  int _factor = 1;
  size_t _taps = 0;
  std::vector<float> _h;
  std::vector<cf> _hist;
  size_t _write = 0;
  int _phase = 0;
};

class RealDecimator {
 public:
  void init(int factor, std::vector<float> h) {
    _factor = factor;
    _h = std::move(h);
    _taps = _h.size();
    _hist.assign(_taps, 0.f);
    reset();
  }
  void reset() {
    std::fill(_hist.begin(), _hist.end(), 0.f);
    _write = 0;
    _phase = 0;
  }
  void process(const float *in, size_t n, std::vector<float> &out) {
    if (_taps == 0 || (n == 0)) return;
    const size_t half = _taps / 2;
    for (size_t i = 0; i < n; i++) {
      _hist[_write] = in[i];
      if (++_write == _taps) _write = 0;
      if (++_phase != _factor) continue;
      _phase = 0;
      size_t a = _write;
      size_t b = _write == 0 ? _taps - 1 : _write - 1;
      size_t c = _write + half;
      if (c >= _taps) c -= _taps;
      float s = _h[half] * _hist[c];
      for (size_t k = 0; k < half; k++) {
        s += _h[k] * (_hist[a] + _hist[b]);
        if (++a == _taps) a = 0;
        if (b == 0) b = _taps - 1;
        else --b;
      }
      out.push_back(s);
    }
  }

 private:
  int _factor = 1;
  size_t _taps = 0;
  std::vector<float> _h;
  std::vector<float> _hist;
  size_t _write = 0;
  int _phase = 0;
};

// Rational resampler, exactly the zero-stuffed FIR followed by taking every down-th sample:
//   y[m] = sum_q h[m*down - q*up] * x[q]
// h is scaled by up (DC gain 1 at the interpolation rate) so DC passes at unity. Coefficients are short enough
// (321 at 240 kS/s) that direct evaluation is only a few million operations a second at the final 48 kHz rate.
class RationalResampler {
 public:
  void init(int up, int down, size_t in_rate, std::vector<float> h) {
    _up = up;
    _down = down;
    _in_rate = in_rate;
    _h = std::move(h);
    _taps = _h.size();
    size_t cap = 16;
    while (cap < (_taps + static_cast<size_t>(_up) - 1) / static_cast<size_t>(_up) + 4) cap <<= 1;
    _hist.assign(cap, 0.f);
    _mask = cap - 1;
    reset();
  }
  void reset() {
    std::fill(_hist.begin(), _hist.end(), 0.f);
    _n_in = 0;
    _t = 0;
  }
  void process(const float *in, size_t n, std::vector<float> &out) {
    for (size_t i = 0; i < n; i++) _hist[(_n_in++) & _mask] = in[i];
    for (;;) {
      const uint64_t t = _t;
      const uint64_t qmax = t / static_cast<uint64_t>(_up);
      if (qmax >= _n_in) break;  // the newest sample this output needs has not been fed yet
      uint64_t qmin = 0;
      if (t >= static_cast<uint64_t>(_taps - 1)) {
        const uint64_t span = t - static_cast<uint64_t>(_taps - 1);
        qmin = (span + static_cast<uint64_t>(_up) - 1) / static_cast<uint64_t>(_up);
      }
      float sum = 0.f;
      for (uint64_t q = qmin; q <= qmax; q++) {
        sum += _h[static_cast<size_t>(t - q * static_cast<uint64_t>(_up))] * _hist[q & _mask];
      }
      out.push_back(sum);
      _t += static_cast<uint64_t>(_down);
    }
  }

 private:
  int _up = 1, _down = 1;
  size_t _in_rate = 0;
  size_t _taps = 0, _mask = 0;
  std::vector<float> _h;
  std::vector<float> _hist;
  uint64_t _n_in = 0, _t = 0;
};

}  // namespace

struct AudioDemod::Impl {
  double carrier_hz = 6500000.0;
  double deviation_hz = kDefaultDeviationHz;
  double group_delay_s = 0.0;

  ComplexDecimator da;    // 20 MS/s -> 2 MS/s, wide first band-pass
  ComplexDecimator db;    // 2 MS/s -> 400 kS/s, channel filter that rejects the other 6.0/6.5 MHz carrier
  RealDecimator dc;       // 400 kS/s -> 80 kS/s audio after FM discrimination
  RationalResampler rr;

  cd nco{1.0, 0.0}, nco_step{1.0, 0.0};
  unsigned nco_count = 0;
  cf prev{0.f, 0.f};
  bool have_prev = false;
  double dc_x1 = 0.0, dc_y1 = 0.0, dc_a = 0.0;
  double env_sq = 0.0;  // smoothed energy after the subcarrier band-pass (squelch)
  bool have_level = false;
  double gate = 0.0;    // 0 = no subcarrier, 1 = open; ramped to avoid clicks

  std::vector<cf> mixed;   // 8192 complex samples at 20 MS/s
  std::vector<cf> za;      // 2 MS/s complex, after the first decimation
  std::vector<cf> z;       // 400 kS/s complex, after the channel filter
  std::vector<float> freq; // 400 kS/s normalized FM audio
  std::vector<float> a80;  // 80 kS/s, before the rational resampler

  Impl(double carrier, double deviation) : carrier_hz(carrier), deviation_hz(deviation) {
    if (!(deviation > 0.0)) throw std::invalid_argument("audio: deviation must be positive");
    // Two-stage complex channel filter: 20 MS/s -> 2 MS/s -> 400 kS/s. The first stage only has to protect the final
    // 150 kHz passband from wide aliases; the second is the steep 150 kHz / 450 kHz channel filter that also rejects
    // the other (6.0 or 6.5 MHz) audio subcarrier 500 kHz away. The discriminator then works at 400 kS/s (Nyquist
    // 200 kHz, well above a +-65 kHz FM sound subcarrier). This is about half the CPU of one 321-tap 20 MS/s filter.
    const auto ha = design_lowpass(51, 760000.0, kFs0, 8.6);    // pass 0..150 kHz, stop >=1.85 MHz: -84 dB
    const auto hb = design_lowpass(41, 280000.0, kFsA, 8.6);    // pass 0..150 kHz, stop >=450 kHz: -87 dB
    const auto hc = design_lowpass(61, 40000.0, kFs1, 8.6);     // pass 0..20 kHz, stop >=60 kHz: -86 dB
    auto hd = design_lowpass(321, 21500.0, kFsUp, 8.6);         // 80 -> 48 kS/s; pass 0..20 kHz, stop >=24 kHz
    for (float &v : hd) v *= static_cast<float>(kUp);          // interpolation filter gain: sum = up
    const size_t td = hd.size();
    da.init(kDA, ha);
    db.init(kDB, hb);
    dc.init(kDC, hc);
    rr.init(kUp, kDown, static_cast<size_t>(kFs2), std::move(hd));
    mixed.resize(kMaxProcess);
    za.reserve(kMaxProcess / kDA + 8);
    z.reserve(kMaxProcess / (kDA * kDB) + 8);
    freq.reserve(kMaxProcess / (kDA * kDB) + 8);
    a80.reserve(kMaxProcess / (kDA * kDB * kDC) + 8);
    dc_a = std::exp(-2.0 * kPi * 30.0 / kFs1);  // ~30 Hz high-pass after the discriminator
    group_delay_s = (static_cast<double>(ha.size() - 1) * 0.5) / kFs0
                    + (static_cast<double>(hb.size() - 1) * 0.5) / kFsA
                    + 0.5 / kFs1
                    + (static_cast<double>(hc.size() - 1) * 0.5) / kFs1
                    + (static_cast<double>(td - 1) * 0.5) / kFsUp;
    set_carrier(carrier);
  }

  void reset() {
    da.reset();
    db.reset();
    dc.reset();
    rr.reset();
    nco = cd(1.0, 0.0);
    nco_count = 0;
    prev = cf(0.f, 0.f);
    have_prev = false;
    dc_x1 = dc_y1 = 0.0;
    env_sq = 0.0;
    have_level = false;
    gate = 0.0;
  }

  void set_carrier(double hz) {
    carrier_hz = hz;
    const double w = -2.0 * kPi * hz / kFs0;
    nco_step = cd(std::cos(w), std::sin(w));
    reset();
  }

  void process(const float *input, size_t n, std::vector<float> &out) {
    out.clear();
    if (n > out.capacity()) out.reserve(n / 416 + 32);  // 20 MS/s -> 48 kS/s, plus filter tail
    while (n > 0) {
      const size_t m = std::min(n, kMaxProcess);
      const float *xs = input;
      for (size_t i = 0; i < m; i++) {
        const double xr = xs[i] * nco.real();
        const double xi = xs[i] * nco.imag();
        mixed[i] = cf(static_cast<float>(xr), static_cast<float>(xi));
        nco *= nco_step;
      }
      nco_count += static_cast<unsigned>(m);
      if (nco_count >= 4096) {
        nco /= std::abs(nco);
        nco_count = 0;
      }

      za.clear();
      da.process(mixed.data(), m, za);
      z.clear();
      db.process(za.data(), za.size(), z);

      freq.clear();
      const double k = kFs1 / (2.0 * kPi) / deviation_hz;  // radians/sample -> normalized audio
      // Squelch: an FM discriminator turns a near-zero filtered carrier (wrong subcarrier, no VTX) into loud
      // random phase noise. Track the post-band-pass envelope with ~5 ms smoothing and gate the recovered audio
      // instead of passing that noise. The threshold is tiny (0.0002 MHz of subcarrier envelope) so every real
      // subcarrier passes; only numerical/out-of-band residue gets muted. Gate ramps over ~1 ms to avoid clicks.
      constexpr double kGateEnv = 0.0002;
      const double env_alpha = 1.0 - std::exp(-1.0 / (0.005 * kFs1));
      const double gate_step = 1.0 - std::exp(-1.0 / (0.001 * kFs1));
      for (const cf &v : z) {
        const double vr = v.real(), vi = v.imag();
        const double e2 = vr * vr + vi * vi;
        if (!have_level) {
          env_sq = e2;
          have_level = true;
        } else {
          env_sq += (e2 - env_sq) * env_alpha;
        }
        gate += ((env_sq > kGateEnv * kGateEnv ? 1.0 : 0.0) - gate) * gate_step;
        if (!have_prev) {
          prev = v;
          have_prev = true;
          continue;
        }
        const double re = vr * prev.real() + vi * prev.imag();
        const double im = vi * prev.real() - vr * prev.imag();
        const double x = std::atan2(im, re) * k;
        const double y = x - dc_x1 + dc_a * dc_y1;
        dc_x1 = x;
        dc_y1 = y;
        freq.push_back(static_cast<float>(y * gate));
        prev = v;
      }

      a80.clear();
      dc.process(freq.data(), freq.size(), a80);
      rr.process(a80.data(), a80.size(), out);

      input += m;
      n -= m;
    }
  }
};

AudioDemod::AudioDemod(double carrier_hz, double deviation_hz) : _impl(std::make_unique<Impl>(carrier_hz, deviation_hz)) {}
AudioDemod::~AudioDemod() = default;

void AudioDemod::reset() { _impl->reset(); }
void AudioDemod::set_carrier(double hz) { _impl->set_carrier(hz); }
double AudioDemod::carrier_hz() const { return _impl->carrier_hz; }
float AudioDemod::carrier_gate() const { return static_cast<float>(_impl->gate); }
double AudioDemod::group_delay_s() const { return _impl->group_delay_s; }

size_t AudioDemod::warmup_frames() const {
  return static_cast<size_t>(std::ceil(group_delay_s() * AudioDemod::kOutputRate * 2.0 + 0.005 * AudioDemod::kOutputRate)) + 1;
}

void AudioDemod::process(const float *input, size_t n, std::vector<float> &out) { _impl->process(input, n, out); }

}  // namespace arx::audio
