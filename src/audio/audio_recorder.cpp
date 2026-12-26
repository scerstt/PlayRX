#include "audio_recorder.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace arx::audio {
namespace {

void put_u16(std::uint8_t *p, std::uint16_t v) {
  p[0] = static_cast<std::uint8_t>(v & 0xffu);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
}
void put_u32(std::uint8_t *p, std::uint32_t v) {
  p[0] = static_cast<std::uint8_t>(v & 0xffu);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
  p[2] = static_cast<std::uint8_t>((v >> 16) & 0xffu);
  p[3] = static_cast<std::uint8_t>((v >> 24) & 0xffu);
}

void make_wav_header(std::uint8_t *h, std::uint32_t rate, std::uint32_t data_bytes) {
  std::memset(h, 0, 44);
  std::memcpy(h, "RIFF", 4);
  put_u32(h + 4, 36u + data_bytes);
  std::memcpy(h + 8, "WAVE", 4);
  std::memcpy(h + 12, "fmt ", 4);
  put_u32(h + 16, 16);                         // PCM fmt chunk length
  put_u16(h + 20, 1);                          // PCM
  put_u16(h + 22, 1);                          // mono
  put_u32(h + 24, rate);
  put_u32(h + 28, rate * 2u);                  // byte rate: 16-bit mono
  put_u16(h + 32, 2);                          // block align
  put_u16(h + 34, 16);                         // bits per sample
  std::memcpy(h + 36, "data", 4);
  put_u32(h + 40, data_bytes);
}

}  // namespace

AudioRecorder::AudioRecorder() {
  _pending.reserve(kMaxPendingFrames);
  _thread = std::thread([this] { run(); });
}

AudioRecorder::~AudioRecorder() { shutdown(); }

void AudioRecorder::set_error(const std::string &error) {
  std::lock_guard<std::mutex> lk(_mu);
  _error = error;
  _accepting.store(false, std::memory_order_release);
}

bool AudioRecorder::start(const std::string &path, std::uint32_t sample_rate) {
  if (path.empty() || sample_rate < 8000 || sample_rate > 192000) return false;
  std::lock_guard<std::mutex> lk(_mu);
  if (_quit || _busy.load(std::memory_order_acquire)) return false;
  _path = path;
  _rate = sample_rate;
  _error.clear();
  _pending.clear();
  _frames_written.store(0, std::memory_order_relaxed);
  _frames_dropped.store(0, std::memory_order_relaxed);
  _busy.store(true, std::memory_order_release);
  _accepting.store(true, std::memory_order_release);
  _cv.notify_all();
  return true;
}

void AudioRecorder::stop() {
  {
    std::lock_guard<std::mutex> lk(_mu);
    _accepting.store(false, std::memory_order_release);
  }
  _cv.notify_all();
}

void AudioRecorder::process(const float *pcm, std::uint32_t frames) {
  if (!pcm || frames == 0 || !_accepting.load(std::memory_order_acquire)) return;
  std::lock_guard<std::mutex> lk(_mu);
  if (!_accepting.load(std::memory_order_relaxed)) return;
  if (_pending.size() + frames > kMaxPendingFrames) {
    _frames_dropped.fetch_add(frames, std::memory_order_relaxed);
    return;
  }
  _pending.insert(_pending.end(), pcm, pcm + frames);
  _cv.notify_one();
}

void AudioRecorder::shutdown() {
  {
    std::lock_guard<std::mutex> lk(_mu);
    _quit = true;
    _accepting.store(false, std::memory_order_release);
  }
  _cv.notify_all();
  if (_thread.joinable()) _thread.join();
}

std::string AudioRecorder::output_path() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _path;
}

std::string AudioRecorder::error() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _error;
}

void AudioRecorder::run() {
  std::vector<float> local;
  std::vector<std::int16_t> pcm16;
  local.reserve(kMaxPendingFrames);
  pcm16.reserve(kMaxPendingFrames);
  std::ofstream file;
  std::string path;
  std::uint32_t rate = 48000;
  std::uint64_t frames = 0;
  bool session = false;
  bool failed = false;

  for (;;) {
    if (!session) {
      std::unique_lock<std::mutex> lk(_mu);
      _cv.wait(lk, [this] { return _quit || _busy.load(std::memory_order_acquire); });
      if (_quit) break;
      if (!_busy.load(std::memory_order_acquire)) continue;
      path = _path;
      rate = _rate;
      frames = 0;
      failed = false;
      session = true;
    }

    if (!file.is_open()) {
      std::error_code ec;
      const auto parent = std::filesystem::path(path).parent_path();
      if (!parent.empty()) std::filesystem::create_directories(parent, ec);
      file.open(path, std::ios::binary | std::ios::trunc);
      if (!file) {
        set_error("could not open audio recording file: " + path);
        failed = true;
      } else {
        std::uint8_t header[44];
        make_wav_header(header, rate, 0);
        file.write(reinterpret_cast<const char *>(header), sizeof(header));
        if (!file) {
          set_error("could not write WAV header");
          failed = true;
        }
      }
    }

    if (failed) {
      if (file.is_open()) file.close();
      {
        std::lock_guard<std::mutex> lk(_mu);
        _accepting.store(false, std::memory_order_release);
        _busy.store(false, std::memory_order_release);
        _pending.clear();
      }
      _cv.notify_all();
      session = false;
      continue;
    }

    {
      std::lock_guard<std::mutex> lk(_mu);
      if (!_pending.empty()) {
        local.assign(_pending.begin(), _pending.end());
        _pending.clear();
      } else {
        local.clear();
      }
    }

    if (!local.empty()) {
      // RIFF stores 32-bit sizes. Keep a valid file below 4 GB; at 48 kHz / 16-bit mono this is almost 12.4 hours.
      if (frames > ((0xFFFFFFFFull - 36ull) / 2ull) - local.size()) {
        set_error("WAV file reached the 4 GB size limit");
        failed = true;
        continue;
      }
      pcm16.resize(local.size());
      for (std::size_t i = 0; i < local.size(); ++i) {
        float x = local[i];
        if (!std::isfinite(x)) x = 0.0f;
        x = std::clamp(x, -1.0f, 1.0f);
        pcm16[i] = static_cast<std::int16_t>(std::lrint(static_cast<double>(x) * 32767.0));
      }
      file.write(reinterpret_cast<const char *>(pcm16.data()), static_cast<std::streamsize>(local.size() * sizeof(std::int16_t)));
      if (!file) {
        set_error("audio recording write failed");
        failed = true;
        continue;
      }
      frames += local.size();
      _frames_written.store(frames, std::memory_order_relaxed);
      continue;
    }

    if (!_accepting.load(std::memory_order_acquire)) {
      const std::uint64_t data_bytes = frames * 2u;
      std::uint8_t b4[4];
      put_u32(b4, static_cast<std::uint32_t>(36u + data_bytes));
      file.seekp(4, std::ios::beg);
      file.write(reinterpret_cast<const char *>(b4), 4);
      put_u32(b4, static_cast<std::uint32_t>(data_bytes));
      file.seekp(40, std::ios::beg);
      file.write(reinterpret_cast<const char *>(b4), 4);
      file.close();
      if (!file) set_error("could not finalise WAV header");
      {
        std::lock_guard<std::mutex> lk(_mu);
        _accepting.store(false, std::memory_order_release);
        _busy.store(false, std::memory_order_release);
        _pending.clear();
      }
      _cv.notify_all();
      session = false;
      continue;
    }

    std::unique_lock<std::mutex> lk(_mu);
    _cv.wait_for(lk, std::chrono::milliseconds(200), [this] {
      return _quit || !_pending.empty() || !_accepting.load(std::memory_order_acquire);
    });
  }
  if (file.is_open()) file.close();
}

}  // namespace arx::audio
