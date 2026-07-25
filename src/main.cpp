#include "termclerk/config.hpp"
#include "termclerk/log.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/repl.hpp"
#include "termclerk/version.hpp"

#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>

#ifdef TERMCLERK_WINDOWS
#include <windows.h>
#endif

static void print_usage() {
  std::cout << "TermClerk — terminal coding agent\n"
               "Usage:\n"
               "  termclerk                 Interactive REPL (workspace = cwd)\n"
               "  termclerk --settings      Open settings\n"
               "  termclerk --eval PROMPT   Single-shot eval prompt\n"
               "  termclerk --eval-long P   Long-round eval (two turns)\n"
               "  termclerk --tools-smoke   Invoke built-in tools (no LLM)\n"
               "  termclerk --version\n"
               "  termclerk --help\n"
               "\n"
               "Env:\n"
               "  TERMCLERK_LOG_LEVEL=trace|debug|info|warn|error\n"
               "  (LOOM_LOG_LEVEL still accepted)\n"
               "  Log file: %APPDATA%/termclerk/logs/termclerk.log (Windows)\n";
}

static void init_logging() {
  termclerk::paths::ensure_dirs();
  auto& log = termclerk::Logger::instance();
  log.set_level(termclerk::log_level_from_env());
  log.set_file(termclerk::paths::to_utf8(termclerk::paths::logs_dir() / "termclerk.log"));
  log.install_crash_handlers();
  log.info(std::string("TermClerk ") + termclerk::kAppVersion + " start workspace=" +
           termclerk::paths::to_utf8(termclerk::paths::workspace()));
}

int main(int argc, char** argv) {
#ifdef TERMCLERK_WINDOWS
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);
#endif
  try {
    termclerk::paths::set_workspace(std::filesystem::current_path());
    init_logging();
    termclerk::Config::instance().load();

    for (int i = 1; i < argc; ++i) {
      std::string a = argv[i];
      if (a == "--help" || a == "-h") {
        print_usage();
        return 0;
      }
      if (a == "--version" || a == "-v") {
        std::cout << termclerk::kAppName << " " << termclerk::kAppVersion << "\n";
        return 0;
      }
      if (a == "--settings") {
        termclerk::run_settings_ui();
        return 0;
      }
      if (a == "--eval" && i + 1 < argc) {
        return termclerk::run_eval_once(argv[++i], false);
      }
      if (a == "--eval-long" && i + 1 < argc) {
        return termclerk::run_eval_once(argv[++i], true);
      }
      if (a == "--tools-smoke") {
        return termclerk::run_tools_smoke();
      }
    }

    return termclerk::run_repl();
  } catch (const std::exception& e) {
    termclerk::Logger::instance().error(std::string("fatal: ") + e.what());
    termclerk::Logger::instance().flush();
    std::cerr << "fatal: " << e.what() << "\n";
    return 1;
  } catch (...) {
    termclerk::Logger::instance().crash("fatal: unknown non-std exception");
    termclerk::Logger::instance().flush();
    std::cerr << "fatal: unknown\n";
    return 1;
  }
}
