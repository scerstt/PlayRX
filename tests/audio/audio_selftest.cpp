// Standalone self-test for the Play RX analog-audio additions. No adapter or sound device needed:
//   tests/audio/run.sh
// It feeds a synthetic FM sound subcarrier (6.0/6.5 MHz) and checks decoded tone amplitude, carrier rejection,
// ring fill/underrun/re-anchor rules, drift resampling, denoiser timeout bypass and the real worker pipeline.
#include "audio_ai.h"
#include "audio_post.h"
#include "audio_spectral.h"
#include "audio_recorder.h"
#include "audio_residual.h"
#include "audio_demod.h"
#include "audio_drift.h"
#include "audio_output.h"
#include "audio_pipeline.h"
#include "audio_ring.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace arx::perf {
void name_thread(const std::string &) {}  // test stub; the real perf.cpp names the worker thread
}

using namespace arx::audio;

static int g_failed = 0;
static int g_checks = 0;

#define CHECK(cond, what)                                                                                      \
  do {                                                                                                         \
    g_checks++;                                                                                                \
    if (!(cond)) {                                                                                             \
      g_failed++;                                                                                              \
      std::fprintf(stderr, "FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, what, #cond);                       \
    }                                                                                                          \
  } while (0)

static double now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static double tone_amplitude(const std::vector<float> &x, size_t start, size_t count, double freq, double fs = 48000.0) {
  const double w = -2.0 * M_PI * freq / fs;
  std::complex<double> sum(0, 0);
  for (size_t i = 0; i < count; i++) sum += static_cast<double>(x[start + i]) * std::polar(1.0, w * static_cast<double>(i));
  return 2.0 * std::abs(sum) / static_cast<double>(count);
}

static void test_baseband_ring() {
  BasebandRing ring;
  std::vector<float> data(37, 1.5f);
  // Fill every chunk (one sample each) and verify that a full ring refuses rather than blocking or overwriting.
  for (size_t i = 0; i < kBasebandChunkCount; i++) {
    BasebandChunk *c = ring.write_slot();
    CHECK(c != nullptr, "baseband write slot while not full");
    if (!c) break;
    c->samples[0] = static_cast<float>(i);
    c->frames = 1;
    c->gap = (i == 7);
    c->t_s = static_cast<double>(i);
    c->fs = 20e6;
    ring.commit(c);
  }
  CHECK(ring.queued_samples() == kBasebandChunkCount, "baseband queued sample count after fill");
  CHECK(ring.write_slot() == nullptr, "baseband ring is non-blocking when full");
  size_t n = 0;
  while (BasebandChunk *c = ring.peek()) {
    CHECK(c->samples[0] == static_cast<float>(n), "baseband data order");
    CHECK(c->gap == (n == 7), "baseband gap flag");
    ring.release();
    n++;
  }
  CHECK(n == kBasebandChunkCount, "baseband drained all chunks");
  CHECK(ring.queued_samples() == 0, "baseband queue empty after drain");
  BasebandChunk *c = ring.write_slot();
  CHECK(c != nullptr, "baseband reusable after drain");
  if (c) {
    std::fill(c->samples, c->samples + 37, 2.5f);
    c->frames = 37;
    c->gap = false;
    c->t_s = 12.0;
    c->fs = 20e6;
    ring.commit(c);
  }
  CHECK(ring.queued_samples() == 37, "baseband sample counter after reuse");
  if (BasebandChunk *d = ring.peek()) {
    CHECK(d->frames == 37 && d->samples[36] == 2.5f, "baseband samples copied to slot");
    ring.release();
  }
  ring.reset_no_concurrency();
  CHECK(ring.queued_samples() == 0 && !ring.has_data(), "baseband reset");
  (void)data;
}

static void test_pcm_ring_and_output() {
  PcmRing ring;
  CHECK(PcmRing::kCapacityFrames == 16384, "PCM ring capacity is 341 ms");
  std::vector<float> in(PcmRing::kCapacityFrames + 10, 0.25f);
  std::vector<double> pts(in.size());
  for (size_t i = 0; i < pts.size(); i++) pts[i] = 100.0 + static_cast<double>(i) / 48000.0;
  CHECK(ring.write(in.data(), pts.data(), in.size()) == PcmRing::kCapacityFrames, "PCM ring fills to capacity");
  CHECK(ring.write(in.data(), pts.data(), 10) == 0, "PCM ring short write when full");
  CHECK(ring.fill_frames() == PcmRing::kCapacityFrames, "PCM ring fill after full write");
  ring.reset_no_concurrency();

  // Wrap-around read/write. Fill to C-100, read C-200 (leaves 200), then write 150 so the write crosses the end.
  std::vector<float> wrap_in(PcmRing::kCapacityFrames - 100);
  std::vector<double> wrap_pts(wrap_in.size());
  for (size_t i = 0; i < wrap_in.size(); i++) {
    wrap_in[i] = static_cast<float>(i) + 1.0f;
    wrap_pts[i] = 100.0 + static_cast<double>(i) / 48000.0;
  }
  CHECK(ring.write(wrap_in.data(), wrap_pts.data(), wrap_in.size()) == wrap_in.size(), "PCM wrap setup write");
  std::vector<float> out(PcmRing::kCapacityFrames + 10);
  double first = 0;
  CHECK(ring.read(out.data(), &first, PcmRing::kCapacityFrames - 200) == PcmRing::kCapacityFrames - 200, "PCM wrap prefix read");
  CHECK(first == 100.0, "first timestamp returned");
  std::vector<float> in2(150);
  std::vector<double> pts2(150);
  for (size_t i = 0; i < 150; i++) {
    in2[i] = static_cast<float>(i) + 1000.0f;
    pts2[i] = 500.0 + static_cast<double>(i) / 48000.0;
  }
  CHECK(ring.write(in2.data(), pts2.data(), 150) == 150, "PCM write across wrap boundary");
  const size_t left = static_cast<size_t>(PcmRing::kCapacityFrames - 100 - (PcmRing::kCapacityFrames - 200));
  CHECK(ring.read(out.data(), &first, left + 150) == left + 150, "PCM read across wrap boundary");
  CHECK(out[left] == 1000.0f && out[left + 149] == 1149.0f, "PCM wrapped samples intact");
  const bool wrapped_values_ok = out[left - 1] == static_cast<float>(PcmRing::kCapacityFrames - 100);
  CHECK(wrapped_values_ok, "PCM old tail samples intact");
  CHECK(ring.read(out.data(), &first, 1) == 0, "PCM read stops at empty after wrap");
  ring.reset_no_concurrency();

  // PcmOutputState: prefill, normal consumption, underrun, re-prime.
  PcmOutputState st(ring, 40.0, 20.0);
  std::vector<float> buf(480, 1.f);
  CHECK(st.pull_mono(buf.data(), 480) == 0, "no prefill: no consumption");
  CHECK(!st.playing() && st.underruns() == 0, "initial silence is not an underrun");

  const double base = now_s() - 0.05;
  std::vector<float> pre(1920, 0.5f);
  std::vector<double> pre_pts(1920);
  for (size_t i = 0; i < pre_pts.size(); i++) pre_pts[i] = base + static_cast<double>(i) / 48000.0;
  CHECK(ring.write(pre.data(), pre_pts.data(), pre.size()) == 1920, "PCM write prefill");
  for (int i = 0; i < 4; i++) CHECK(st.pull_mono(buf.data(), 480) == 480, "PCM normal pull 480");
  CHECK(st.playing(), "PCM playing after prefill");
  CHECK(st.pulled_frames() == 1920, "PCM pulled frame count");
  CHECK(st.age_ms() > 0.0, "audio age is populated from timestamps");
  CHECK(st.pull_mono(buf.data(), 480) == 0, "PCM empty pull returns zero");
  CHECK(st.underruns() == 1 && st.underrun_frames() == 480 && !st.playing(), "PCM underrun counted and re-armed");
  CHECK(st.pull_mono(buf.data(), 480) == 0 && st.underruns() == 1, "re-prime wait is not another underrun");

  CHECK(ring.write(pre.data(), pre_pts.data(), 1440) == 1440, "PCM second prefill (30 ms)");
  CHECK(st.pull_mono(buf.data(), 480) == 0, "still below 40 ms prefill threshold");
  CHECK(ring.write(pre.data(), pre_pts.data(), 480) == 480, "PCM second prefill top-up");
  CHECK(st.pull_mono(buf.data(), 480) == 480 && st.playing(), "PCM plays again at prefill");
  st.reset();
  CHECK(!st.playing() && st.underruns() == 0 && st.age_ms() < 0, "output state reset");

  // pull_stereo duplicates mono and zeroes the remainder. A fresh prefill fades in over 10 ms.
  ring.reset_no_concurrency();
  st.set_fade_ms(10.0);
  CHECK(ring.write(pre.data(), pre_pts.data(), 1920) == 1920, "PCM stereo prefill");
  std::vector<float> stereo(480 * 2, 7.f);
  st.pull_stereo(stereo.data(), 480);
  CHECK(stereo[0] == 0.0f && stereo[1] == 0.0f, "stereo fade-in starts at zero");
  CHECK(st.fade_ins() == 1, "fade-in counted once after prefill");
  CHECK(std::fabs(stereo[958] - 0.5f) < 0.002f && std::fabs(stereo[959] - 0.5f) < 0.002f,
        "stereo duplicates mono at the end of the fade-in");
  CHECK(ring.write(pre.data(), pre_pts.data(), 480) == 480, "extra PCM before stereo steady pull");
  std::fill(stereo.begin(), stereo.end(), 7.f);
  st.pull_stereo(stereo.data(), 480);
  CHECK(stereo[0] == 0.5f && stereo[1] == 0.5f && stereo[958] == 0.5f && stereo[959] == 0.5f,
        "stereo steady output duplicates mono exactly");

  // Underrun with a partial block: last available frames fade to zero, then the output re-arms and fades in.
  ring.reset_no_concurrency();
  st.set_fade_ms(10.0);
  CHECK(ring.write(pre.data(), pre_pts.data(), 1920) == 1920, "fade test prefill");
  std::vector<float> fbuf(480, 9.f);
  CHECK(st.pull_mono(fbuf.data(), 480) == 480, "fade test pull 1");
  CHECK(st.pull_mono(fbuf.data(), 480) == 480, "fade test pull 2");
  CHECK(st.pull_mono(fbuf.data(), 480) == 480, "fade test pull 3");
  CHECK(ring.write(pre.data(), pre_pts.data(), 100) == 100, "fade test partial tail");
  CHECK(st.pull_mono(fbuf.data(), 480) == 480, "fade test full pull before short block");
  std::fill(fbuf.begin(), fbuf.end(), 9.f);
  const std::uint64_t before_under = st.underruns();
  CHECK(st.pull_mono(fbuf.data(), 480) == 100, "underflow returns the remaining frames");
  CHECK(st.underruns() == before_under + 1 && st.underrun_frames() == 380, "partial underflow counts missing frames");
  CHECK(st.fade_outs() == 1, "partial underflow fades out and counts once");
  CHECK(std::fabs(fbuf[0]) > 0.4f && fbuf[99] == 0.0f, "fade-out ends at zero and preserves the start of the tail");
  CHECK(!st.playing(), "underflow stops playing until re-primed");
  CHECK(ring.write(pre.data(), pre_pts.data(), 1920) == 1920, "refill after underflow");
  std::fill(fbuf.begin(), fbuf.end(), 9.f);
  CHECK(st.pull_mono(fbuf.data(), 480) == 480, "pull after underflow");
  CHECK(fbuf[0] == 0.0f && st.fade_ins() == 2 && st.playing(), "re-prime starts with a zero fade-in");
}

static void test_drift_controller() {
  DriftController n;
  CHECK(n.on_block(0, false).ratio == 1.0, "not playing: unity");
  CHECK(n.on_block(40, true).ratio == 1.0, "first playing block: unity");
  CHECK(n.on_block(43, true).ratio == 1.0, "deadband high edge: unity");
  CHECK(n.on_block(37, true).ratio == 1.0, "deadband low edge: unity");
  DriftDecision d = n.on_block(30, true);
  CHECK(std::fabs(d.ratio - 1.001) < 1e-9, "low fill speeds audio up by ~1000 ppm");
  d = n.on_block(60, true);
  CHECK(std::fabs(d.ratio - 0.998) < 1e-9, "high fill slows audio down by ~2000 ppm");
  d = n.on_block(0, true);
  CHECK(std::fabs(d.ratio - (1.0 + 2500e-6)) < 1e-9, "correction clamped at max_ppm");
  CHECK(d.reanchor, "hard-low resets once");
  d = n.on_block(0, true);
  CHECK(!d.reanchor, "low limit is not recounted every block");

  DriftController h;
  h.on_block(40, true);
  double t = 0.001;
  (void)t;
  h.reset();
  h.on_block(40, true);  // first playing
  d = h.on_block(50, true);  // exit start state
  CHECK(!d.drop_block, "normal block not dropped");
  d = h.on_block(125, true);
  CHECK(d.drop_block && d.reanchor && d.ratio == 1.0, "hard-high reanchor drops and resets");
  d = h.on_block(100, true);
  CHECK(d.drop_block && !d.reanchor, "still draining after high limit");
  d = h.on_block(41, true);
  CHECK(!d.drop_block && !d.reanchor, "resumes once below target + deadband");
  d = h.on_block(60, true);
  CHECK(!d.drop_block, "normal correction again after high drain");
}

static void test_drift_resampler() {
  const size_t N = 96000;  // two seconds at 48 kHz
  std::vector<float> in(N);
  for (size_t i = 0; i < N; i++) in[i] = 0.5f * static_cast<float>(std::sin(2.0 * M_PI * 1000.0 * i / 48000.0));
  std::vector<float> out, pts;
  std::vector<double> out_pts;
  DriftResampler r;
  out.reserve(N + 1000);
  out_pts.reserve(N + 1000);
  for (size_t i = 0; i < N; i += 960) {
    r.process(in.data() + i, 960, 1.0, 100.0 + static_cast<double>(i) / 48000.0, out, &out_pts);
  }
  CHECK(out.size() == 95998, "unity resampler has only its 2-frame lookahead missing");
  CHECK(out_pts.size() == out.size(), "resampler timestamp count");
  CHECK(out_pts.back() > out_pts.front() + 1.99, "resampler timestamps span the stream");
  bool mono = true;
  for (size_t i = 1; i < out_pts.size(); i++) mono &= out_pts[i] > out_pts[i - 1];
  CHECK(mono, "resampler timestamps increase");
  double amp = tone_amplitude(out, 4800, 48000, 1000.0);
  CHECK(std::fabs(amp - 0.5) < 0.02, "unity resampler preserves 1 kHz amplitude");

  r.reset();
  out.clear();
  out_pts.clear();
  for (size_t i = 0; i < N; i += 960) r.process(in.data() + i, 960, 1.0025, 200.0 + i / 48000.0, out, &out_pts);
  CHECK(out.size() > N + 150 && out.size() < N + 350, "positive drift adds about 0.25% output frames");
  double rms = 0.0;
  for (size_t i = 4800; i < 4800 + 48000; i++) rms += static_cast<double>(out[i]) * out[i];
  rms = std::sqrt(rms / 48000.0);
  CHECK(std::fabs(rms - 0.5 / std::sqrt(2.0)) < 0.03, "slightly faster resampling keeps signal level");
  r.reset();
  out.clear();
  out_pts.clear();
  for (size_t i = 0; i < N; i += 960) r.process(in.data() + i, 960, 0.9975, 300.0 + i / 48000.0, out, &out_pts);
  CHECK(out.size() > N - 350 && out.size() < N - 150, "negative drift removes about 0.25% output frames");

  // Constant DC is preserved across block boundaries (no zero padding dip).
  std::vector<float> ones(4800, 0.75f);
  r.reset();
  out.clear();
  for (int b = 0; b < 5; b++) r.process(ones.data() + b * 960, 960, 1.0, 0.0, out, nullptr);
  bool flat = out.size() > 4790;
  for (float v : out) flat &= std::fabs(v - 0.75f) < 1e-5f;
  CHECK(flat, "resampler keeps DC flat through block boundaries");
}

// 30-minute closed-loop simulation of the drift controller against a sound clock that runs at hw_ppm. It models the
// same 10 ms pull periods, 40 ms prefill, 20 ms producer blocks and the controller's unity-first-block rule.
// No actual resampler samples are needed here (its output count follows ratio; that is tested above): the point
// is that the fill stays bounded for a long time and does not slowly walk away.
static void test_drift_closed_loop() {
  const int steps = 30 * 60 * 50;  // 30 minutes of 20 ms blocks
  for (double hw_ppm : {-1000.0, 0.0, 1000.0, -4000.0}) {
    DriftController dc;
    double fill = 0.0, frac_out = 0.0, frac_con = 0.0;
    bool playing = false;
    std::uint64_t underruns = 0, reanchors = 0, drops = 0;
    double min_fill = 1e9, max_fill = 0.0, first_minute = 0.0, last_minute = 0.0;
    int first_n = 0, last_n = 0;
    for (int s = 0; s < steps; s++) {
      for (int k = 0; k < 2; k++) {  // two 10 ms output callbacks per block
        const double want = 480.0 * (1.0 + hw_ppm * 1e-6) + frac_con;
        const int consume = static_cast<int>(want);
        frac_con = want - consume;
        if (!playing) {
          if (fill >= 48000.0 * 0.040) playing = true;
          else continue;
        }
        if (fill >= consume) fill -= consume;
        else { fill = 0.0; playing = false; underruns++; }
      }
      const double fill_ms = fill * 1000.0 / 48000.0;
      const DriftDecision d = dc.on_block(fill_ms, playing);
      if (d.reanchor) reanchors++;
      if (d.drop_block) { drops++; continue; }
      const double w = 960.0 * d.ratio + frac_out;
      const int add = static_cast<int>(w);
      frac_out = w - add;
      fill += add;
      if (s >= 500) {
        const double fms = fill * 1000.0 / 48000.0;
        min_fill = std::min(min_fill, fms);
        max_fill = std::max(max_fill, fms);
        if (s >= 3000 && s < 6000) { first_minute += fms; first_n++; }
        if (s >= steps - 3000) { last_minute += fms; last_n++; }
      }
    }
    std::printf("drift sim clock %+.0f ppm: fill %.1f..%.1f ms, first minute %.1f, last minute %.1f, underruns %llu, reanchors %llu, dropped blocks %llu\n",
                hw_ppm, min_fill, max_fill, first_minute / first_n, last_minute / last_n,
                static_cast<unsigned long long>(underruns), static_cast<unsigned long long>(reanchors),
                static_cast<unsigned long long>(drops));
    CHECK(max_fill < 165.0 && min_fill > 5.0, "closed loop keeps the PCM fill bounded for 30 minutes");
    CHECK(std::fabs(last_minute / last_n - first_minute / first_n) < 3.0, "closed loop fill has no long-term upward trend");
    if (hw_ppm == -4000.0) {
      CHECK(drops > 0 && reanchors > 0, "extreme slow clock is caught by hard-high truncation/re-anchor");
    } else if (hw_ppm == 0.0 || std::fabs(hw_ppm) == 1000.0) {
      CHECK(underruns == 0 && reanchors == 0 && drops == 0, "normal clock error is corrected only by micro-resampling");
      CHECK(min_fill > 20.0 && max_fill < 100.0, "normal clock error fill stays close to the 40 ms target");
    }
  }
}
static float rng_noise(std::uint32_t &state) {
  state = state * 1664525u + 1013904223u;
  return (static_cast<float>((state >> 8) & 0xFFFFu) / 32768.0f) - 1.0f;
}

static void fill_sine(float *x, size_t n, double amp, double freq, double phase = 0.0) {
  for (size_t i = 0; i < n; ++i) x[i] = static_cast<float>(amp * std::sin(phase + 2.0 * M_PI * freq * static_cast<double>(i) / 48000.0));
}

static void test_post() {
  // All deterministic processing off: the pure-DSP post seam must be bit-for-bit transparent from the first block.
  AudioPostConfig bypass;
  bypass.gate_enabled = false;
  bypass.pulse_enabled = false;
  std::vector<float> block(960);
  for (size_t i = 0; i < block.size(); ++i)
    block[i] = static_cast<float>(0.4 * std::sin(0.11 * static_cast<double>(i)) + 0.2 * std::cos(0.037 * static_cast<double>(i)));
  const std::vector<float> original = block;
  PostProcessor pp;
  pp.process(block.data(), block.size(), bypass, true);
  CHECK(std::memcmp(block.data(), original.data(), block.size() * sizeof(float)) == 0,
        "post: gate off + pulse off passes every sample bit-exactly (first block)");

  // The new default is gate off: transport mute is opt-in. RMS/HF are diagnostics, never a muting criterion.
  AudioPostConfig gc;
  CHECK(!gc.gate_enabled, "gate: transport gate defaults OFF");
  gc.pulse_enabled = false;
  gc.gate_enabled = true;
  gc.gate_hold_ms = 20.0f;
  PostProcessor g;
  for (int i = 0; i < 3; ++i) {
    fill_sine(block.data(), block.size(), 0.5, 1000.0, 0.0);
    g.process(block.data(), block.size(), gc, true);
  }
  CHECK(g.state() == GateState::Normal, "gate: healthy sidechain reaches NORMAL");
  CHECK(g.gain() > 0.999f, "gate: NORMAL gain is open");
  CHECK(std::fabs(g.last_rms_db() - (-9.0309f)) < 0.15f, "gate: RMS diagnostic is about -9 dBFS for a 0.5 sine");
  CHECK(g.last_hf_ratio() < 0.1f, "gate: 1 kHz tone has a low high-frequency ratio");

  // White noise is NOT muted any more: a noisy FPV link must still pass quiet/loud audio. HF/RMS only report.
  std::uint32_t rng = 0x1234567u;
  std::vector<float> noise(960);
  for (float &v : noise) v = rng_noise(rng) * 0.2f;
  g.process(noise.data(), noise.size(), gc, true);
  CHECK(g.state() == GateState::Normal && g.gain() > 0.999f, "gate: white noise no longer locks MUTE");
  CHECK(g.last_hf_ratio() > gc.gate_hf_mute, "gate: HF diagnostic still reports the white noise");
  fill_sine(block.data(), block.size(), 0.004, 1000.0, 0.0);
  g.process(block.data(), block.size(), gc, true);
  CHECK(g.state() == GateState::Normal && g.gain() > 0.999f, "gate: quiet tone stays open (no RMS lock)");

  // Only the carrier/video sidechain can close the optional transport gate, and it recovers when healthy again.
  for (int i = 0; i < 3; ++i) {
    fill_sine(block.data(), block.size(), 0.5, 1000.0, 0.0);
    g.process(block.data(), block.size(), gc, false);
  }
  CHECK(g.state() == GateState::Mute, "gate: carrier/video sidechain failure reaches MUTE");
  CHECK(g.gain() < 0.001f, "gate: MUTE gain is closed");
  for (int i = 0; i < 3; ++i) {
    fill_sine(block.data(), block.size(), 0.012, 1000.0, 0.0);
    g.process(block.data(), block.size(), gc, true);
  }
  CHECK(g.state() == GateState::Normal && g.gain() > 0.999f, "gate: recovers NORMAL when sidechain returns, even for quiet audio");

  // With the gate OFF (default), even a noise-looking signal is passed bit-exactly once the limiter is off.
  AudioPostConfig gd = gc;
  gd.gate_enabled = false; gd.pulse_enabled = false;
  PostProcessor gdproc;
  std::vector<float> dry_noise = noise;
  gdproc.process(dry_noise.data(), dry_noise.size(), gd, false);
  CHECK(gdproc.state() == GateState::Normal && gdproc.gain() > 0.999f, "gate: disabled gate ignores bad sidechain");
  CHECK(std::memcmp(dry_noise.data(), noise.data(), noise.size() * sizeof(float)) == 0,
        "gate: disabled gate + limiter passes noise bit-exactly");

  // A discontinuity fades in from zero, but does not push the gate into a locked CRITICAL/MUTE state.
  g.on_discontinuity();
  fill_sine(block.data(), block.size(), 0.05, 1000.0, 0.0);
  g.process(block.data(), block.size(), gc, true);
  CHECK(g.state() == GateState::Normal && g.gain() > 0.999f, "gate: discontinuity fails open after fade-in");
  // Pulse limiter: establish a quiet reference, then inject a one-sample click. It must be limited without modifying
  // steady loud audio (no false triggers).
  AudioPostConfig pc;
  pc.gate_enabled = false;
  pc.pulse_enabled = true;
  PostProcessor p;
  std::vector<float> quiet(960);
  fill_sine(quiet.data(), quiet.size(), 0.01, 1000.0);
  p.process(quiet.data(), quiet.size(), pc, true);
  std::vector<float> clicked = quiet;
  clicked[400] += 0.5f;
  p.process(clicked.data(), clicked.size(), pc, true);
  CHECK(p.pulses() >= 1, "pulse: transient above reference + floor counted");
  CHECK(std::fabs(clicked[400]) <= 0.06f, "pulse: click is limited to the envelope-based ceiling");
  CHECK(std::fabs(clicked[399]) < 0.02f, "pulse: surrounding quiet audio was not replaced by wild ringing");

  PostProcessor p2;
  for (int k = 0; k < 20; ++k) {
    fill_sine(block.data(), block.size(), 0.8, 1000.0, static_cast<double>(k) * 0.02);
    p2.process(block.data(), block.size(), pc, true);
  }
  CHECK(p2.pulses() == 0, "pulse: a steady loud 1 kHz tone does not false-trigger the limiter");
  fill_sine(block.data(), block.size(), 0.8, 1000.0, 0.0);
  std::vector<float> tone = block;
  p2.process(block.data(), block.size(), pc, true);
  CHECK(std::memcmp(block.data(), tone.data(), tone.size() * sizeof(float)) == 0,
        "pulse: below-threshold audio is bit-identical");

  // Disabling both DSP stages after normal use is bit-exact again (steady state).
  AudioPostConfig off = bypass;
  PostProcessor bypass2;
  std::vector<float> x(960, 0.125f);
  const std::vector<float> x0 = x;
  bypass2.process(x.data(), x.size(), off, true);
  CHECK(std::memcmp(x.data(), x0.data(), x.size() * sizeof(float)) == 0, "post: explicit bypass is bit-exact");
}

static void test_rnnoise_and_ai() {
  const std::string model = find_rnnoise_model();
  CHECK(!model.empty(), "RNNoise: finds the runtime weights next to the test executable");
  std::printf("RNNoise model: %s\n", model.c_str());
  if (model.empty()) return;
  RNNoiseDenoiser rn;
  std::string err;
  const bool loaded = rn.load_model(model, err);
  CHECK(loaded, "RNNoise: loads official weights blob");
  if (!loaded) { std::printf("RNNoise load error: %s\n", err.c_str()); return; }
  CHECK(rn.ready(), "RNNoise: ready after load");

  std::uint32_t rng = 0x9876543u;
  std::vector<float> in(480), out(480), dry(480);
  for (float &v : dry) v = rng_noise(rng) * 0.05f;
  rn.process_frame(dry.data(), out.data());
  double first_peak = 0.0;
  for (float v : out) first_peak = std::max(first_peak, static_cast<double>(std::fabs(v)));
  CHECK(first_peak < 1.0e-6, "RNNoise: first output frame is the 10 ms lookahead frame (near zero)");

  double in_e = 0.0, out_e = 0.0;
  int frames = 0;
  for (int k = 0; k < 200; ++k) {
    for (float &v : in) v = rng_noise(rng) * 0.05f;
    rn.process_frame(in.data(), out.data());
    if (k >= 100) {
      for (int i = 0; i < 480; ++i) { in_e += static_cast<double>(in[i]) * in[i]; out_e += static_cast<double>(out[i]) * out[i]; }
      frames++;
    }
  }
  const double ratio = std::sqrt(out_e / (in_e + 1.0e-30));
  std::printf("RNNoise white-noise RMS ratio after warm-up: %.4f (input %.5f, output %.5f)\n", ratio,
              std::sqrt(in_e / (frames * 480)), std::sqrt(out_e / (frames * 480)));
  CHECK(ratio < 0.2, "RNNoise: reduces synthetic white noise substantially");
  CHECK(std::isfinite(ratio), "RNNoise: output is finite");

  // ---- unified AI stage ----
  AiPostStage ai;
  CHECK(ai.init(""), "AI stage: initializes RNNoise from the runtime model");
  CHECK(ai.available(), "AI stage: reports model available");
  AudioPostConfig cfg;
  cfg.ai_mode = AiMode::Off;
  cfg.ai_mix = 1.0f;
  std::vector<float> block(960), keep(960);
  for (size_t i = 0; i < block.size(); ++i) block[i] = static_cast<float>(0.2 * std::sin(i * 0.09));
  keep = block;
  ai.process(block.data(), 960, cfg, GateState::Normal);
  CHECK(std::memcmp(block.data(), keep.data(), block.size() * sizeof(float)) == 0, "AI Off: bit-exact branch, no touch");
  cfg.ai_mode = AiMode::RNNoise;
  cfg.ai_mix = 0.0f;
  keep = block;
  ai.process(block.data(), 960, cfg, GateState::Normal);
  CHECK(std::memcmp(block.data(), keep.data(), block.size() * sizeof(float)) == 0, "AI wet=0: bit-exact pure-DSP branch");
  cfg.ai_mix = 1.0f;
  ai.process(block.data(), 960, cfg, GateState::Mute);
  CHECK(ai.metrics().state == "bypassed", "AI: only-NORMAL rule bypasses outside NORMAL");
  CHECK(ai.calls() == 0, "AI: bypassed path did not call the network");

  // Enable while the gate is NORMAL: fade out, 10 ms warm-up frame, fade in, then steady.
  for (int k = 0; k < 60; ++k) {
    for (size_t i = 0; i < block.size(); ++i)
      block[i] = static_cast<float>(rng_noise(rng) * 0.04) + static_cast<float>(0.03 * std::sin(2.0 * M_PI * 400.0 * (k * 960 + i) / 48000.0));
    ai.process(block.data(), 960, cfg, GateState::Normal);
  }
  const AiMetrics am = ai.metrics();
  CHECK(am.available, "AI metrics: available");
  CHECK(am.state == "active", "AI: reaches active steady state after smooth fade-in");
  CHECK(am.calls >= 50, "AI metrics: network calls counted");
  CHECK(am.p99_ms > 0.0 && am.p99_ms < 20.0, "AI metrics: P99 latency is populated and below the block");
  CHECK(am.latency_ms == 10.0, "AI metrics: declares RNNoise 10 ms latency");

  // Switch Off: it fades to zero, then returns to dry; after the transition a block must be bit-exact.
  cfg.ai_mode = AiMode::Off;
  for (int k = 0; k < 5; ++k) {
    for (size_t i = 0; i < block.size(); ++i) block[i] = static_cast<float>(rng_noise(rng) * 0.01);
    ai.process(block.data(), 960, cfg, GateState::Normal);
  }
  std::vector<float> offblock(960), offkeep(960);
  for (size_t i = 0; i < offblock.size(); ++i) offblock[i] = static_cast<float>(0.2 * std::sin(i * 0.09));
  offkeep = offblock;
  ai.process(offblock.data(), 960, cfg, GateState::Normal);
  CHECK(std::memcmp(offblock.data(), offkeep.data(), offblock.size() * sizeof(float)) == 0,
        "AI: after turning Off the steady-state block is bit-exact dry");

  // Forced tiny deadline to exercise the time-budget auto bypass (production default is 5 ms).
  AiPostStage slow;
  CHECK(slow.init(""), "AI timeout test: init");
  AudioPostConfig tc = cfg;
  tc.ai_mode = AiMode::RNNoise;
  tc.ai_timeout_us = 1;
  for (int k = 0; k < 12; ++k) {
    for (size_t i = 0; i < block.size(); ++i) block[i] = static_cast<float>(rng_noise(rng) * 0.03);
    slow.process(block.data(), 960, tc, GateState::Normal);
  }
  const AiMetrics sm = slow.metrics();
  CHECK(sm.fallbacks >= 1, "AI timeout: over-budget inference increments the fallback counter");
  CHECK(sm.state == "auto_bypass", "AI timeout: latches AUTO BYPASS");
  // Changing the budget (or toggling the mode) clears the latch immediately instead of requiring a restart.
  tc.ai_timeout_us = 5000000;
  for (int k = 0; k < 12; ++k) {
    for (size_t i = 0; i < block.size(); ++i) block[i] = static_cast<float>(rng_noise(rng) * 0.03);
    slow.process(block.data(), 960, tc, GateState::Normal);
  }
  CHECK(slow.metrics().state == "active", "AI timeout: changing the time budget clears latch and recovers");
  CHECK(slow.fallbacks() == sm.fallbacks, "AI timeout: recovered path adds no new fallback");
}
static void test_residual_enhancer() {
  AudioPostConfig c;
  c.residual_enabled = true;
  c.residual_threshold_db = -40.0f;
  c.residual_ratio = 2.0f;
  c.residual_max_cut_db = 18.0f;
  c.residual_attack_ms = 2.0f;
  c.residual_release_ms = 120.0f;
  c.residual_makeup_db = 0.0f;
  c.residual_limiter_ceiling_db = -1.0f;
  c.residual_limiter_release_ms = 60.0f;
  std::vector<float> block(960), orig;
  auto fill = [&](double amp, std::uint64_t &sample) {
    for (int i = 0; i < 960; ++i, ++sample)
      block[i] = static_cast<float>(amp * std::sin(2.0 * M_PI * 997.0 * static_cast<double>(sample) / 48000.0));
  };
  std::uint64_t sample = 0;
  fill(0.1, sample); orig = block;
  ResidualEnhancer r;
  c.residual_enabled = false;
  r.process(block.data(), block.size(), c, true);
  CHECK(std::memcmp(block.data(), orig.data(), block.size() * sizeof(float)) == 0 && !r.active(),
        "residual: disabled master is bit-exact dry");
  c.residual_enabled = true;
  orig = block;
  r.process(block.data(), block.size(), c, false);  // AI active / no profile ready
  CHECK(std::memcmp(block.data(), orig.data(), block.size() * sizeof(float)) == 0 && !r.active(),
        "residual: not allowed (AI on / no profile) is bit-exact dry");
  CHECK(r.input_rms_db() > -30.0 && r.input_rms_db() < -20.0, "residual: post-spectral input RMS is measured while dry");

  // Low-level residual is softly expanded once the 10 ms fade-in has finished.
  double in_e = 0.0, out_e = 0.0;
  int measured = 0;
  for (int k = 0; k < 120; ++k) {
    fill(0.002, sample);
    orig = block;
    r.process(block.data(), block.size(), c, true);
    if (r.active() && k >= 80) {
      for (int i = 0; i < 960; ++i) { in_e += orig[i] * orig[i]; out_e += block[i] * block[i]; }
      ++measured;
    }
  }
  const double low_ratio = std::sqrt(out_e / (in_e + 1.0e-30));
  std::printf("residual soft expander low-level RMS ratio: %.4f, gain %.2f dB, input %.1f dBFS\n", low_ratio,
              r.expander_gain_db(), r.input_rms_db());
  CHECK(measured > 20 && r.active(), "residual: enabled stage settles active");
  CHECK(low_ratio < 0.65 && low_ratio > 0.05, "residual: low-level residual is softly attenuated");
  CHECK(r.expander_gain_db() < -3.0 && r.expander_gain_db() > -18.1, "residual: expander gain stays within max cut");

  // A healthy high-level signal stays essentially untouched by the expander (no make-up yet).
  in_e = out_e = 0.0;
  for (int k = 0; k < 50; ++k) {
    fill(0.1, sample);
    orig = block;
    r.process(block.data(), block.size(), c, true);
    if (k >= 40) for (int i = 0; i < 960; ++i) { in_e += orig[i] * orig[i]; out_e += block[i] * block[i]; }
  }
  const double high_ratio = std::sqrt(out_e / (in_e + 1.0e-30));
  CHECK(high_ratio > 0.97 && high_ratio < 1.03, "residual: high-level valid signal passes the expander");

  // Manual make-up gain after the expander: +6 dB, with plenty of limiter headroom.
  AudioPostConfig m = c;
  m.residual_ratio = 1.0f;  // expander off, keep make-up + limiter
  m.residual_makeup_db = 6.0f;
  ResidualEnhancer rm;
  in_e = out_e = 0.0;
  for (int k = 0; k < 40; ++k) {
    fill(0.1, sample);
    orig = block;
    rm.process(block.data(), block.size(), m, true);
    if (k >= 30) for (int i = 0; i < 960; ++i) { in_e += orig[i] * orig[i]; out_e += block[i] * block[i]; }
  }
  double measured_ratio = std::sqrt(out_e / (in_e + 1.0e-30));
  std::printf("residual +6 dB make-up measured ratio: %.4f\n", measured_ratio);
  CHECK(measured_ratio > 1.90 && measured_ratio < 2.05, "residual: +6 dB manual make-up gain is applied after expander");

  // Peak protection after a large make-up gain: output must not exceed the selected ceiling.
  AudioPostConfig lc = c;
  lc.residual_ratio = 1.0f;
  lc.residual_makeup_db = 18.0f;
  lc.residual_limiter_ceiling_db = -6.0f;
  ResidualEnhancer rl;
  float peak = 0.0f;
  for (int k = 0; k < 40; ++k) {
    fill(0.5, sample);
    rl.process(block.data(), block.size(), lc, true);
    if (k >= 30) for (float v : block) peak = std::max(peak, std::fabs(v));
  }
  const double ceil_lin = std::pow(10.0, -6.0 / 20.0);
  std::printf("residual limiter peak %.6f (ceiling %.6f), limiter gain %.2f dB\n", peak, ceil_lin, rl.limiter_gain_db());
  CHECK(peak <= ceil_lin + 1.0e-4f && peak > 0.9f * ceil_lin, "residual: peak limiter enforces the manual output ceiling");
  CHECK(rl.limiter_gain_db() < -12.0, "residual: limiter reports its active gain reduction");

  // Switching the master off fades out, then the stage returns to exact dry samples.
  lc.residual_enabled = false;
  for (int k = 0; k < 4; ++k) {
    fill(0.1, sample);
    rl.process(block.data(), block.size(), lc, true);
  }
  CHECK(!rl.active(), "residual: master off fades out and disengages");
  fill(0.1, sample); orig = block;
  rl.process(block.data(), block.size(), lc, true);
  CHECK(std::memcmp(block.data(), orig.data(), block.size() * sizeof(float)) == 0,
        "residual: after disengage the dry block is bit-exact");
}

static void test_audio_recorder() {
  const std::filesystem::path path = std::filesystem::temp_directory_path() / "playrx-audio-recorder-selftest.wav";
  std::error_code ec;
  std::filesystem::remove(path, ec);
  AudioRecorder r;
  CHECK(!r.accepting() && !r.busy(), "audio recorder: idle at construction");
  CHECK(!r.start(""), "audio recorder: an empty path is rejected");
  CHECK(r.start(path.string(), 48000), "audio recorder: start succeeds");
  CHECK(r.accepting() && r.busy(), "audio recorder: active/busy flags after start");
  std::vector<float> block(960);
  const int blocks = 100;  // 2 s at 48 kHz
  for (int b = 0; b < blocks; ++b) {
    for (int i = 0; i < 960; ++i) {
      const double t = static_cast<double>(b * 960 + i) / 48000.0;
      block[i] = static_cast<float>(0.5 * std::sin(2.0 * M_PI * 440.0 * t));
    }
    r.process(block.data(), 960);
  }
  r.stop();
  for (int k = 0; k < 3000 && r.busy(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(!r.busy() && !r.accepting(), "audio recorder: stop flushes and returns to idle");
  CHECK(r.recorded_frames() == 96000 && r.dropped_frames() == 0, "audio recorder: all processed frames were written");
  CHECK(r.error().empty() && r.output_path() == path.string(), "audio recorder: no error, path retained");
  std::vector<unsigned char> wav;
  {
    std::ifstream f(path, std::ios::binary);
    wav.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  CHECK(wav.size() == 44u + 96000u * 2u, "audio recorder: WAV file has header + 16-bit mono data");
  bool header_ok = wav.size() >= 44;
  auto u16 = [&](std::size_t off) -> std::uint32_t { return wav[off] | (static_cast<std::uint32_t>(wav[off + 1]) << 8); };
  auto u32 = [&](std::size_t off) -> std::uint32_t {
    return wav[off] | (static_cast<std::uint32_t>(wav[off + 1]) << 8) | (static_cast<std::uint32_t>(wav[off + 2]) << 16) |
           (static_cast<std::uint32_t>(wav[off + 3]) << 24);
  };
  if (header_ok) {
    header_ok = std::memcmp(wav.data(), "RIFF", 4) == 0 && std::memcmp(wav.data() + 8, "WAVE", 4) == 0 &&
                std::memcmp(wav.data() + 12, "fmt ", 4) == 0 && u16(20) == 1 && u16(22) == 1 && u32(24) == 48000 &&
                u32(28) == 96000 && u16(32) == 2 && u16(34) == 16 && std::memcmp(wav.data() + 36, "data", 4) == 0 &&
                u32(40) == 192000 && u32(4) == 192036;
  }
  CHECK(header_ok, "audio recorder: RIFF/WAVE PCM header, 48 kHz/16-bit/mono sizes are correct");
  double peak = 0.0;
  if (header_ok) {
    for (std::size_t i = 0; i < 96000; ++i) {
      const int sample = static_cast<std::int16_t>(u16(44 + i * 2));
      peak = std::max(peak, std::fabs(static_cast<double>(sample) / 32767.0));
    }
  }
  std::printf("audio recorder WAV: %zu bytes, %llu frames, peak %.3f\n", wav.size(),
              static_cast<unsigned long long>(r.recorded_frames()), peak);
  CHECK(peak > 0.45 && peak < 0.55, "audio recorder: recorded PCM carries the 440 Hz / 0.5 amplitude signal");
  r.process(block.data(), 960);
  CHECK(r.recorded_frames() == 96000, "audio recorder: samples after stop are ignored");
  CHECK(r.start(path.string(), 48000), "audio recorder: can start a new take after finalisation");
  r.process(block.data(), 960);
  r.stop();
  for (int k = 0; k < 3000 && r.busy(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(!r.busy() && r.recorded_frames() == 960, "audio recorder: second take resets frame count");
  std::filesystem::remove(path, ec);
}

static void test_spectral() {
  const std::filesystem::path path = std::filesystem::temp_directory_path() / "playrx-noise-profile-selftest.bin";
  std::error_code ec;
  std::filesystem::remove(path, ec);
  SpectralNoiseReducer r;
  CHECK(!r.set_profile_path(path.string()), "spectral: no profile file yet, dry only");
  std::uint32_t rng = 0x51f15e5u;
  std::vector<float> block(960), orig(960);
  for (float &v : block) v = rng_noise(rng) * 0.05f;
  orig = block;
  r.process(block.data(), block.size(), false, 1.5f, 0.12f);
  CHECK(std::memcmp(block.data(), orig.data(), block.size() * sizeof(float)) == 0, "spectral: no-profile state is bit-exact dry");

  // Capture the full UI length (20 s) of stationary noise. Analysis happens on a background thread; the audio
  // thread only copies blocks and later polls the result.
  CHECK(r.start_capture(20.0), "spectral: 20 s capture starts");
  CHECK(r.capturing(), "spectral: capturing flag");
  for (int k = 0; k < 1300 && r.capturing(); ++k) {
    for (float &v : block) v = rng_noise(rng) * 0.08f;
    r.observe_raw(block.data(), block.size());
  }
  CHECK(!r.capturing() && r.analyzing(), "spectral: 20 s capture finished into asynchronous analysis");
  for (int k = 0; k < 5000 && !r.profile_ready(); ++k) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    r.poll_analysis();
  }
  CHECK(r.profile_ready() && !r.analyzing(), "spectral: background analysis finishes and profile is adopted");
  CHECK(std::filesystem::exists(path, ec), "spectral: profile was persisted to disk");

  // Fresh reducer loads the profile from disk. First enable fades in; then white noise must be attenuated.
  SpectralNoiseReducer s;
  CHECK(s.set_profile_path(path.string()), "spectral: saved profile reloads");
  double in_e = 0.0, out_e = 0.0;
  int measured = 0;
  for (int k = 0; k < 30; ++k) {
    for (float &v : block) v = rng_noise(rng) * 0.08f;
    orig = block;
    s.process(block.data(), block.size(), true, 1.5f, 0.12f);
    if (s.active() && k >= 5) {
      for (int i = 0; i < 960; ++i) { in_e += orig[i] * orig[i]; out_e += block[i] * block[i]; }
      measured++;
    }
  }
  const double ratio = std::sqrt(out_e / (in_e + 1.0e-30));
  std::printf("spectral white-noise RMS ratio: %.4f over %d blocks, mean gain %.2f (%.1f dB)\n", ratio, measured,
              s.mean_gain(), 20.0 * std::log10(std::max(s.mean_gain(), 1.0e-4)));
  CHECK(measured > 20 && s.active(), "spectral: reaches steady active processing");
  CHECK(ratio < 0.5, "spectral: sampled profile suppresses stationary white noise by >6 dB");
  CHECK(ratio > 0.005, "spectral: residual floor is audible (not hard zero)");

  // Turning it off fades over two hops and returns to the exact dry branch.
  for (int k = 0; k < 3; ++k) {
    for (float &v : block) v = rng_noise(rng) * 0.02f;
    s.process(block.data(), block.size(), false, 1.5f, 0.12f);
  }
  CHECK(!s.active(), "spectral: fades out and leaves active state");
  for (float &v : block) v = rng_noise(rng) * 0.02f;
  orig = block;
  s.process(block.data(), block.size(), false, 1.5f, 0.12f);
  CHECK(std::memcmp(block.data(), orig.data(), block.size() * sizeof(float)) == 0, "spectral: off is bit-exact again");

  // WOLA latency/alignment: with floor_gain=1 the STFT is an identity, so steady output must be input delayed 480 frames.
  SpectralNoiseReducer t;
  CHECK(t.set_profile_path(path.string()), "spectral alignment: profile load");
  std::vector<float> allin, allout;
  for (int k = 0; k < 8; ++k) {
    for (float &v : block) v = rng_noise(rng) * 0.05f;
    allin.insert(allin.end(), block.begin(), block.end());
    t.process(block.data(), block.size(), true, 1.5f, 1.0f);
    allout.insert(allout.end(), block.begin(), block.end());
  }
  double err = 0.0, en = 0.0;
  for (int i = 0; i < 4 * 960; ++i) {
    const double want = allin[480 + i];
    const double got = allout[960 + i];
    err += (got - want) * (got - want);
    en += want * want;
  }
  std::printf("spectral WOLA identity alignment error: %.3g of signal\n", std::sqrt(err / (en + 1e-30)));
  CHECK(std::sqrt(err / (en + 1e-30)) < 2.0e-3, "spectral: sqrt-Hann WOLA reconstructs a 480-frame delayed copy");
  std::filesystem::remove(path, ec);
}
static void test_ai_noise_source() {
  const std::filesystem::path dir = std::filesystem::temp_directory_path();
  const std::filesystem::path prof = dir / "playrx-ai-noise-selftest-profile.bin";
  const std::filesystem::path src = dir / "playrx-ai-noise-selftest-source.bin";
  const std::filesystem::path manualCopy = dir / "playrx-ai-noise-selftest-manual.bin";
  std::error_code ec;
  for (const auto &p : {prof, src, manualCopy}) std::filesystem::remove(p, ec);
  constexpr std::uint64_t kFirstBytes = 36 + 513 * 4;  // header + one averaged 513-bin PSD
  constexpr std::uint64_t kRecordBytes = 513 * 4;
  std::uint32_t rng = 0xa1b2c3d4u;
  std::vector<float> window(48000), block(960), orig(960);
  auto fill_window = [&]() { for (float &v : window) v = static_cast<float>(rng_noise(rng) * 0.08); };
  auto fill_block = [&]() { for (float &v : block) v = static_cast<float>(rng_noise(rng) * 0.08); };

  {
    SpectralNoiseReducer a;
    CHECK(!a.set_ai_profile_paths(prof.string(), src.string()), "AI source: no files means no AI profile");
    CHECK(!a.ai_profile_ready(), "AI source: starts not ready");
    a.set_ai_recording(true, 500u * 1024u * 1024u);
    fill_window();
    a.observe_ai_noise(window.data(), window.size());
    CHECK(a.ai_profile_ready(), "AI source: one complete AudioSep noise window builds an independent profile");
    CHECK(a.ai_source_records() == 1 && a.ai_source_bytes() == kFirstBytes, "AI source: feature record persisted");
    CHECK(std::filesystem::exists(src, ec) && std::filesystem::exists(prof, ec), "AI source: source and profile exist");
    CHECK(!a.profile_ready(), "AI source: manual source is still untouched / not ready");

    double in_e = 0.0, out_e = 0.0;
    int measured = 0;
    for (int k = 0; k < 30; ++k) {
      fill_block();
      orig = block;
      a.process(block.data(), block.size(), false, 1.5f, 0.12f, true);
      if (a.active() && k >= 5) {
        for (int i = 0; i < 960; ++i) { in_e += orig[i] * orig[i]; out_e += block[i] * block[i]; }
        ++measured;
      }
    }
    const double ratio = std::sqrt(out_e / (in_e + 1.0e-30));
    std::printf("AI profile-only white-noise RMS ratio: %.4f over %d blocks\n", ratio, measured);
    CHECK(measured > 20 && a.active(), "AI profile: independent switch reaches steady active processing");
    CHECK(ratio < 0.5, "AI profile: independent source suppresses matching stationary noise by >6 dB");
    CHECK(ratio > 0.005, "AI profile: residual floor remains audible");

    std::vector<float> silence(48000, 0.0f);
    a.observe_ai_noise(silence.data(), silence.size());
    CHECK(a.ai_source_records() == 1 && a.ai_source_bytes() == kFirstBytes, "AI source: digital silence is not learned");
    a.set_ai_recording(true, static_cast<std::uint32_t>(kFirstBytes + 1000));
    fill_window();
    a.observe_ai_noise(window.data(), window.size());
    CHECK(a.ai_source_full(), "AI source: a custom-byte cap is enforced before the next record");
    CHECK(a.ai_source_records() == 1 && a.ai_source_bytes() == kFirstBytes, "AI source: full cap stops recording without overwrite");
    a.set_ai_recording(true, 500u * 1024u * 1024u);
    CHECK(!a.ai_source_full(), "AI source: raising the cap clears the full latch");
    fill_window();
    a.observe_ai_noise(window.data(), window.size());
    CHECK(a.ai_source_records() == 2 && a.ai_source_bytes() == kFirstBytes + kRecordBytes, "AI source: recording resumes after raising cap");
  }

  {
    CHECK(std::filesystem::copy_file(prof, manualCopy, std::filesystem::copy_options::overwrite_existing, ec),
          "AI source: copy profile for a both-sources test");
    SpectralNoiseReducer b;
    CHECK(b.set_profile_path(manualCopy.string()), "AI source: manual profile can be loaded independently");
    CHECK(b.set_ai_profile_paths(prof.string(), src.string()), "AI source: saved profile/source reload");
    CHECK(b.profile_ready() && b.ai_profile_ready(), "dual profiles: both manual and AI sources ready at once");
    CHECK(b.ai_source_records() == 2 && b.ai_source_bytes() == kFirstBytes + kRecordBytes, "AI source: record count/bytes restored");
    for (int k = 0; k < 20; ++k) {
      fill_block();
      b.process(block.data(), block.size(), true, 1.5f, 0.12f, true);
    }
    CHECK(b.active(), "dual profiles: both switches on use the combined max profile without failing");
    CHECK(b.clear_ai_source(), "AI source: clear succeeds");
    CHECK(!b.ai_profile_ready() && b.ai_source_records() == 0 && b.ai_source_bytes() == 0, "AI source: clear resets profile/counters");
    CHECK(!std::filesystem::exists(src, ec) && !std::filesystem::exists(prof, ec), "AI source: clear removes AI files");
    CHECK(b.profile_ready() && std::filesystem::exists(manualCopy, ec), "AI source: clear leaves the manual profile intact");
    b.set_ai_recording(true, 500u * 1024u * 1024u);
    fill_window();
    b.observe_ai_noise(window.data(), window.size());
    CHECK(b.ai_profile_ready() && b.ai_source_records() == 1 && b.ai_source_bytes() == kFirstBytes, "AI source: rebuild starts from an empty source");
  }
  for (const auto &p : {prof, src, manualCopy}) std::filesystem::remove(p, ec);
}
// Synthetic composite baseband at 20 MS/s: video-looking tones + an FM sound subcarrier at fc (6.0 or 6.5 MHz).
// Audio = 0.8*sin(2*pi*1k*t) + 0.2*sin(2*pi*3k*t); 50 kHz peak deviation maps full scale to 1.0.
static std::vector<float> make_baseband(double fc, double seconds) {
  const double fs = AudioDemod::kInputRate;
  const size_t n = static_cast<size_t>(seconds * fs + 0.5);
  std::vector<float> x(n);
  const double a1 = 0.8, a2 = 0.2, f1 = 1000.0, f2 = 3000.0, dev = 50000.0;
  for (size_t i = 0; i < n; i++) {
    const double t = static_cast<double>(i) / fs;
    // Phase is in radians: for a peak frequency deviation of dev*a Hz the phase of the subcarrier has to move by
    // 2*pi*dev*a*integral(audio) radians.
    const double phase = 2.0 * M_PI * fc * t
                         + 2.0 * M_PI * dev * a1 * (1.0 - std::cos(2.0 * M_PI * f1 * t)) / (2.0 * M_PI * f1)
                         + 2.0 * M_PI * dev * a2 * (1.0 - std::cos(2.0 * M_PI * f2 * t)) / (2.0 * M_PI * f2);
    // 1.2/2.5 MHz stand in for composite video energy outside the audio band; the subcarrier amplitude is
    // deliberately modest, as on a real VTX (audio is a small fraction of the FM baseband).
    x[i] = static_cast<float>(0.55 * std::sin(2.0 * M_PI * 1.2e6 * t)
                              + 0.15 * std::sin(2.0 * M_PI * 2.5e6 * t)
                              + 0.12 * std::cos(phase));
  }
  return x;
}

static std::vector<float> decode(const std::vector<float> &x, double carrier) {
  AudioDemod demod(carrier);
  std::vector<float> out, all;
  out.reserve(64);
  all.reserve(static_cast<size_t>(x.size() / 416) + 100);
  for (size_t off = 0; off < x.size(); off += 8192) {
    const size_t n = std::min<size_t>(8192, x.size() - off);
    demod.process(x.data() + off, n, out);
    all.insert(all.end(), out.begin(), out.end());
  }
  return all;
}

static void test_demod() {
  const double seconds = 0.5;
  for (double fc : {6500000.0, 6000000.0}) {
    const std::vector<float> x = make_baseband(fc, seconds);
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<float> y = decode(x, fc);
    const double proc = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("audio demod %.1f MHz: %.0f input samples -> %zu PCM frames in %.3f s (%.2fx real time)\n", fc / 1e6,
                static_cast<double>(x.size()), y.size(), proc, seconds / proc);
    CHECK(std::llabs(static_cast<long long>(y.size()) - 24000) < 100, "demod output length ~48 kHz * duration");
    CHECK(y.size() > 18000, "enough decoded frames for tone check");
    if (y.size() < 16800) continue;
    const double a1 = tone_amplitude(y, 4800, 12000, 1000.0);
    const double a3 = tone_amplitude(y, 4800, 12000, 3000.0);
    std::printf("  decoded amplitudes: 1 kHz %.4f (expect 0.8), 3 kHz %.4f (expect 0.2)\n", a1, a3);
    { double sx=0, sd=0; float prev=0; for (size_t i=4800;i<16800;i++){ double x=y[i]; sx+=x*x; double d=x-prev; sd+=d*d; prev=(float)x;} std::printf("  decoded features in steady window: rms=%.1f dBFS hf_ratio=%.3f\n",10*log10(sx/12000+1e-20),sd/(2*sx+1e-12)); }
    CHECK(std::fabs(a1 - 0.8) < 0.06, "demod recovers 1 kHz audio amplitude");
    CHECK(std::fabs(a3 - 0.2) < 0.04, "demod recovers 3 kHz audio amplitude");
    double maxabs = 0;
    for (size_t i = 4800; i < y.size(); i++) maxabs = std::max(maxabs, static_cast<double>(std::fabs(y[i])));
    CHECK(maxabs < 1.2, "decoded audio is bounded");

    const std::vector<float> wrong = decode(x, fc == 6500000.0 ? 6000000.0 : 6500000.0);
    CHECK(wrong.size() > 18000, "wrong-carrier decode has enough frames");
    if (wrong.size() >= 16800) {
      const double aw = tone_amplitude(wrong, 4800, 12000, 1000.0);
      std::printf("  other carrier 1 kHz leakage: %.5f\n", aw);
      CHECK(aw < 0.02, "other 6.0/6.5 MHz carrier is rejected");
    }
  }
}

static void test_pipeline() {
  const double fs = AudioDemod::kInputRate;
  const double seconds = 2.5;
  const double fc = 6500000.0;
  std::printf("pipeline: generating %.1f s of synthetic composite baseband...\n", seconds);
  const std::vector<float> x = make_baseband(fc, seconds);

  AudioPipeline p;
  p.set_thread_name("test audio");
  AudioConfig cfg;
  cfg.carrier_hz = 6500000;
  cfg.volume = 70;
  cfg.silent_output = true;  // never open/speaker a sound device in this test
  p.configure(true, cfg);
  AudioStats s = p.stats();
  CHECK(s.enabled && s.running, "pipeline enabled/worker started");
  CHECK(s.backend == "silent", "pipeline test uses paced silent sink");
  CHECK(s.target_ms == 40.0, "pipeline target is 40 ms");
  const std::filesystem::path rec_path = std::filesystem::temp_directory_path() / "playrx-pipeline-audio-recording.wav";
  std::error_code rec_ec;
  std::filesystem::remove(rec_path, rec_ec);
  CHECK(p.start_audio_recording(rec_path.string()), "pipeline: independent audio recording starts before feed");

  std::atomic<bool> stop_prod{false};
  std::atomic<size_t> produced{0};
  const double start_time = now_s();
  std::thread producer([&] {
    const size_t chunk = 8192;
    for (size_t off = 0; off < x.size() && !stop_prod.load(); off += chunk) {
      const double due = start_time + static_cast<double>(off) / fs;
      for (;;) {
        const double wait = due - now_s();
        if (wait <= 0) break;
        std::this_thread::sleep_for(std::chrono::microseconds(static_cast<long long>(std::min(2000.0, wait * 1e6))));
      }
      const size_t n = std::min<size_t>(chunk, x.size() - off);
      p.tap(x.data() + off, n, due, fs, off == 0);
      produced += n;
    }
  });

  double pcm_min = 1e9, pcm_max = 0, tap_max = 0, audio_age_seen = 0.0;
  bool saw_play = false, saw_streaming = false;
  const auto poll_end = start_time + seconds + 0.35;
  while (now_s() < poll_end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    s = p.stats();
    if (s.playing) saw_play = true;
    if (s.last_input_age_ms >= 0 && s.last_input_age_ms < 2000) saw_streaming = true;
    pcm_max = std::max(pcm_max, s.pcm_ms);
    tap_max = std::max(tap_max, s.tap_ms);
    if (s.playing) pcm_min = std::min(pcm_min, s.pcm_ms);
    if (s.playing && s.audio_age_ms > 0) audio_age_seen = std::max(audio_age_seen, s.audio_age_ms);
  }
  producer.join();
  p.stop_audio_recording();
  for (int k = 0; k < 4000 && p.stats().audio_record_busy; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  s = p.stats();
  std::printf("pipeline audio recording: %llu frames, dropped %llu, error '%s', file '%s'\n",
              static_cast<unsigned long long>(s.audio_record_frames), static_cast<unsigned long long>(s.audio_record_dropped),
              s.audio_record_error.c_str(), s.audio_record_path.c_str());
  CHECK(s.audio_record_frames > 80000 && s.audio_record_dropped == 0, "pipeline: processed audio was recorded without drops");
  CHECK(!s.audio_record_active && !s.audio_record_busy && s.audio_record_error.empty(), "pipeline: audio recording finalised cleanly");
  CHECK(s.audio_record_path == rec_path.string() && std::filesystem::exists(rec_path, rec_ec), "pipeline: recording WAV exists");
  std::filesystem::remove(rec_path, rec_ec);
  std::printf("pipeline: input %llu samples in %llu chunks, blocks %llu, PCM %llu wrote / %llu played\n",
              static_cast<unsigned long long>(s.input_samples), static_cast<unsigned long long>(s.input_chunks),
              static_cast<unsigned long long>(s.blocks), static_cast<unsigned long long>(s.pcm_frames),
              static_cast<unsigned long long>(s.pcm_frames_played));
  std::printf("pipeline: tap_ms max %.2f, PCM ms %.2f..%.2f (peak %.2f), target %.0f, underruns %llu, reanchors %llu, drops tap %llu pcm %llu, load %.0f%%\n",
              tap_max, pcm_min, pcm_max, s.pcm_peak_ms, s.target_ms,
              static_cast<unsigned long long>(s.underruns), static_cast<unsigned long long>(s.reanchors),
              static_cast<unsigned long long>(s.tap_drops), static_cast<unsigned long long>(s.pcm_drops), s.load * 100);
  std::printf("pipeline: backend %s, playing %d, audio age %.1f ms, last input age %.1f ms, ratio %.1f ppm\n",
              s.backend.c_str(), s.playing, s.audio_age_ms, s.last_input_age_ms, s.ratio_ppm);
  std::printf("pipeline: post_state=%s gain=%.3f rms=%.1f hf=%.3f pulses=%llu ai_state=%s fallbacks=%llu\n", s.post_state.c_str(), s.post_gain, s.post_rms_db, s.post_hf_ratio, (unsigned long long)s.pulses_suppressed, s.ai_state.c_str(), (unsigned long long)s.ai_fallbacks);
  CHECK(s.post_state == "normal", "pipeline: clean synthetic audio opens the post gate to NORMAL");
  CHECK(s.post_gain > 0.99, "pipeline: gate gain settles open");
  CHECK(s.ai_state == "off", "pipeline: optional AI stays off by default");
  CHECK(saw_play, "pipeline output started playing after prefill");
  CHECK(saw_streaming, "pipeline reported streaming while fed");
  CHECK(s.input_samples == produced.load(), "all fed baseband got into the tap ring");
  CHECK(s.input_chunks > 1000, "baseband arrived in many chunks");
  CHECK(s.blocks > 80, "audio worker produced 20 ms blocks");
  CHECK(s.pcm_frames > 80000 && s.pcm_frames < 170000, "PCM output rate is about 48 kHz over 2.5 s");
  CHECK(s.underruns <= 2, "no sustained underruns");
  CHECK(s.reanchors <= 4, "no repeated drift re-anchors");
  CHECK(s.tap_drops == 0 && s.pcm_drops == 0, "no ring overflow during steady feeding");
  CHECK(pcm_max < 150.0 && pcm_min > 1.0, "PCM watermark stays in a healthy range");
  CHECK(tap_max < 100.0, "baseband queue does not grow unboundedly");
  CHECK(s.load > 0.0 && s.load < 1.0, "audio worker load is measurable and below a core");
  CHECK(audio_age_seen > 0.0 && audio_age_seen < 200.0, "audio age is a sensible number of ms");
  const std::string json = p.status_json(10.0, 123, 45);
  CHECK(json.find("\"av_offset_ms\":") != std::string::npos && json.find("\"underruns\":") != std::string::npos,
        "status JSON has offset and underrun counters");
  CHECK(json.find("\"video_dropped\":123") != std::string::npos, "status JSON carries video counters");

  // Disable: both threads must stop, tap becomes a no-op and no counters move.
  const uint64_t before = p.stats().input_samples;
  p.configure(false, cfg);
  s = p.stats();
  CHECK(!s.enabled && !s.running && !s.playing, "pipeline stops cleanly");
  std::vector<float> tiny(4096, 0.f);
  p.tap(tiny.data(), tiny.size(), now_s(), fs, true);
  CHECK(p.stats().input_samples == before, "tap is a no-op after disable");
  p.configure(true, cfg);
  CHECK(p.stats().running, "pipeline can be re-enabled");
  p.shutdown();
  CHECK(!p.stats().running, "shutdown stops pipeline");
}

int main() {
  test_baseband_ring();
  test_pcm_ring_and_output();
  test_drift_controller();
  test_drift_resampler();
  test_drift_closed_loop();
  test_post();
  test_rnnoise_and_ai();
  test_audio_recorder();
  test_residual_enhancer();
  test_spectral();
  test_ai_noise_source();
  test_demod();
  test_pipeline();
  std::printf("\n%s: %d checks, %d failed\n", g_failed ? "FAILED" : "PASS", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
