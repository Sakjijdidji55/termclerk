#pragma once
#include <functional>
#include <string>
#include <vector>

#include "termclerk/llm.hpp"

namespace termclerk {

struct SlashResult {
  bool handled = false;
  bool exit = false;
  std::string ui_message;  // not sent to model
};

struct ReplContext;

SlashResult handle_slash(const std::string& line, ReplContext& ctx);

struct SlashCmd {
  std::string name;
  std::string usage;
  std::string help;
};

const std::vector<SlashCmd>& all_slash_commands();
std::vector<const SlashCmd*> slash_completions(const std::string& prefix);

void shell_request_stop();
void set_call_agent_handler(
    std::function<std::string(const std::string& /*task*/, const std::string& /*model*/,
                              const std::string& /*title*/)>
        fn);
void set_switch_model_handler(std::function<std::string(const std::string&)> fn);
/** UI-focused agent for /compact. Tool threads use AgentLoop::ToolThreadBind instead. */
void set_compact_targets(class AgentLoop* agent, std::string* system);
/** True if compact target currently equals `agent` (under lock). */
bool compact_target_is(class AgentLoop* agent);

}  // namespace termclerk
