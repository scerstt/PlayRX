#include "perf.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#endif

namespace arx::perf {
namespace {

struct Entry {
  std::string name;
#ifdef _WIN32
  HANDLE h = nullptr;
#elif defined(__APPLE__)
  mach_port_t port = MACH_PORT_NULL;  // macOS has no pthread_getcpuclockid: the thread's CPU time comes from thread_info
#else
  clockid_t clock{};
#endif
  int64_t last_ns = 0;  // the thread's CPU time at the last sample (or when it registered)
};

// The registry and its lock are built on first use and never destroyed. main.cpp's globals (g_live) start threads
// that register here before this file's own globals are initialised (a crash at start), and at exit this file's
// globals are destroyed before g_live joins those threads, whose ~Reg then locked a destroyed mutex (abort on quit).
std::mutex &mtx() {
  static auto *m = new std::mutex;
  return *m;
}
std::map<uint64_t, Entry> &threads() {
  static auto *m = new std::map<uint64_t, Entry>;
  return *m;
}
uint64_t g_next_id = 0;
int64_t g_proc_last_ns = -1;
std::chrono::steady_clock::time_point g_last_at;
std::string g_cached;

#ifdef _WIN32
int64_t ft_ns(const FILETIME &f) { return ((int64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 100; }
int64_t thread_ns(const Entry &e) {
  FILETIME c, x, k, u;
  return GetThreadTimes(e.h, &c, &x, &k, &u) ? ft_ns(k) + ft_ns(u) : e.last_ns;
}
int64_t process_ns() {
  FILETIME c, x, k, u;
  return GetProcessTimes(GetCurrentProcess(), &c, &x, &k, &u) ? ft_ns(k) + ft_ns(u) : 0;
}
void os_name(const std::string &name) {
  // SetThreadDescription: Windows 10 1607 and later (looked up, so older systems just skip it)
  using Fn = HRESULT(WINAPI *)(HANDLE, PCWSTR);
  static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
  if (!fn) return;
  std::wstring w(name.begin(), name.end());  // (our names are ASCII)
  fn(GetCurrentThread(), w.c_str());
}
#else
int64_t ts_ns(const timespec &t) { return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec; }
#ifdef __APPLE__
int64_t thread_ns(const Entry &e) {
  thread_basic_info_data_t i;
  mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
  if (thread_info(e.port, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&i), &n) != KERN_SUCCESS) return e.last_ns;
  return (int64_t(i.user_time.seconds) + i.system_time.seconds) * 1000000000 +
         (int64_t(i.user_time.microseconds) + i.system_time.microseconds) * 1000;
}
#else
int64_t thread_ns(const Entry &e) {
  timespec t;
  return clock_gettime(e.clock, &t) == 0 ? ts_ns(t) : e.last_ns;
}
#endif
int64_t process_ns() {
  timespec t;
  return clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) == 0 ? ts_ns(t) : 0;
}
void os_name(const std::string &name) {
#ifdef __APPLE__
  pthread_setname_np(name.substr(0, 63).c_str());
#else
  pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());  // Linux: 15 characters at most
#endif
}
#endif

// this thread's entry: dropped when the thread ends
struct Reg {
  uint64_t id = ~0ull;
  ~Reg() {
    if (id == ~0ull) return;
    std::lock_guard<std::mutex> l(mtx());
    auto it = threads().find(id);
    if (it == threads().end()) return;
#ifdef _WIN32
    CloseHandle(it->second.h);
#endif
    threads().erase(it);
  }
};
thread_local Reg t_reg;

}  // namespace

void name_thread(const std::string &name) {
  os_name(name);
  std::lock_guard<std::mutex> l(mtx());
  if (t_reg.id != ~0ull) {
    auto it = threads().find(t_reg.id);
    if (it != threads().end()) {
      it->second.name = name;
      return;
    }
  }
  Entry e;
  e.name = name;
#ifdef _WIN32
  DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &e.h, THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0);
#elif defined(__APPLE__)
  e.port = pthread_mach_thread_np(pthread_self());
#else
  pthread_getcpuclockid(pthread_self(), &e.clock);
#endif
  e.last_ns = thread_ns(e);
  t_reg.id = g_next_id++;
  threads()[t_reg.id] = std::move(e);
}

std::string json() {
  std::lock_guard<std::mutex> l(mtx());
  const auto now = std::chrono::steady_clock::now();
  const double dt = std::chrono::duration<double>(now - g_last_at).count();
  if (g_proc_last_ns >= 0 && dt < 0.9 && !g_cached.empty()) return g_cached;  // several pages asking: one sample a second
  const int64_t proc = process_ns();
  const bool first = g_proc_last_ns < 0;
  struct Row { double cpu = 0; int n = 0; };
  std::map<std::string, Row> rows;
  double named = 0;
  for (auto &[id, e] : threads()) {
    const int64_t t = thread_ns(e);
    const double pct = first || dt <= 0 ? 0 : (t - e.last_ns) / 1e9 / dt * 100;
    e.last_ns = t;
    Row &r = rows[e.name];
    r.cpu += pct;
    r.n++;
    named += pct;
  }
  const double total = first || dt <= 0 ? 0 : (proc - g_proc_last_ns) / 1e9 / dt * 100;
  g_proc_last_ns = proc;
  g_last_at = now;
  std::vector<std::pair<std::string, Row>> list(rows.begin(), rows.end());
  std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) { return a.second.cpu > b.second.cpu; });
  char buf[96];
  std::string o = "{\"cores\":" + std::to_string(std::max(1u, std::thread::hardware_concurrency()));
  std::snprintf(buf, sizeof buf, ",\"total\":%.1f,\"other\":%.1f,\"seconds\":%.2f,\"threads\":[", total, std::max(0.0, total - named), first ? 0.0 : dt);
  o += buf;
  for (size_t i = 0; i < list.size(); i++) {
    std::snprintf(buf, sizeof buf, "\",\"n\":%d,\"cpu\":%.1f}", list[i].second.n, list[i].second.cpu);
    o += (i ? ",{\"name\":\"" : "{\"name\":\"") + list[i].first + buf;
  }
  o += "]}";
  g_cached = o;
  return o;
}

}  // namespace arx::perf
