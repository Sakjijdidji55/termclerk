#include "termclerk/tools.hpp"

#include <mutex>
#include <string>

namespace termclerk {

// Sub-agent calls are coordinated by Repl via a global callback.
using CallAgentFn = std::function<std::string(const std::string& task, const std::string& model,
                                              const std::string& title)>;
static CallAgentFn g_call_agent;
static std::mutex g_ca_mu;

void set_call_agent_handler(CallAgentFn fn) {
  std::lock_guard<std::mutex> g(g_ca_mu);
  g_call_agent = std::move(fn);
}

namespace {

std::string task_size_reminder(const std::string& task) {
  // Soft guidance only — still spawn; remind model/user to keep tasks moderate.
  if (task.size() < 80) {
    return "[提醒] 请自动解耦任务；当前子任务偏短。过碎的查找应由父代理直接做，"
           "派给子代理的任务大小要适量（不能过大也不能太小）。\n";
  }
  if (task.size() > 6000) {
    return "[提醒] 请自动解耦任务；当前子任务偏大。请拆成若干中等规模独立任务，"
           "派给子代理的任务大小要适量（不能过大也不能太小）。\n";
  }
  return "[提醒] 请自动解耦任务；派给子代理的任务大小要适量（不能过大也不能太小）。\n";
}

}  // namespace

void register_call_agent(ToolRegistry& reg) {
  reg.add({"call_agent",
           "Spawn a sub-agent in a NEW chat that runs in the BACKGROUND (returns immediately). "
           "Before calling: automatically decouple work into independent pieces; "
           "do NOT dump the whole parent goal into one child. "
           "Task size must be moderate — neither tiny one-liners nor an entire "
           "multi-hour project. Prefer several balanced call_agent calls "
           "in one turn (they run concurrently). "
           "Tool result only confirms start — final summaries are injected later "
           "when all sibling sub-agents finish (parent resumes if idle). "
           "USE THIS when: (1) 2+ independent subtasks, "
           "(2) a subtask needs a clean context, or (3) this chat context is getting large. "
           "Do NOT use for trivial lookups. "
           "Args: task (required), title (short /chats label), model (optional preset id).",
           {{"type", "object"},
            {"properties",
             {{"task",
               {{"type", "string"},
                {"description",
                 "Self-contained task for the child (no access to this chat). "
                 "Aim for one clear deliverable (~a few related files or one "
                 "focused investigation). Too small = trivial lookups; too large "
                 "= full features spanning many areas — split further. Include "
                 "paths, constraints, and done criteria."}}},
              {"model", {{"type", "string"}, {"description", "preset id or model name"}}},
              {"title", {{"type", "string"}, {"description", "short label for /chats"}}}}},
            {"required", {"task"}}},
           [](const nlohmann::json& args) -> std::string {
             std::string task = args.at("task").get<std::string>();
             std::string model = args.value("model", "");
             std::string title = args.value("title", "");
             std::string note = task_size_reminder(task);
             CallAgentFn fn;
             {
               std::lock_guard<std::mutex> g(g_ca_mu);
               fn = g_call_agent;
             }
             if (!fn) {
               return note +
                      "call_agent: handler not wired (run inside TermClerk REPL). Task was: " +
                      task;
             }
             try {
               return note + fn(task, model, title);
             } catch (const std::exception& e) {
               return note + std::string("call_agent error: ") + e.what();
             }
           }});
}

}  // namespace termclerk
