#include "termclerk/tools.hpp"

#include <functional>
#include <mutex>
#include <string>

namespace termclerk {

using SwitchModelFn = std::function<std::string(const std::string& preset_or_model)>;
static SwitchModelFn g_switch_model;
static std::mutex g_sm_mu;

void set_switch_model_handler(SwitchModelFn fn) {
  std::lock_guard<std::mutex> g(g_sm_mu);
  g_switch_model = std::move(fn);
}

void register_switch_model(ToolRegistry& reg) {
  reg.add({"switch_model",
           "Switch the active LLM to a preset id (preferred) or raw model name. "
           "Always asks the user for approval before changing. "
           "List available preset ids from the system prompt.",
           {{"type", "object"},
            {"properties",
             {{"model",
               {{"type", "string"},
                {"description", "preset id (preferred) or model name to switch to"}}},
              {"reason",
               {{"type", "string"},
                {"description", "short reason shown to the user when asking approval"}}}}},
            {"required", {"model"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             std::string model = args.at("model").get<std::string>();
             std::string reason = args.value("reason", "");
             std::string detail = model + (reason.empty() ? "" : ("\n" + reason));
             if (!approve_sensitive_tool("switch_model", detail, reg.approve()))
               return "permission denied (switch_model requires approval when trust_mode=0)";
             SwitchModelFn fn;
             {
               std::lock_guard<std::mutex> g(g_sm_mu);
               fn = g_switch_model;
             }
             if (!fn) {
               // Fallback: ask_user then report (handler should be wired in REPL)
               if (reg.ask_user()) {
                 nlohmann::json spec = {
                     {"prompt", "Agent wants to switch model to `" + model + "`" +
                                    (reason.empty() ? "" : ("\nReason: " + reason)) +
                                    "\nAllow?"},
                     {"options", nlohmann::json::array({"yes", "no"})}};
                 auto ans = reg.ask_user()(spec);
                 if (ans != "yes" && ans != "y" && ans != "Y" && ans != "Yes") {
                   return "switch_model denied by user";
                 }
               }
               return "switch_model: handler not wired; approval alone does not apply change";
             }
             return fn(model);
           }});
}

}  // namespace termclerk
