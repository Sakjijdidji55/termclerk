#include "termclerk/tools.hpp"

#include "termclerk/log.hpp"
#include "termclerk/utf8.hpp"

#include <stdexcept>

namespace termclerk {

namespace {
thread_local ToolProgressFn tls_tool_progress;
}  // namespace

ToolProgressBind::ToolProgressBind(ToolProgressFn fn) : prev_(std::move(tls_tool_progress)) {
  tls_tool_progress = std::move(fn);
}

ToolProgressBind::~ToolProgressBind() { tls_tool_progress = std::move(prev_); }

void report_tool_progress(const std::string& message) {
  if (!tls_tool_progress || message.empty()) return;
  try {
    tls_tool_progress(message);
  } catch (...) {
  }
}

void ToolRegistry::add(ToolSpec spec) { tools_[spec.name] = std::move(spec); }

bool ToolRegistry::has(const std::string& name) const { return tools_.count(name) > 0; }

const ToolSpec* ToolRegistry::get(const std::string& name) const {
  auto it = tools_.find(name);
  return it == tools_.end() ? nullptr : &it->second;
}

std::vector<std::string> ToolRegistry::names() const {
  std::vector<std::string> n;
  for (auto& kv : tools_) n.push_back(kv.first);
  return n;
}

void ToolRegistry::set_approve(ApproveFn fn) { approve_ = std::move(fn); }
void ToolRegistry::set_ask_user(AskUserFn fn) { ask_user_ = std::move(fn); }

nlohmann::json ToolRegistry::openai_tools_schema() const {
  nlohmann::json arr = nlohmann::json::array();
  for (auto& kv : tools_) {
    arr.push_back({{"type", "function"},
                   {"function",
                    {{"name", kv.second.name},
                     {"description", kv.second.description},
                     {"parameters", kv.second.parameters}}}});
  }
  return arr;
}

std::string ToolRegistry::invoke(const std::string& name, const std::string& arguments_json) const {
  auto it = tools_.find(name);
  if (it == tools_.end()) return "unknown tool: " + name;
  nlohmann::json args;
  try {
    if (arguments_json.empty()) args = nlohmann::json::object();
    else args = nlohmann::json::parse(arguments_json);
  } catch (const std::exception& e) {
    return std::string("invalid tool arguments JSON: ") + e.what();
  }
  try {
    return utf8::ensure_valid(it->second.fn(args));
  } catch (const std::exception& e) {
    Logger::instance().error("tool " + name + ": " + e.what());
    return std::string("tool exception: ") + e.what();
  }
}

// Forward decls of registration helpers from other TUs
void register_fs_tools(ToolRegistry& reg);
void register_shell_tool(ToolRegistry& reg);
void register_grep_glob(ToolRegistry& reg);
void register_git_diff(ToolRegistry& reg);
void register_web_search(ToolRegistry& reg);
void register_ask_user(ToolRegistry& reg);
void register_call_agent(ToolRegistry& reg);
void register_switch_model(ToolRegistry& reg);
void register_code_graph(ToolRegistry& reg);
void register_skill_tools(ToolRegistry& reg);
void register_compact_tool(ToolRegistry& reg);
void register_plan_tool(ToolRegistry& reg);
void register_vision_tool(ToolRegistry& reg);

void register_builtin_tools(ToolRegistry& reg) {
  register_fs_tools(reg);
  register_shell_tool(reg);
  register_grep_glob(reg);
  register_git_diff(reg);
  register_web_search(reg);
  register_ask_user(reg);
  register_call_agent(reg);
  register_switch_model(reg);
  register_code_graph(reg);
  register_skill_tools(reg);
  register_compact_tool(reg);
  register_plan_tool(reg);
  register_vision_tool(reg);
}

}  // namespace termclerk
