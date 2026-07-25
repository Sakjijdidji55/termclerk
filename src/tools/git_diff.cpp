#include "termclerk/tools.hpp"

#include <string>

namespace termclerk {

void register_git_diff(ToolRegistry& reg) {
  reg.add({"git_diff",
           "Show git diff. Optional pathspec.",
           {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}}},
              {"staged", {{"type", "boolean"}}}}}},
           [](const nlohmann::json& args) -> std::string {
             std::string cmd = "git diff";
             if (args.value("staged", false)) cmd += " --staged";
             if (args.contains("path")) cmd += " -- " + args["path"].get<std::string>();
             return run_shell_isolated(cmd, 60);
           }});
}

}  // namespace termclerk
