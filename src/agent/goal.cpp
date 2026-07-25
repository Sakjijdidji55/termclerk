#include "termclerk/agent.hpp"

#include "termclerk/log.hpp"
#include "termclerk/utf8.hpp"

#include <nlohmann/json.hpp>
#include <sstream>

namespace termclerk {

std::string goal_worker_extra(const std::string& goal, int round, int max_rounds,
                              const std::string& extra_once) {
  std::ostringstream o;
  o << "## GOAL MODE (Worker)\n"
       "You are the Worker agent. Pursue this goal until the Reviewer accepts it:\n"
    << goal << "\n";
  if (!extra_once.empty()) {
    o << "\n[New user requirement — acknowledge once]:\n" << extra_once << "\n";
  }
  if (max_rounds <= 0)
    o << "\nRound " << round << " (unlimited max rounds).\n";
  else
    o << "\nRound " << round << " / " << max_rounds << ".\n";
  o << "Use tools and plan. Prefer call_agent for automatically decoupled "
       "subtasks of moderate size (not tiny, not the entire goal in one child).\n";
  if (round <= 1) {
    o << "FIRST ROUND: Outline a short plan, then execute. "
         "Whenever you finish a round (or claim the goal is done), your FINAL assistant "
         "message (no tool calls) MUST be a COMPLETE, self-contained summary for the "
         "Reviewer — they only see that last text, not full tool dumps. Include: what you "
         "did, key results, important paths/commands, and how to verify. Do not omit "
         "critical details.\n";
  } else {
    o << "When you believe the goal is complete (or at end of this round), write a clear "
         "FINAL summary that is complete enough for the Reviewer (what/results/paths/"
         "verification). Incomplete summaries will be rejected.\n";
  }
  return o.str();
}

std::string goal_first_turn_prompt(const std::string& goal) {
  std::ostringstream o;
  o << "Goal:\n"
    << (goal.empty() ? "(empty)" : goal)
    << "\n\n"
       "Start working on this goal now. First outline a short plan, then execute with tools.\n"
       "IMPORTANT: your FINAL assistant message this round (with no tool calls) must be a "
       "COMPLETE summary for the Reviewer — what you did, key outcomes, paths/commands, and "
       "how to verify. Do not leave important details only inside tool results.";
  return o.str();
}

std::string goal_reviewer_system() {
  return "You are a strict Reviewer simulating the user. "
         "Reply with JSON ONLY (no markdown fences): "
         "{\"done\":true|false,\"feedback\":\"...\"}. "
         "If done=false, feedback becomes the next Worker prompt.";
}

std::string goal_reviewer_user(const std::string& goal, const std::string& worker_summary) {
  std::ostringstream o;
  o << "Goal:\n"
    << goal << "\n\nWorker report:\n"
    << (worker_summary.empty() ? "(empty — Worker produced no final text)" : worker_summary)
    << "\n\nDecide if the goal is fully satisfied.";
  return o.str();
}

nlohmann::json parse_reviewer_json(const std::string& raw) {
  auto try_parse = [](const std::string& s) -> nlohmann::json {
    try {
      auto j = nlohmann::json::parse(s);
      if (j.is_object() && j.contains("done")) return j;
    } catch (...) {
    }
    return nlohmann::json{};
  };

  std::string s = raw;
  auto fence = s.find("```");
  if (fence != std::string::npos) {
    auto start = s.find('\n', fence);
    auto end = s.rfind("```");
    if (start != std::string::npos && end != std::string::npos && end > start) {
      auto j = try_parse(s.substr(start + 1, end - start - 1));
      if (!j.empty()) return j;
    }
  }
  auto j = try_parse(s);
  if (!j.empty()) return j;
  auto a = raw.find('{');
  auto b = raw.rfind('}');
  if (a != std::string::npos && b != std::string::npos && b > a) {
    j = try_parse(raw.substr(a, b - a + 1));
    if (!j.empty()) return j;
  }
  Logger::instance().warn("goal reviewer JSON parse failed: " + utf8::truncate_safe(raw, 120));
  return nlohmann::json{};
}

}  // namespace termclerk
