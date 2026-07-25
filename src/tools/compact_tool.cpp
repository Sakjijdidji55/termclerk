#include "termclerk/memory.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/agent.hpp"
#include "termclerk/plan.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>

namespace termclerk {

static std::atomic<int> g_compact_calls{0};
static AgentLoop* g_live_agent = nullptr;
static std::string* g_live_system = nullptr;
static std::mutex g_compact_mu;

void set_compact_targets(AgentLoop* agent, std::string* system) {
  std::lock_guard<std::mutex> g(g_compact_mu);
  g_live_agent = agent;
  g_live_system = system;
}

bool compact_target_is(AgentLoop* agent) {
  std::lock_guard<std::mutex> g(g_compact_mu);
  return g_live_agent == agent;
}

void register_compact_tool(ToolRegistry& reg) {
  reg.add({"compact_context",
           "Compress conversation memory (tool results primarily; does not trim pure "
           "assistant replies or reasoning — use /compact deep for that). "
           "tool_rounds_to_keep: how many recent tool rounds to keep (0 = compress all). "
           "Rate-limited.",
           {{"type", "object"},
            {"properties", {{"tool_rounds_to_keep", {{"type", "integer"}}}}}},
           [](const nlohmann::json& args) -> std::string {
             if (g_compact_calls.fetch_add(1) > 3) {
               return "compact_context rate limited this session; use /compact command instead";
             }
             CompactOptions opt;
             opt.tool_rounds_to_keep = args.value("tool_rounds_to_keep", 2);
             CompactReport r;

             // Prefer the AgentLoop that is executing this tool (thread_local).
             // Never use a stale global pointer after that job was destroyed.
             if (AgentLoop* self = AgentLoop::current_tool_agent()) {
               r = self->run_compact(opt);
             } else {
               AgentLoop* ag = nullptr;
               {
                 std::lock_guard<std::mutex> g(g_compact_mu);
                 ag = g_live_agent;
                 if (!ag) return "no live session";
                 r = ag->run_compact(opt);
                 if (g_live_system) *g_live_system = ag->base_system_snapshot();
               }
             }
             char buf[256];
             snprintf(buf, sizeof(buf),
                      "compacted %zu→%zu bytes | system=%.3f%% skill=%.3f%% tool=%.3f%% "
                      "user=%.3f%% asst=%.3f%% ✓",
                      r.before_bytes, r.after_bytes, r.system_pct, r.skill_pct, r.tool_pct,
                      r.user_pct, r.asst_pct);
             return std::string(buf) + "\n" + r.summary;
           }});
}

void register_plan_tool(ToolRegistry& reg) {
  reg.add({"plan",
           "Create or update a step-by-step plan shown as a checklist in the UI. "
           "Args: title, steps (array of strings), and/or update {id, status: "
           "pending|doing|done|cancelled}. Returns a human-readable list (not JSON).",
           {{"type", "object"},
            {"properties",
             {{"title", {{"type", "string"}}},
              {"steps", {{"type", "array"}, {"items", {{"type", "string"}}}}},
              {"update",
               {{"type", "object"},
                {"properties",
                 {{"id", {{"type", "integer"}}},
                  {"status", {{"type", "string"}}}}}}}}}},
           [](const nlohmann::json& args) -> std::string {
             nlohmann::json plan = {{"title", ""}, {"steps", nlohmann::json::array()}};
             {
               auto prev = plan_load_json();
               if (!prev.empty()) {
                 try {
                   plan = nlohmann::json::parse(prev);
                 } catch (...) {
                 }
               }
             }
             if (args.contains("title") || args.contains("steps")) {
               plan["title"] = args.value("title", plan.value("title", ""));
               if (args.contains("steps") && args["steps"].is_array()) {
                 plan["steps"] = nlohmann::json::array();
                 int id = 1;
                 for (auto& s : args["steps"]) {
                   std::string title;
                   if (s.is_string())
                     title = s.get<std::string>();
                   else if (s.is_object())
                     title = s.value("title", s.dump());
                   else
                     title = s.dump();
                   plan["steps"].push_back(
                       {{"id", id++}, {"title", title}, {"status", "pending"}});
                 }
               }
             }
             if (args.contains("update") && args["update"].is_object()) {
               int id = args["update"].value("id", 0);
               std::string st = args["update"].value("status", "done");
               if (st != "pending" && st != "doing" && st != "done" && st != "cancelled")
                 st = "done";
               for (auto& s : plan["steps"]) {
                 if (s.value("id", 0) == id) s["status"] = st;
               }
             }
             std::string json = plan.dump();
             plan_save_json(json);
             return plan_render(plan_from_json(plan));
           }});
}

}  // namespace termclerk
