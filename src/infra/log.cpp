#include "termclerk/log.hpp"

#include "termclerk/paths.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <csignal>
#include <thread>

#ifdef TERMCLERK_WINDOWS
#include <windows.h>
#include <io.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace termclerk {

namespace {

std::atomic<bool> g_in_crash{false};

const char* level_name(LogLevel l) {
  switch (l) {
    case LogLevel::Trace: return "TRACE";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Error: return "ERROR";
  }
  return "?";
}

std::string now_stamp() {
  using namespace std::chrono;
  auto now = system_clock::now();
  auto t = system_clock::to_time_t(now);
  auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  std::ostringstream o;
  o << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") << '.' << std::setfill('0') << std::setw(3)
    << ms.count();
  return o.str();
}

unsigned long current_tid() {
#ifdef TERMCLERK_WINDOWS
  return static_cast<unsigned long>(GetCurrentThreadId());
#else
  auto id = std::this_thread::get_id();
  return static_cast<unsigned long>(std::hash<std::thread::id>{}(id));
#endif
}

FILE* open_log_file(const std::string& path_utf8) {
#ifdef TERMCLERK_WINDOWS
  int n = MultiByteToWideChar(CP_UTF8, 0, path_utf8.c_str(), -1, nullptr, 0);
  if (n <= 0) return nullptr;
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, path_utf8.c_str(), -1, w.data(), n);
  FILE* f = nullptr;
  _wfopen_s(&f, w.c_str(), L"a+b");
  return f;
#else
  return std::fopen(path_utf8.c_str(), "a");
#endif
}

long file_size(FILE* f) {
  if (!f) return 0;
#ifdef TERMCLERK_WINDOWS
  auto pos = _ftelli64(f);
  if (_fseeki64(f, 0, SEEK_END) != 0) return 0;
  auto sz = _ftelli64(f);
  _fseeki64(f, pos, SEEK_SET);
  return static_cast<long>(sz);
#else
  auto pos = std::ftell(f);
  if (std::fseek(f, 0, SEEK_END) != 0) return 0;
  auto sz = std::ftell(f);
  std::fseek(f, pos, SEEK_SET);
  return sz;
#endif
}

#ifdef TERMCLERK_WINDOWS
static void crash_describe_pc(void* pc, std::ostringstream& o) {
  if (!pc) {
    o << "(null)";
    return;
  }
  o << pc;
  HMODULE mod = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(pc), &mod) ||
      !mod) {
    return;
  }
  wchar_t path[MAX_PATH];
  if (GetModuleFileNameW(mod, path, MAX_PATH) == 0) return;
  // basename only
  const wchar_t* base = path;
  for (const wchar_t* p = path; *p; ++p)
    if (*p == L'\\' || *p == L'/') base = p + 1;
  char utf8[MAX_PATH * 3];
  int n = WideCharToMultiByte(CP_UTF8, 0, base, -1, utf8, (int)sizeof(utf8), nullptr, nullptr);
  if (n <= 0) return;
  auto off = reinterpret_cast<uintptr_t>(pc) - reinterpret_cast<uintptr_t>(mod);
  o << " [" << utf8 << "+0x" << std::hex << off << std::dec << "]";
}

LONG WINAPI termclerk_seh_filter(EXCEPTION_POINTERS* ep) {
  if (g_in_crash.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
  char buf[640];
  DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
  void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
  void* rip = nullptr;
#ifdef _M_X64
  if (ep && ep->ContextRecord) rip = reinterpret_cast<void*>(ep->ContextRecord->Rip);
#elif defined(_M_IX86)
  if (ep && ep->ContextRecord) rip = reinterpret_cast<void*>(ep->ContextRecord->Eip);
#endif
  std::snprintf(buf, sizeof(buf),
                "UNHANDLED SEH code=0x%08lX fault=%p rip=%p tid=%lu",
                static_cast<unsigned long>(code), addr, rip, current_tid());
  Logger::instance().crash(buf);

  {
    std::ostringstream frames;
    frames << "fault_pc: ";
    crash_describe_pc(rip ? rip : addr, frames);
    if (addr && addr != rip) {
      frames << " exception_addr: ";
      crash_describe_pc(addr, frames);
    }
    Logger::instance().crash(frames.str());
  }
  // For AV: ExceptionInformation[0]=0 read/1 write, [1]=address
  if (code == 0xC0000005 && ep && ep->ExceptionRecord &&
      ep->ExceptionRecord->NumberParameters >= 2) {
    char av[160];
    std::snprintf(av, sizeof(av), "AV %s addr=%p",
                  ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
                  reinterpret_cast<void*>(ep->ExceptionRecord->ExceptionInformation[1]));
    Logger::instance().crash(av);
  }
  {
    void* stack[32];
    USHORT n = CaptureStackBackTrace(0, 32, stack, nullptr);
    std::ostringstream frames;
    frames << "stack:";
    for (USHORT i = 0; i < n; ++i) {
      frames << ' ';
      crash_describe_pc(stack[i], frames);
    }
    Logger::instance().crash(frames.str());
  }
  Logger::instance().flush();
  return EXCEPTION_CONTINUE_SEARCH;
}

void termclerk_invalid_param(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
  Logger::instance().crash("CRT invalid parameter");
  Logger::instance().flush();
}

void termclerk_purecall() {
  Logger::instance().crash("pure virtual call");
  Logger::instance().flush();
  std::abort();
}
#else
void termclerk_signal_handler(int sig) {
  if (g_in_crash.exchange(true)) _exit(128 + sig);
  char buf[128];
  std::snprintf(buf, sizeof(buf), "signal %d", sig);
  Logger::instance().crash(buf);
  Logger::instance().flush();
  _exit(128 + sig);
}
#endif

void termclerk_terminate() {
  if (g_in_crash.exchange(true)) std::_Exit(1);
  Logger::instance().crash("std::terminate() — uncaught exception or noexcept violation");
  try {
    auto e = std::current_exception();
    if (e) {
      try {
        std::rethrow_exception(e);
      } catch (const std::exception& ex) {
        Logger::instance().crash(std::string("exception: ") + ex.what());
      } catch (...) {
        Logger::instance().crash("exception: (non-std)");
      }
    }
  } catch (...) {
  }
  Logger::instance().flush();
  std::_Exit(1);
}

}  // namespace

Logger& Logger::instance() {
  static Logger L;
  return L;
}

Logger::~Logger() {
  std::lock_guard<std::mutex> g(mu_);
  close_unlocked();
}

void Logger::close_unlocked() {
  if (file_) {
    std::fflush(static_cast<FILE*>(file_));
    std::fclose(static_cast<FILE*>(file_));
    file_ = nullptr;
  }
}

void Logger::open_unlocked() {
  close_unlocked();
  if (path_.empty()) return;
  file_ = open_log_file(path_);
  if (!file_) {
    // last-ditch: try native path via filesystem
    auto p = paths::from_utf8(path_);
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    file_ = open_log_file(path_);
  }
}

void Logger::rotate_if_needed_unlocked() {
  constexpr long kMax = 5 * 1024 * 1024;  // 5 MB
  if (!file_ || path_.empty()) return;
  if (file_size(static_cast<FILE*>(file_)) < kMax) return;
  close_unlocked();
  try {
    auto cur = paths::from_utf8(path_);
    auto bak = paths::from_utf8(path_ + ".1");
    std::error_code ec;
    std::filesystem::remove(bak, ec);
    std::filesystem::rename(cur, bak, ec);
  } catch (...) {
  }
  open_unlocked();
}

void Logger::set_file(const std::string& path_utf8) {
  std::lock_guard<std::mutex> g(mu_);
  path_ = path_utf8;
  open_unlocked();
}

void Logger::set_level(LogLevel level) {
  std::lock_guard<std::mutex> g(mu_);
  level_ = level;
}

LogLevel Logger::level() const {
  std::lock_guard<std::mutex> g(mu_);
  return level_;
}

std::string Logger::path() const {
  std::lock_guard<std::mutex> g(mu_);
  return path_;
}

void Logger::set_stderr_mirror(bool on) {
  std::lock_guard<std::mutex> g(mu_);
  stderr_mirror_ = on;
}

void Logger::push_ring_unlocked(const std::string& line) {
  if (ring_.size() >= kRingCap) ring_.erase(ring_.begin());
  ring_.push_back(line);
}

void Logger::write_unlocked(LogLevel level, const std::string& msg) {
  if (static_cast<int>(level) < static_cast<int>(level_)) return;
  rotate_if_needed_unlocked();
  std::ostringstream line;
  line << now_stamp() << " [" << level_name(level) << "] tid=" << current_tid() << " " << msg
       << "\n";
  auto s = line.str();
  push_ring_unlocked(s);
  if (file_) {
    auto* f = static_cast<FILE*>(file_);
    std::fwrite(s.data(), 1, s.size(), f);
    std::fflush(f);
  }
  if (stderr_mirror_ && level >= LogLevel::Error) {
    std::fwrite(s.data(), 1, s.size(), stderr);
    std::fflush(stderr);
  }
}

void Logger::log(LogLevel level, const std::string& msg) {
  std::lock_guard<std::mutex> g(mu_);
  write_unlocked(level, msg);
}

void Logger::info(const std::string& msg) { log(LogLevel::Info, msg); }
void Logger::warn(const std::string& msg) { log(LogLevel::Warn, msg); }
void Logger::error(const std::string& msg) { log(LogLevel::Error, msg); }
void Logger::debug(const std::string& msg) { log(LogLevel::Debug, msg); }
void Logger::trace(const std::string& msg) { log(LogLevel::Trace, msg); }

void Logger::flush() {
  std::lock_guard<std::mutex> g(mu_);
  if (file_) std::fflush(static_cast<FILE*>(file_));
}

std::vector<std::string> Logger::recent(size_t n) const {
  std::lock_guard<std::mutex> g(mu_);
  if (n >= ring_.size()) return ring_;
  return {ring_.end() - static_cast<std::ptrdiff_t>(n), ring_.end()};
}

void Logger::crash(const std::string& msg) {
  // Avoid deadlock if crash happens while holding mu_ — try_lock then best-effort write
  std::unique_lock<std::mutex> lk(mu_, std::try_to_lock);
  auto emit = [&](const std::string& m, bool to_ring) {
    std::ostringstream line;
    line << now_stamp() << " [CRASH] tid=" << current_tid() << " " << m << "\n";
    auto s = line.str();
    if (to_ring && lk.owns_lock()) push_ring_unlocked(s);
    if (file_) {
      auto* f = static_cast<FILE*>(file_);
      std::fwrite(s.data(), 1, s.size(), f);
      std::fflush(f);
#ifdef TERMCLERK_WINDOWS
      FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f))));
#endif
    }
    // Always mirror crashes to stderr even in TUI — process is dying
    std::fwrite(s.data(), 1, s.size(), stderr);
    std::fflush(stderr);
  };

  // Snapshot ring for stderr even if we cannot take the lock (ring may be mid-write).
  std::vector<std::string> ring_copy;
  if (lk.owns_lock()) {
    emit(msg, true);
    ring_copy = ring_;
  } else {
    emit(msg + " (logger lock busy — emergency path)", false);
    // Best-effort unlocked read — may tear, but better than empty diagnostics
    try {
      ring_copy = ring_;
    } catch (...) {
    }
  }

  emit("--- recent log (ring) ---", false);
  if (ring_copy.empty()) {
    emit("(ring empty — no Logger::info yet, or level filtered)", false);
  } else {
    size_t start = ring_copy.size() > 40 ? ring_copy.size() - 40 : 0;
    for (size_t i = start; i < ring_copy.size(); ++i) {
      const auto& r = ring_copy[i];
      if (file_) std::fwrite(r.data(), 1, r.size(), static_cast<FILE*>(file_));
      // Also to stderr so TUI users see why we crashed (previously file-only!)
      std::fwrite(r.data(), 1, r.size(), stderr);
    }
    if (file_) std::fflush(static_cast<FILE*>(file_));
    std::fflush(stderr);
  }
  emit("--- end recent ---", false);
}

void Logger::install_crash_handlers() {
  {
    std::lock_guard<std::mutex> g(mu_);
    if (handlers_installed_) return;
    handlers_installed_ = true;
  }
  std::set_terminate(termclerk_terminate);
#ifdef TERMCLERK_WINDOWS
  SetUnhandledExceptionFilter(termclerk_seh_filter);
  _set_invalid_parameter_handler(termclerk_invalid_param);
  _set_purecall_handler(termclerk_purecall);
  // Catch CRT aborts as well as possible
  signal(SIGABRT, [](int) {
    Logger::instance().crash("SIGABRT");
    Logger::instance().flush();
  });
#else
  std::signal(SIGSEGV, termclerk_signal_handler);
  std::signal(SIGABRT, termclerk_signal_handler);
  std::signal(SIGFPE, termclerk_signal_handler);
  std::signal(SIGILL, termclerk_signal_handler);
  std::signal(SIGBUS, termclerk_signal_handler);
#endif
  info("crash handlers installed");
}

LogLevel log_level_from_env() {
  const char* e = std::getenv("TERMCLERK_LOG_LEVEL");
  if (!e || !*e) e = std::getenv("LOOM_LOG_LEVEL");
  if (!e || !*e) return LogLevel::Info;
  std::string s = e;
  for (auto& c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  if (s == "trace") return LogLevel::Trace;
  if (s == "debug") return LogLevel::Debug;
  if (s == "info") return LogLevel::Info;
  if (s == "warn" || s == "warning") return LogLevel::Warn;
  if (s == "error") return LogLevel::Error;
  return LogLevel::Info;
}

}  // namespace termclerk
