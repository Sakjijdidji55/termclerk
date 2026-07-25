#pragma once
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "termclerk/llm.hpp"

namespace termclerk {

using ToolFn = std::function<std::string(const nlohmann::json& args)>;
using ApproveFn = std::function<bool(const std::string& path, const std::string& action)>;
using AskUserFn = std::function<std::string(const nlohmann::json& spec)>;
/** Optional mid-tool UI progress (thread-local; set by AgentLoop while invoking). */
using ToolProgressFn = std::function<void(const std::string& message)>;

/** Emit a progress line if a ToolProgressFn is bound on this thread. */
void report_tool_progress(const std::string& message);

/** RAII: bind progress reporter for the current tool thread. */
struct ToolProgressBind {
  explicit ToolProgressBind(ToolProgressFn fn);
  ~ToolProgressBind();
  ToolProgressBind(const ToolProgressBind&) = delete;
  ToolProgressBind& operator=(const ToolProgressBind&) = delete;

 private:
  ToolProgressFn prev_;
};

struct ToolSpec {
  std::string name;
  std::string description;
  nlohmann::json parameters;  // JSON Schema
  ToolFn fn;
};

class ToolRegistry {
 public:
  void add(ToolSpec spec);
  nlohmann::json openai_tools_schema() const;
  std::string invoke(const std::string& name, const std::string& arguments_json) const;
  bool has(const std::string& name) const;
  std::vector<std::string> names() const;
  const ToolSpec* get(const std::string& name) const;

  void set_approve(ApproveFn fn);
  void set_ask_user(AskUserFn fn);
  ApproveFn approve() const { return approve_; }
  AskUserFn ask_user() const { return ask_user_; }

 private:
  std::unordered_map<std::string, ToolSpec> tools_;
  ApproveFn approve_;
  AskUserFn ask_user_;
};

// Register all built-in tools into registry.
void register_builtin_tools(ToolRegistry& reg);

bool approve_path_action(const std::string& path, const std::string& action, ApproveFn custom);
/** Sensitive tools (shell / skill_install / …): ask user unless trust_mode. */
bool approve_sensitive_tool(const std::string& tool, const std::string& detail, ApproveFn custom);

// Isolated shell helper (also used by git_diff / web_search).
std::string run_shell_isolated(const std::string& command, int timeout_sec);

}  // namespace termclerk
