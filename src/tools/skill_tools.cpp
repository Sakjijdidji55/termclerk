#include "termclerk/paths.hpp"
#include "termclerk/config.hpp"
#include "termclerk/skills.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/utf8.hpp"

namespace termclerk {

extern SkillLoader* g_skill_loader;  // set by Repl

void register_skill_tools(ToolRegistry& reg) {
  reg.add({"skill_search",
           "Search locally installed skills and optional skill hub path by keyword.",
           {{"type", "object"},
            {"properties", {{"query", {{"type", "string"}}}}},
            {"required", {"query"}}},
           [](const nlohmann::json& args) -> std::string {
             if (!g_skill_loader) return "skills not loaded";
             std::string q = args.at("query").get<std::string>();
             std::string out;
             for (auto& s : g_skill_loader->skills()) {
               if (s.name.find(q) != std::string::npos ||
                   s.description.find(q) != std::string::npos) {
                 out += s.name + " — " + s.description + " (" + s.path + ")\n";
               }
             }
             // also list hub dir if exists
             auto hub = paths::config_dir() / "skillhub";
             std::error_code ec;
             if (std::filesystem::exists(hub, ec)) {
               for (auto& e : std::filesystem::directory_iterator(hub, ec)) {
                 if (paths::to_utf8(e.path().filename()).find(q) != std::string::npos)
                   out += "[hub] " + paths::to_utf8(e.path()) + "\n";
               }
             }
             auto& url = Config::instance().skillhub_url;
             if (!url.empty()) {
               out += "\nskillhub_url=" + url +
                      "\n(Use skill_install with a downloaded .md path, or curl the hub index.)\n";
               try {
                 auto r = run_shell_isolated("curl -sL \"" + url + "\" | head -c 4000", 20);
                 out += utf8::truncate_safe(r, 2000);
               } catch (...) {
               }
             }
             return out.empty() ? "no skills matched" : out;
           }});

  reg.add({"skill_install",
           "Install a skill from markdown body or from a file path; reloads skills. "
           "Requires user approval unless trust_mode is on.",
           {{"type", "object"},
            {"properties",
             {{"name", {{"type", "string"}}},
              {"body", {{"type", "string"}}},
              {"path", {{"type", "string"}}}}}},
           [&reg](const nlohmann::json& args) -> std::string {
             if (!g_skill_loader) return "skills not loaded";
             std::string detail;
             if (args.contains("path"))
               detail = "install from file: " + args["path"].get<std::string>();
             else
               detail = "install skill `" + args.value("name", "skill") + "` from body";
             if (!approve_sensitive_tool("skill_install", detail, reg.approve()))
               return "permission denied (skill_install requires approval when trust_mode=0)";
             if (args.contains("path")) {
               std::string sp = args["path"].get<std::string>();
               if (!approve_path_action(sp, "skill_install_read", reg.approve()))
                 return "permission denied (source path outside workspace)";
               if (!g_skill_loader->install_from_file(sp)) return "install from file failed";
             } else {
               std::string name = args.value("name", "skill");
               std::string body = args.value("body", "");
               if (body.empty()) return "need body or path";
               if (!g_skill_loader->install_from_text(name, body)) return "install failed";
             }
             g_skill_loader->reload();
             return "installed and reloaded";
           }});
}

}  // namespace termclerk
