#include "audio_audiosep.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using NativeSocket = SOCKET;
static constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;
static void close_native(NativeSocket s) { closesocket(s); }
static void shake_net() {
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA d{};
    WSAStartup(MAKEWORD(2, 2), &d);
  });
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using NativeSocket = int;
static constexpr NativeSocket kInvalidSocket = -1;
static void close_native(NativeSocket s) { ::close(s); }
static void shake_net() {}
#endif

namespace arx::audio {
namespace {
constexpr const char kMagic[4] = {'A', 'S', 'E', 'P'};
constexpr std::uint32_t kProtocolVersion = 1;

void set_socket_timeout(NativeSocket s, int opt, int milliseconds) {
#ifdef _WIN32
  DWORD ms = static_cast<DWORD>(milliseconds);
  setsockopt(s, SOL_SOCKET, opt, reinterpret_cast<const char *>(&ms), sizeof(ms));
#else
  timeval tv{};
  tv.tv_sec = milliseconds / 1000;
  tv.tv_usec = (milliseconds % 1000) * 1000;
  setsockopt(s, SOL_SOCKET, opt, &tv, sizeof(tv));
#endif
}

}  // namespace

AudioSepStage::AudioSepStage(std::uint32_t rate, std::uint16_t port) : _rate(rate), _port(port) {
  _window = std::max<std::uint32_t>(960, _rate * kWindowSeconds);
  _hop = std::max<std::uint32_t>(480, _window / 2);
  // Keep hop a multiple of the 960-frame pipeline block so output can be popped block-aligned.
  _hop = (_hop / 960) * 960;
  if (_hop == 0) _hop = _window;
  _window_fn.resize(_window);
  for (std::uint32_t i = 0; i < _window; ++i) {
    if (_window > 1)
      _window_fn[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * i / (_window - 1)));
  }
  _acc.assign(_window, 0.0f);
  _wsum.assign(_window, 0.0f);
  _incoming.reserve(static_cast<std::size_t>(_window) * 3);
  _hist_ms.reserve(128);
  shake_net();
  _thread = std::thread([this] { run(); });
}

AudioSepStage::~AudioSepStage() {
  _quit.store(true, std::memory_order_release);
  _cv.notify_all();
  const std::intptr_t s = _sock.load(std::memory_order_acquire);
  if (s >= 0) {
#ifdef _WIN32
    ::shutdown(static_cast<NativeSocket>(s), SD_BOTH);
#else
    ::shutdown(static_cast<NativeSocket>(s), SHUT_RDWR);
#endif
  }
  if (_thread.joinable()) _thread.join();
  close_service();
}

void AudioSepStage::set_error(const std::string &e) {
  std::lock_guard<std::mutex> lk(_err_mu);
  _error = e;
}

void AudioSepStage::drop_locked(bool reset_wanted) {
  ++_generation;
  _incoming.clear();
  _outgoing.clear();
  std::fill(_acc.begin(), _acc.end(), 0.0f);
  std::fill(_wsum.begin(), _wsum.end(), 0.0f);
  _in_total = 0;
  _source_out_total = 0;
  _has_output.store(0, std::memory_order_relaxed);
  _latency_ms.store(0.0, std::memory_order_relaxed);
  _last_ms.store(0.0, std::memory_order_relaxed);
  if (reset_wanted) _wanted = false;
}

void AudioSepStage::close_service() {
  const std::intptr_t s = _sock.exchange(-1, std::memory_order_acq_rel);
  if (s >= 0) close_native(static_cast<NativeSocket>(s));
  _available.store(false, std::memory_order_release);
  _has_output.store(0, std::memory_order_relaxed);
}

void AudioSepStage::on_discontinuity() {
  std::lock_guard<std::mutex> lk(_mu);
  if (!_feeding || !_wanted) return;  // audio thread only
  drop_locked(false);
  _state.store(Warming, std::memory_order_relaxed);
}

bool AudioSepStage::process(float *pcm, std::uint32_t frames, bool want, float strength) {
  if (!pcm || frames == 0) return false;
  if (!want) {
    if (_feeding || _state.load(std::memory_order_relaxed) != Off) {
      {
        std::lock_guard<std::mutex> lk(_mu);
        _wanted = false;
        drop_locked(true);
      }
      _cv.notify_all();
      _feeding = false;
      _was_available = false;
    }
    _state.store(Off, std::memory_order_relaxed);
    return false;
  }

  if (!_available.load(std::memory_order_acquire)) {
    {
      std::lock_guard<std::mutex> lk(_mu);
      if (!_wanted) {
        _wanted = true;
        _cv.notify_one();
      }
      if (_feeding || _was_available) {
        drop_locked(false);  // connection was lost: old delayed samples are invalid
      }
    }
    _feeding = false;
    _was_available = false;
    _state.store(Waiting, std::memory_order_relaxed);
    return false;
  }

  bool got = false;
  bool had_output = false;
  bool kick = false;
  {
    std::lock_guard<std::mutex> lk(_mu);
    if (!_wanted) {
      _wanted = true;
      _cv.notify_one();
    }
    if (!_feeding || !_was_available) {
      drop_locked(false);
      _feeding = true;
      _was_available = true;
    }
    _strength.store(strength, std::memory_order_relaxed);
    _incoming.insert(_incoming.end(), pcm, pcm + frames);
    _in_total += frames;
    kick = _incoming.size() >= _window;
    had_output = _has_output.load(std::memory_order_relaxed) != 0;
    if (_outgoing.size() >= frames) {
#ifdef _WIN32
      for (std::uint32_t i = 0; i < frames; ++i) {
        pcm[i] = _outgoing.front();
        _outgoing.pop_front();
      }
#else
      for (std::uint32_t i = 0; i < frames; ++i) {
        pcm[i] = _outgoing.front();
        _outgoing.pop_front();
      }
#endif
      _source_out_total += frames;
      _has_output.store(1, std::memory_order_relaxed);
      got = true;
    }
    const std::uint64_t queued = _in_total > _source_out_total ? _in_total - _source_out_total : 0;
    _latency_ms.store(static_cast<double>(queued) * 1000.0 / _rate, std::memory_order_relaxed);
    _state.store(got || had_output ? Active : Warming, std::memory_order_relaxed);
  }
  if (!got) {
    std::fill(pcm, pcm + frames, 0.0f);
    if (had_output) _fallbacks.fetch_add(1, std::memory_order_relaxed);
  }
  if (kick || got) _cv.notify_one();
  return true;
}

AudioSepMetrics AudioSepStage::metrics() const {
  AudioSepMetrics m;
  const int s = _state.load(std::memory_order_relaxed);
  switch (s) {
    case Waiting: m.state = "waiting"; break;
    case Warming: m.state = "warming"; break;
    case Active: m.state = "active"; break;
    case Error: m.state = "error"; break;
    default: m.state = "off"; break;
  }
  m.available = _available.load(std::memory_order_relaxed);
  m.latency_ms = _latency_ms.load(std::memory_order_relaxed);
  m.last_ms = _last_ms.load(std::memory_order_relaxed);
  m.p99_ms = _p99_ms.load(std::memory_order_relaxed);
  m.calls = _calls.load(std::memory_order_relaxed);
  m.fallbacks = _fallbacks.load(std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lk(_err_mu);
    m.error = _error;
  }
  return m;
}

bool AudioSepStage::recv_all(void *buf, std::size_t n) {
  auto *p = static_cast<char *>(buf);
  std::size_t off = 0;
  const NativeSocket s = static_cast<NativeSocket>(_sock.load(std::memory_order_acquire));
  if (s == kInvalidSocket) return false;
  while (off < n) {
#ifdef _WIN32
    const int r = ::recv(s, p + off, static_cast<int>(n - off), 0);
#else
    const ssize_t r = ::recv(s, p + off, n - off, 0);
#endif
    if (r <= 0) return false;
    off += static_cast<std::size_t>(r);
  }
  return true;
}

bool AudioSepStage::send_all(const void *buf, std::size_t n) {
  const auto *p = static_cast<const char *>(buf);
  std::size_t off = 0;
  const NativeSocket s = static_cast<NativeSocket>(_sock.load(std::memory_order_acquire));
  if (s == kInvalidSocket) return false;
  while (off < n) {
#ifdef _WIN32
    const int r = ::send(s, p + off, static_cast<int>(std::min<std::size_t>(n - off, 1u << 20)), 0);
#else
    const ssize_t r = ::send(s, p + off, std::min<std::size_t>(n - off, 1u << 20), 0);
#endif
    if (r <= 0) return false;
    off += static_cast<std::size_t>(r);
  }
  return true;
}

bool AudioSepStage::connect_service() {
  NativeSocket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kInvalidSocket) {
    set_error("AudioSep GPU service: socket() failed");
    return false;
  }
  _sock.store(static_cast<std::intptr_t>(s), std::memory_order_release);
  set_socket_timeout(s, SO_RCVTIMEO, 8000);
  set_socket_timeout(s, SO_SNDTIMEO, 4000);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(_port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0) {
    close_service();
    set_error("AudioSep GPU service is starting or unavailable (127.0.0.1:" + std::to_string(_port) + ")");
    return false;
  }
#ifdef _WIN32
  BOOL one = TRUE;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&one), sizeof(one));
#else
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#endif
  char hello[8]{};
  if (!recv_all(hello, sizeof(hello)) || std::memcmp(hello, kMagic, 4) != 0) {
    close_service();
    set_error("AudioSep GPU service handshake failed");
    return false;
  }
  std::uint32_t ver = 0;
  std::memcpy(&ver, hello + 4, sizeof(ver));
  if (ver != kProtocolVersion) {
    close_service();
    set_error("AudioSep GPU service protocol mismatch (need v1)");
    return false;
  }
  _available.store(true, std::memory_order_release);
  _has_output.store(0, std::memory_order_relaxed);
  set_error("");
  return true;
}

void AudioSepStage::run() {
  for (;;) {
    if (_quit.load(std::memory_order_acquire)) break;
    {
      std::unique_lock<std::mutex> lk(_mu);
      _cv.wait(lk, [this] { return _quit.load(std::memory_order_relaxed) || _wanted || !_available.load(); });
      if (_quit.load()) break;
      if (!_wanted) continue;
    }
    if (!_available.load(std::memory_order_acquire)) {
      if (!connect_service()) {
        _state.store(Waiting, std::memory_order_relaxed);
        std::unique_lock<std::mutex> lk(_mu);
        _cv.wait_for(lk, std::chrono::milliseconds(500),
                     [this] { return _quit.load(std::memory_order_relaxed) || !_wanted; });
        continue;
      }
      // New connection: discard anything that may still belong to the old stream.
      {
        std::lock_guard<std::mutex> lk(_mu);
        ++_generation;
        _incoming.clear();
        _outgoing.clear();
        std::fill(_acc.begin(), _acc.end(), 0.0f);
        std::fill(_wsum.begin(), _wsum.end(), 0.0f);
        _in_total = 0;
        _source_out_total = 0;
        _has_output.store(0, std::memory_order_relaxed);
        _latency_ms.store(0.0, std::memory_order_relaxed);
      }
      continue;
    }

    std::vector<float> window;
    std::uint64_t gen = 0;
    {
      std::unique_lock<std::mutex> lk(_mu);
      _cv.wait(lk, [this] {
        return _quit.load(std::memory_order_relaxed) || !_wanted || !_available.load(std::memory_order_relaxed) ||
               _incoming.size() >= _window;
      });
      if (_quit.load()) break;
      if (!_wanted) continue;
      if (!_available.load(std::memory_order_relaxed)) continue;
      window.assign(_incoming.begin(), _incoming.begin() + _window);
      gen = _generation;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const std::uint32_t n = _window;
    std::vector<float> y(n);
    bool ok = send_all(&n, sizeof(n)) && send_all(window.data(), static_cast<std::size_t>(n) * sizeof(float));
    std::uint32_t rn = 0;
    if (ok) ok = recv_all(&rn, sizeof(rn)) && rn == n && recv_all(y.data(), static_cast<std::size_t>(n) * sizeof(float));
    if (!ok) {
      close_service();
      _state.store(Waiting, std::memory_order_relaxed);
      set_error("AudioSep GPU connection lost; waiting to reconnect");
      continue;
    }
    const double took_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    _last_ms.store(took_ms, std::memory_order_relaxed);
    _calls.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard<std::mutex> lk(_mu);
      _hist_ms.push_back(took_ms);
      if (_hist_ms.size() > 128) _hist_ms.erase(_hist_ms.begin());
      std::vector<double> sorted = _hist_ms;
      std::sort(sorted.begin(), sorted.end());
      const double p99 = sorted[std::min(sorted.size() - 1, static_cast<std::size_t>(sorted.size() * 0.99))];
      _p99_ms.store(p99, std::memory_order_relaxed);
    }

    bool active_gen = false;
    {
      std::lock_guard<std::mutex> lk(_mu);
      active_gen = gen == _generation && _wanted && _available.load();
    }
    if (!active_gen) continue;

    const float strength = _strength.load(std::memory_order_relaxed);
    bool accepted = false;
    {
      std::lock_guard<std::mutex> lk(_mu);
      if (gen != _generation || !_wanted) continue;
      // Add this window's noise estimate, weighted by a Hann window. The first hop is now complete because all
      // windows which can cover it have been evaluated; emit it and slide by hop.
      for (std::uint32_t i = 0; i < _window; ++i) {
        _acc[i] += y[i] * _window_fn[i];
        _wsum[i] += _window_fn[i];
      }
      for (std::uint32_t i = 0; i < _hop; ++i) {
        const float w = _wsum[i];
        const float est = w > 1.0e-8f ? _acc[i] / w : 0.0f;
        float clean = window[i] - strength * est;
        if (!std::isfinite(clean)) clean = 0.0f;
        clean = std::max(-4.0f, std::min(4.0f, clean));
        _outgoing.push_back(clean);
      }
      const std::uint32_t left = _window - _hop;
      std::memmove(_acc.data(), _acc.data() + _hop, static_cast<std::size_t>(left) * sizeof(float));
      std::memmove(_wsum.data(), _wsum.data() + _hop, static_cast<std::size_t>(left) * sizeof(float));
      std::fill(_acc.begin() + left, _acc.end(), 0.0f);
      std::fill(_wsum.begin() + left, _wsum.end(), 0.0f);
      _incoming.erase(_incoming.begin(), _incoming.begin() + _hop);
      accepted = true;
    }
    // Publish only after the cleaned output is queued and outside _mu. The observer runs on this stage thread
    // and never blocks the audio worker.
    if (accepted && _noise_cb) _noise_cb(y.data(), n);
  }
  close_service();
}

}  // namespace arx::audio
