#pragma once
#include <functional>
#include <string>

#include "termclerk/agent.hpp"
#include "termclerk/session.hpp"
#include "termclerk/skills.hpp"
#include "termclerk/slash.hpp"
#include "termclerk/tools.hpp"

namespace termclerk {

struct ReplContext {
  SessionStore* store = nullptr;
  ChatData* chat = nullptr;
  AgentLoop* agent = nullptr;
  SkillLoader* skills = nullptr;
  ToolRegistry* tools = nullptr;
  std::string* system_prompt = nullptr;
  bool* running_flag = nullptr;
  std::function<void()> open_settings;
  std::function<void()> open_chats;
  std::function<void()> clear_transcript;
  /** Switch UI focus to chat id without stopping other running agents. */
  std::function<bool(const std::string& id)> switch_chat;
  /** Create chat and focus it; returns new id. */
  std::function<std::string(const std::string& title)> create_and_focus;
  /** Agent for the focused chat (live job or idle). */
  std::function<AgentLoop*()> focused_agent;
  /** Stop focused chat agent and all its sub-agents; unblock ask/approve. */
  std::function<void()> stop_focused;
  /** Force-stop every running agent (used by /exit). */
  std::function<void()> stop_all;
  std::function<std::string(const nlohmann::json&)> ask_overlay;
  /** Remeasure focused agent context and refresh status-bar tokens/ctx%. */
  std::function<void()> refresh_context_stats;
  int goal_max_rounds = 20;
  bool think_hidden = false;
  int scroll = 0;
};

int run_repl();
int run_eval_once(const std::string& prompt, bool long_round);
int run_tools_smoke();
void run_settings_ui();

}  // namespace termclerk
