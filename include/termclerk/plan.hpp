#pragma once
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace termclerk {

struct PlanStep {
  int id = 0;
  std::string title;
  std::string status;  // pending|doing|done|cancelled
};

struct Plan {
  std::string title;
  std::vector<PlanStep> steps;
};

nlohmann::json plan_to_json(const Plan& p);
Plan plan_from_json(const nlohmann::json& j);

/** Human checklist for TUI / tool result / /plan. */
std::string plan_render(const Plan& p);

/** If body is plan JSON, re-render as a checklist; otherwise return as-is. */
std::string plan_format_result(const std::string& body);

/** Persist hooks so the plan tool can load/save per active chat. */
void set_plan_handlers(std::function<std::string()> load,
                       std::function<void(const std::string& json)> save);

std::string plan_load_json();
void plan_save_json(const std::string& json);

}  // namespace termclerk
