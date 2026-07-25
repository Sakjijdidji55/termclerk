#include "termclerk/paths.hpp"

#include <cstdlib>

namespace termclerk::paths {

static std::filesystem::path g_workspace = std::filesystem::current_path();

std::filesystem::path home_dir() {
#ifdef TERMCLERK_WINDOWS
  if (const char* a = std::getenv("USERPROFILE")) return a;
  if (const char* a = std::getenv("HOME")) return a;
  return ".";
#else
  if (const char* a = std::getenv("HOME")) return a;
  return ".";
#endif
}

std::filesystem::path config_dir() {
#ifdef TERMCLERK_WINDOWS
  if (const char* a = std::getenv("APPDATA")) {
    return std::filesystem::path(a) / "termclerk";
  }
#endif
  return home_dir() / ".config" / "termclerk";
}

std::filesystem::path project_dir() { return workspace() / ".TermClerk"; }

std::filesystem::path chats_dir() { return project_dir() / "chats"; }
std::filesystem::path logs_dir() { return project_dir() / "logs"; }
std::filesystem::path skills_dir() { return project_dir() / "skills"; }
std::filesystem::path graphs_dir() { return project_dir() / "graphs"; }

std::filesystem::path workspace() { return g_workspace; }
void set_workspace(const std::filesystem::path& p) { g_workspace = std::filesystem::absolute(p); }

void ensure_dirs() {
  std::error_code ec;
  std::filesystem::create_directories(config_dir(), ec);
  std::filesystem::create_directories(project_dir(), ec);
  std::filesystem::create_directories(chats_dir(), ec);
  std::filesystem::create_directories(logs_dir(), ec);
  std::filesystem::create_directories(skills_dir(), ec);
  std::filesystem::create_directories(graphs_dir(), ec);
}

std::string to_utf8(const std::filesystem::path& p) {
  auto u8 = p.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path from_utf8(const std::string& s) {
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

bool is_under_workspace(const std::filesystem::path& p) {
  std::error_code ec;
  auto abs = std::filesystem::weakly_canonical(p, ec);
  if (ec) abs = std::filesystem::absolute(p);
  auto ws = std::filesystem::weakly_canonical(g_workspace, ec);
  if (ec) ws = std::filesystem::absolute(g_workspace);
  auto as = to_utf8(abs);
  auto ws_s = to_utf8(ws);
  if (as.size() < ws_s.size()) return false;
  if (as.compare(0, ws_s.size(), ws_s) != 0) return false;
  if (as.size() == ws_s.size()) return true;
  char sep = static_cast<char>(std::filesystem::path::preferred_separator);
  return as[ws_s.size()] == '/' || as[ws_s.size()] == '\\' || as[ws_s.size()] == sep;
}

std::filesystem::path resolve_path(const std::string& user_path) {
  auto p = from_utf8(user_path);
  if (p.is_absolute()) return p;
  return g_workspace / p;
}

}  // namespace termclerk::paths
