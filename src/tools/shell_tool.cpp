#include "termclerk/config.hpp"
#include "termclerk/log.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/utf8.hpp"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <thread>

#ifdef TERMCLERK_WINDOWS
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#endif

namespace termclerk {

static std::atomic<bool> g_shell_stop{false};

void shell_request_stop() { g_shell_stop = true; }

std::string run_shell_isolated(const std::string& command, int timeout_sec) {
  // Outer guard: never let a child crash take down TermClerk
  try {
    g_shell_stop = false;
    if (timeout_sec < 1) timeout_sec = 1;
    if (timeout_sec > 3600) timeout_sec = 3600;

    // Hard blacklist (never run)
    {
      std::string lower;
      lower.reserve(command.size());
      for (unsigned char c : command) lower.push_back(static_cast<char>(std::tolower(c)));
      static const char* blocked[] = {
          "format ", "mkfs", "dd if=", ":(){", "rm -rf /", "rm -rf /*", "rm -rf ~",
          "diskpart", "reg delete hk", "> /dev/sd", "shutdown /s", "shutdown -h",
      };
      for (auto* b : blocked) {
        if (lower.find(b) != std::string::npos) {
          return std::string("blocked dangerous command pattern: ") + b;
        }
      }
    }

    std::string result;
    const size_t out_cap =
        static_cast<size_t>(std::max(4096, Config::instance().shell_output_max_bytes));

#ifdef TERMCLERK_WINDOWS
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return "CreatePipe failed";
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    // Isolated stdin — do not attach to TermClerk's console (avoids hangs / interference)
    HANDLE nul_in =
        CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = (nul_in != INVALID_HANDLE_VALUE) ? nul_in : nullptr;

    PROCESS_INFORMATION pi{};
    std::string cmd = "cmd.exe /C " + command;
    std::string cwd = paths::to_utf8(paths::workspace());
    DWORD flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP;
    BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, flags, nullptr,
                             cwd.c_str(), &si, &pi);
    CloseHandle(wr);
    if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
    if (!ok) {
      CloseHandle(rd);
      return "CreateProcess failed";
    }

    // Job object: kill the whole process tree on close/timeout (isolation)
    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    if (job) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
      jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
      if (!AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);
        job = nullptr;
      }
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
    char buf[4096];
    DWORD n = 0;
    bool truncated = false;
    while (true) {
      if (g_shell_stop.load()) {
        if (job)
          TerminateJobObject(job, 1);
        else
          TerminateProcess(pi.hProcess, 1);
        result += "\n[stopped]";
        break;
      }
      DWORD avail = 0;
      if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
        if (!ReadFile(rd, buf, sizeof(buf), &n, nullptr) || n == 0) break;
        if (result.size() < out_cap) {
          size_t room = out_cap - result.size();
          result.append(buf, std::min(static_cast<size_t>(n), room));
          if (static_cast<size_t>(n) > room) truncated = true;
        } else {
          truncated = true;
        }
      } else {
        DWORD code = STILL_ACTIVE;
        GetExitCodeProcess(pi.hProcess, &code);
        if (code != STILL_ACTIVE) {
          while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) {
            if (result.size() < out_cap) {
              size_t room = out_cap - result.size();
              result.append(buf, std::min(static_cast<size_t>(n), room));
              if (static_cast<size_t>(n) > room) truncated = true;
            } else {
              truncated = true;
            }
          }
          result += "\n[exit " + std::to_string(code) + "]";
          break;
        }
        if (std::chrono::steady_clock::now() > deadline) {
          if (job)
            TerminateJobObject(job, 1);
          else
            TerminateProcess(pi.hProcess, 1);
          result += "\n[timeout]";
          break;
        }
        if (truncated) {
          // Stop runaway output early
          if (job)
            TerminateJobObject(job, 1);
          else
            TerminateProcess(pi.hProcess, 1);
          result += "\n[output truncated — process killed]";
          break;
        }
        Sleep(20);
      }
    }
    CloseHandle(rd);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (job) CloseHandle(job);  // KILL_ON_JOB_CLOSE cleans stragglers
    if (truncated && result.find("[output truncated") == std::string::npos)
      result += "\n[output truncated]";

    return utf8::from_codepage(result, GetOEMCP());
#else
    FILE* fp = popen(command.c_str(), "r");
    if (!fp) return "popen failed";
    char buf[4096];
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
    bool truncated = false;
    while (fgets(buf, sizeof(buf), fp)) {
      if (result.size() < out_cap) {
        size_t room = out_cap - result.size();
        size_t n = std::strlen(buf);
        result.append(buf, std::min(n, room));
        if (n > room) truncated = true;
      } else {
        truncated = true;
        break;
      }
      if (g_shell_stop.load() || std::chrono::steady_clock::now() > deadline) {
        result += "\n[stopped-or-timeout]";
        break;
      }
    }
    int code = pclose(fp);
    result += "\n[exit " + std::to_string(code) + "]";
    if (truncated) result += "\n[output truncated]";
    return utf8::ensure_valid(result);
#endif
  } catch (const std::exception& e) {
    Logger::instance().error(std::string("shell isolated: ") + e.what());
    return std::string("shell error (isolated, TermClerk OK): ") + e.what();
  } catch (...) {
    Logger::instance().error("shell isolated: unknown crash");
    return "shell error (isolated, TermClerk OK): unknown";
  }
}

void register_shell_tool(ToolRegistry& reg) {
  reg.add({"shell",
           "Run a shell command in an isolated child process (Job/timeout). "
           "Requires user approval unless trust_mode is on. "
           "Child crashes never kill TermClerk; stdout/stderr are captured and returned. "
           "Long-running or hung processes: /stop or timeout_sec. "
           "Avoid starting interactive GUIs / unbounded servers without a timeout.",
           {{"type", "object"},
            {"properties",
             {{"command", {{"type", "string"}}},
              {"timeout_sec", {{"type", "integer"}}}}},
            {"required", {"command"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             try {
               std::string cmd = args.at("command").get<std::string>();
               auto replace_all = [](std::string& s, const char* a, const char* b) {
                 size_t pos = 0;
                 size_t al = std::char_traits<char>::length(a);
                 size_t bl = std::char_traits<char>::length(b);
                 while ((pos = s.find(a, pos)) != std::string::npos) {
                   s.replace(pos, al, b);
                   pos += bl;
                 }
               };
               replace_all(cmd, "&amp;", "&");
               replace_all(cmd, "&lt;", "<");
               replace_all(cmd, "&gt;", ">");
               replace_all(cmd, "&quot;", "\"");
               replace_all(cmd, "&#39;", "'");
               if (!approve_sensitive_tool("shell", cmd, reg.approve()))
                 return "permission denied (shell requires approval when trust_mode=0)";
               int to = args.value("timeout_sec", Config::instance().shell_timeout_sec);
               return run_shell_isolated(cmd, to);
             } catch (const std::exception& e) {
               return std::string("shell exception (isolated): ") + e.what();
             } catch (...) {
               return "shell exception (isolated): unknown";
             }
           }});
}

}  // namespace termclerk
