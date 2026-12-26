// Two-antenna video (maximal-ratio combining of path A and path B): see combine.h.
#include "combine.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace arx {

namespace {
// Measuring the offset: kSlices stretches of kSlice samples, one from the start of each process() (a bank: 13 ms in
// all at 40 MS/s, 26 ms at 20 MS/s, so every part of the picture gets a say), again every kLagEvery s.
constexpr size_t kSlice = Combiner::kBlock, kSpan = kSlice + 2 * Combiner::kMaxLag;
constexpr int kSlices = 64;
constexpr double kLagEvery = 0.5;
// It counts when the paths are this coherent at the best lag (squared: 0.2 as an amplitude) and no lag kLagApart or
// more away comes within kLagClear of it (a bare carrier correlates the same at every lag, a flat coloured area
// again every subcarrier cycle).
constexpr double kLagMinCoh2 = 0.04, kLagClear = 0.8;
constexpr int kLagApart = 4;
}  // namespace

void Combiner::reset(double fs) {
  Known known[3];  // the array has 3 entries; GCC 11 cannot use std::size(_known) as a local array bound
  std::copy(std::begin(_known), std::end(_known), known);
  const bool fusion = _fusion;
  *this = Combiner{};
  _fusion = fusion;
  std::copy(std::begin(known), std::end(known), _known);
  _fs = fs;
  for (const Known &k : _known)
    if (std::fabs(k.fs - fs) < 1) _lag = k.lag, _lag_measured = true;
}

void Combiner::forget() {
  const double fs = _fs;
  const bool fusion = _fusion;
  *this = Combiner{};
  _fusion = fusion;
  _fs = fs;
}

void Combiner::process(cf *a, const cf *b, size_t n) {
  if (n == 0) return;
  if (_cut) {  // nothing to follow on from: at the start the first sample held, on a running combiner silence
    std::fill(std::begin(_tail_a), std::end(_tail_a), _init ? cf{} : a[0]);
    std::fill(std::begin(_tail_b), std::end(_tail_b), _init ? cf{} : b[0]);
    _cut = false;
  }
  if (_lag_wait > 0) _lag_wait -= static_cast<int64_t>(n);
  else if (n >= kSpan) measure_lag(a, b);
  // the last kMaxLag samples of each path up to the end of this call, as they came in (a is overwritten below)
  cf ta[kMaxLag], tb[kMaxLag];
  for (size_t j = 0; j < static_cast<size_t>(kMaxLag); j++) {
    const size_t back = kMaxLag - j;
    ta[j] = back <= n ? a[n - back] : _tail_a[j + n];
    tb[j] = back <= n ? b[n - back] : _tail_b[j + n];
  }
  if (_lag > 0) {  // B leads: A with B from _lag samples back, the first of those the last call's
    const size_t lag = static_cast<size_t>(_lag), m0 = std::min(n, kBlock), old = std::min(lag, m0);
    cf head[kBlock];
    std::copy(_tail_b + kMaxLag - lag, _tail_b + kMaxLag - lag + old, head);
    std::copy(b, b + (m0 - old), head + old);
    block(a, head, m0);
    for (size_t at = m0; at < n; at += kBlock) block(a + at, b + at - lag, std::min(n - at, kBlock));
  } else {
    if (_lag < 0) {  // A leads: A itself delayed, in place
      const size_t lag = static_cast<size_t>(-_lag), old = std::min(lag, n);
      std::copy_backward(a, a + (n - old), a + n);
      std::copy(_tail_a + kMaxLag - lag, _tail_a + kMaxLag - lag + old, a);
    }
    for (size_t at = 0; at < n; at += kBlock) block(a + at, b + at, std::min(n - at, kBlock));
  }
  std::copy(std::begin(ta), std::end(ta), _tail_a);
  std::copy(std::begin(tb), std::end(tb), _tail_b);
}

// One slice of the measurement: kSpan samples of A against the kSlice in the middle of them of B, each without its
// mean (the adapter's DC line is on both and would correlate at every lag). Where B leads by L it peaks at lag L.
void Combiner::measure_lag(const cf *a, const cf *b) {
  float xr[kSpan], xi[kSpan], yr[kSlice], yi[kSlice];
  cf ma{}, mb{};
  for (size_t i = 0; i < kSpan; i++) ma += a[i];
  for (size_t i = 0; i < kSlice; i++) mb += b[kMaxLag + i];
  ma /= static_cast<float>(kSpan);
  mb /= static_cast<float>(kSlice);
  for (size_t i = 0; i < kSpan; i++) xr[i] = a[i].real() - ma.real(), xi[i] = a[i].imag() - ma.imag();
  float pa = 0, pb = 0;
  for (size_t i = 0; i < kSlice; i++) {
    yr[i] = b[kMaxLag + i].real() - mb.real(), yi[i] = b[kMaxLag + i].imag() - mb.imag();
    pa += xr[kMaxLag + i] * xr[kMaxLag + i] + xi[kMaxLag + i] * xi[kMaxLag + i];
    pb += yr[i] * yr[i] + yi[i] * yi[i];
  }
  float cr[kLags] = {}, ci[kLags] = {};
  for (size_t i = 0; i < kSlice; i++)
    for (int k = 0; k < kLags; k++) {
      cr[k] += xr[i + k] * yr[i] + xi[i + k] * yi[i];
      ci[k] += xi[i + k] * yr[i] - xr[i + k] * yi[i];
    }
  // slices add up as powers: the phase between the antennas turns from one to the next, the lag does not
  for (int k = 0; k < kLags; k++) _q[k] += static_cast<double>(cr[k]) * cr[k] + static_cast<double>(ci[k]) * ci[k];
  _qp += static_cast<double>(pa) * pb;
  if (++_slices < kSlices) return;
  pick_lag();
  std::fill(std::begin(_q), std::end(_q), 0.0);
  _qp = 0;
  _slices = 0;
  _lag_wait = static_cast<int64_t>(kLagEvery * _fs);
}

void Combiner::pick_lag() {
  const int best = static_cast<int>(std::max_element(_q, _q + kLags) - _q);
  if (best == 0 || best == kLags - 1 || _q[best] <= kLagMinCoh2 * _qp) return;
  for (int k = 0; k < kLags; k++)
    if (std::abs(k - best) >= kLagApart && _q[k] > kLagClear * _q[best]) return;
  int lag = best - kMaxLag;
  // an offset between two samples, or echoes that come and go: stay with the one in use unless its neighbour is
  // clearly better (one sample out costs the picture next to nothing, moving back and forth would show)
  if (_lag_measured && std::abs(lag - _lag) == 1 && _q[_lag + kMaxLag] > 0.7 * _q[best]) lag = _lag;
  _lag = lag;
  _lag_measured = true;
  Known *slot = &_known[0];
  for (Known &k : _known)
    if (k.fs <= 0 || std::fabs(k.fs - _fs) < 1) {
      slot = &k;
      break;
    }
  *slot = Known{_fs, lag};
}

void Combiner::block(cf *a, const cf *b, size_t n) {
  if (n == 0) return;
  // DC (the adapter's DC line), smoothed across blocks like the demodulator does
  double ar = 0, ai = 0, br = 0, bi = 0;
  for (size_t i = 0; i < n; i++) {
    ar += a[i].real();
    ai += a[i].imag();
    br += b[i].real();
    bi += b[i].imag();
  }
  const cf ma(static_cast<float>(ar / n), static_cast<float>(ai / n)), mb(static_cast<float>(br / n), static_cast<float>(bi / n));
  if (!_init) _dca = ma, _dcb = mb;
  _dca += (ma - _dca) * 0.3f;
  _dcb += (mb - _dcb) * 0.3f;
  // moments and the cross-correlation
  double m2a = 0, m4a = 0, m2b = 0, m4b = 0, cr = 0, ci = 0;
  for (size_t i = 0; i < n; i++) {
    const float xr = a[i].real() - _dca.real(), xi = a[i].imag() - _dca.imag();
    const float yr = b[i].real() - _dcb.real(), yi = b[i].imag() - _dcb.imag();
    const float pa = xr * xr + xi * xi, pb = yr * yr + yi * yi;
    m2a += pa;
    m4a += static_cast<double>(pa) * pa;
    m2b += pb;
    m4b += static_cast<double>(pb) * pb;
    cr += xr * yr + xi * yi;  // a * conj(b)
    ci += xi * yr - xr * yi;
  }
  m2a /= n, m4a /= n, m2b /= n, m4b /= n, cr /= n, ci /= n;
  const double k = _init ? 0.3 : 1.0;  // ~3 blocks (~150 us at 20 MS/s): far quicker than a fade
  _m2a += (m2a - _m2a) * k;
  _m4a += (m4a - _m4a) * k;
  _m2b += (m2b - _m2b) * k;
  _m4b += (m4b - _m4b) * k;
  _c += (std::complex<double>(cr, ci) - _c) * k;
  // signal and noise of each path (M2M4); noise floored at the 12-bit quantisation and 40 dB SNR
  auto split = [](double m2, double m4, double &s, double &nz) {
    s = std::sqrt(std::max(0.0, 2 * m2 * m2 - m4));
    s = std::min(s, m2);
    nz = std::max({m2 - s, 1e-4 * m2, 0.5});
  };
  double sa, na, sb, nb;
  split(_m2a, _m4a, sa, na);
  split(_m2b, _m4b, sb, nb);
  // the receiver noise hardly changes at a fixed gain, while each block's estimate of it is jumpy when the signal is
  // strong (a small difference of two big numbers): average it over ~5 ms; the signal itself is tracked fast
  const double kn = _init ? 0.01 : 1.0;
  _noise_a += (na - _noise_a) * kn;
  _noise_b += (nb - _noise_b) * kn;
  na = _noise_a;
  nb = _noise_b;
  _init = true;
  const double ca = std::abs(_c);
  const std::complex<double> rot = ca > 0 ? _c / ca : std::complex<double>(1, 0);  // turns B into step with A
  double wa = std::sqrt(sa) / na, wb = std::sqrt(sb) / nb;
  if (wa + wb <= 0) wa = 1, wb = 0;  // nothing on either: A as it is
  const double tot = wa + wb;
  const cf wa_new(static_cast<float>(wa / tot), 0.f);
  const cf wb_new(static_cast<float>(wb / tot * rot.real()), static_cast<float>(wb / tot * rot.imag()));
  // combine, the weights moving linearly from the last block's to this one's
  if (_fusion) _fuse.block(a, b, n, _dca, _dcb, wa_new, wb_new);
  else {
  const cf dwa = (wa_new - _wa) / static_cast<float>(n), dwb = (wb_new - _wb) / static_cast<float>(n);
  cf ua = _wa, ub = _wb;
  for (size_t i = 0; i < n; i++) {
    ua += dwa;
    ub += dwb;
    const cf x = a[i] - _dca, y = b[i] - _dcb;
    a[i] = ua * x + ub * y;
  }
  }
  _wa = wa_new;
  _wb = wb_new;
  // stats
  const double snra = sa / na, snrb = sb / nb, snrc = snra + snrb;
  _sa += snra;
  _sb += snrb;
  _sc += snrc;
  _share += snrc > 0 ? snrb / snrc : 0;
  _coh += std::sqrt(_m2a * _m2b) > 0 ? ca / std::sqrt(_m2a * _m2b) : 0;
  const double thr = std::pow(10.0, kFadeDb / 10);
  if (snra < thr) {
    _fade++;
    if (snrc >= thr) _resc++;
  }
  _nb++;
}

Combiner::Stats Combiner::take_stats() {
  Stats s;
  s.lag = _lag;
  s.lag_measured = _lag_measured;
  if (_fusion) s.fused = _fuse.take_share();
  if (_nb == 0) return s;
  auto db = [](double v) { return static_cast<float>(10 * std::log10(std::max(v, 1e-10))); };
  s.snr_a_db = db(_sa / _nb);
  s.snr_b_db = db(_sb / _nb);
  s.snr_c_db = db(_sc / _nb);
  s.b_share = static_cast<float>(_share / _nb);
  s.coherence = static_cast<float>(_coh / _nb);
  s.a_fade = static_cast<float>(static_cast<double>(_fade) / _nb);
  s.rescued = _fade ? static_cast<float>(static_cast<double>(_resc) / _fade) : 0.f;
  _sa = _sb = _sc = _share = _coh = 0;
  _nb = _fade = _resc = 0;
  return s;
}

}  // namespace arx
