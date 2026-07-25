#include "termclerk/config.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/tools.hpp"

#include <iostream>

namespace termclerk {

bool approve_path_action(const std::string& path, const std::string& action, ApproveFn custom) {
  if (Config::instance().trust_mode) return true;
  auto p = paths::resolve_path(path);
  if (paths::is_under_workspace(p)) return true;
  if (custom) return custom(paths::to_utf8(p), action);
  std::cerr << "\n[permission] " << action << " outside workspace: " << paths::to_utf8(p)
            << "\nAllow? [y/N] " << std::flush;
  std::string line;
  std::getline(std::cin, line);
  return !line.empty() && (line[0] == 'y' || line[0] == 'Y');
}

bool approve_sensitive_tool(const std::string& tool, const std::string& detail, ApproveFn custom) {
  if (Config::instance().trust_mode) return true;
  if (custom) return custom(detail, tool);
  std::cerr << "\n[permission] sensitive tool `" << tool << "`:\n" << detail
            << "\nAllow? [y/N] " << std::flush;
  std::string line;
  std::getline(std::cin, line);
  return !line.empty() && (line[0] == 'y' || line[0] == 'Y');
}

}  // namespace termclerk

// permissions.cpp exports helper used by tools — also keep agent/permissions.cpp thin
namespace termclerk {
// placeholder symbol for linker if needed
void permissions_module_anchor() {}
}
