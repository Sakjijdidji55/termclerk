#include "termclerk/paths.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/utf8.hpp"

#include <fstream>
#include <regex>
#include <sstream>

namespace termclerk {

void register_grep_glob(ToolRegistry& reg) {
  reg.add({"grep",
           "Search file contents with a regex. Returns matching lines with paths.",
           {{"type", "object"},
            {"properties",
             {{"pattern", {{"type", "string"}}},
              {"path", {{"type", "string"}, {"description", "file or directory"}}},
              {"glob", {{"type", "string"}}},
              {"max_results", {{"type", "integer"}}}}},
            {"required", {"pattern"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             std::string pattern = args.at("pattern").get<std::string>();
             std::string root =
                 args.value("path", paths::to_utf8(paths::workspace()));
             if (!approve_path_action(root, "grep", reg.approve()))
               return "permission denied (path outside workspace)";
             int maxr = args.value("max_results", 50);
             std::regex re;
             try {
               re = std::regex(pattern);
             } catch (const std::exception& e) {
               return std::string("bad regex: ") + e.what();
             }
             auto rootp = paths::resolve_path(root);
             std::ostringstream out;
             int count = 0;
             auto scan_file = [&](const std::filesystem::path& f) {
               std::ifstream in(f);
               if (!in) return;
               std::string line;
               int ln = 0;
               while (std::getline(in, line)) {
                 ++ln;
                 if (std::regex_search(line, re)) {
                   out << paths::to_utf8(f) << ":" << ln << ":" << line << "\n";
                   if (++count >= maxr) return;
                 }
               }
             };
             std::error_code ec;
             if (std::filesystem::is_regular_file(rootp, ec)) {
               scan_file(rootp);
             } else {
               for (auto& e : std::filesystem::recursive_directory_iterator(
                        rootp, std::filesystem::directory_options::skip_permission_denied, ec)) {
                 if (count >= maxr) break;
                 if (!e.is_regular_file()) continue;
                 auto ext = e.path().extension().string();
                 // skip binaries-ish
                 if (ext == ".exe" || ext == ".o" || ext == ".obj" || ext == ".png") continue;
                 auto name = e.path().filename().string();
                 if (name == ".git" || name == "node_modules" || name == "build") continue;
                 if (args.contains("glob")) {
                   // simple substring filter
                   std::string g = args["glob"].get<std::string>();
                   if (e.path().string().find(g) == std::string::npos &&
                       e.path().filename().string().find(g) == std::string::npos)
                     continue;
                 }
                 scan_file(e.path());
               }
             }
             if (count == 0) return "no matches";
             return utf8::truncate_safe(out.str(), 12000);
           }});

  reg.add({"glob",
           "Find files by glob-like pattern (substring / extension). path defaults to workspace.",
           {{"type", "object"},
            {"properties",
             {{"pattern", {{"type", "string"}}},
              {"path", {{"type", "string"}}},
              {"max_results", {{"type", "integer"}}}}},
            {"required", {"pattern"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             std::string pattern = args.at("pattern").get<std::string>();
             // convert simple * to regex-ish: treat as contains after stripping *
             std::string needle = pattern;
             while (!needle.empty() && (needle.front() == '*' || needle.front() == '?'))
               needle.erase(needle.begin());
             while (!needle.empty() && (needle.back() == '*' || needle.back() == '?')) needle.pop_back();
             std::string root_s = args.value("path", ".");
             if (!approve_path_action(root_s, "glob", reg.approve()))
               return "permission denied (path outside workspace)";
             auto root = paths::resolve_path(root_s);
             int maxr = args.value("max_results", 100);
             std::ostringstream out;
             int n = 0;
             std::error_code ec;
             for (auto& e : std::filesystem::recursive_directory_iterator(
                      root, std::filesystem::directory_options::skip_permission_denied, ec)) {
               if (!e.is_regular_file()) continue;
               auto s = paths::to_utf8(e.path());
               auto name = paths::to_utf8(e.path().filename());
               if (s.find("\\.git\\") != std::string::npos || s.find("/.git/") != std::string::npos)
                 continue;
               if (needle.empty() || name.find(needle) != std::string::npos ||
                   s.find(needle) != std::string::npos) {
                 out << s << "\n";
                 if (++n >= maxr) break;
               }
             }
             return n ? out.str() : "no files";
           }});
}

}  // namespace termclerk
