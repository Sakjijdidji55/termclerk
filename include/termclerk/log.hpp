#pragma once
#include <mutex>
#include <string>
#include <vector>

namespace termclerk {

enum class LogLevel { Trace = 0, Debug = 1, Info = 2, Warn = 3, Error = 4 };

class Logger {
 public:
  static Logger& instance();

  /** Open/rotate log file under logs_dir. Safe to call multiple times. */
  void set_file(const std::string& path_utf8);
  void set_level(LogLevel level);
  LogLevel level() const;
  std::string path() const;

  /** When false (TUI mode), never mirror to stderr (avoids corrupting the screen). */
  void set_stderr_mirror(bool on);

  void log(LogLevel level, const std::string& msg);
  void info(const std::string& msg);
  void warn(const std::string& msg);
  void error(const std::string& msg);
  void debug(const std::string& msg);
  void trace(const std::string& msg);

  void flush();

  /** Last N lines kept in memory (for /log and crash dumps). */
  std::vector<std::string> recent(size_t n = 40) const;

  /**
   * Install process-wide handlers (SEH / terminate / abort).
   * Call once early from main after ensure_dirs + set_file.
   */
  void install_crash_handlers();

  /** Write a CRASH line and flush; used by handlers. */
  void crash(const std::string& msg);

 private:
  Logger() = default;
  ~Logger();
  Logger(const Logger&) = delete;
  Logger& operator=(const Logger&) = delete;

  void open_unlocked();
  void close_unlocked();
  void rotate_if_needed_unlocked();
  void write_unlocked(LogLevel level, const std::string& msg);
  void push_ring_unlocked(const std::string& line);

  mutable std::mutex mu_;
  std::string path_;
  LogLevel level_ = LogLevel::Info;
  bool stderr_mirror_ = true;
  void* file_ = nullptr;  // FILE*
  bool handlers_installed_ = false;

  static constexpr size_t kRingCap = 256;
  std::vector<std::string> ring_;
};

/** Parse TERMCLERK_LOG_LEVEL (or LOOM_LOG_LEVEL) env (trace|debug|info|warn|error). */
LogLevel log_level_from_env();

}  // namespace termclerk
