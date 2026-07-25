#include "termclerk/plan.hpp"

#include <mutex>

namespace termclerk {
namespace {

std::mutex g_plan_mu;
std::function<std::string()> g_plan_load;
std::function<void(const std::string&)> g_plan_save;

const char* status_mark(const std::string& st) {
  if (st == "done") return "[done]";
  if (st == "doing") return "[doing]";
  if (st == "cancelled") return "[cancel]";
  return "[wait]";  // pending
}

}  // namespace

nlohmann::json plan_to_json(const Plan& p) {
  nlohmann::json j;
  j["title"] = p.title;
  j["steps"] = nlohmann::json::array();
  for (auto& s : p.steps) {
    j["steps"].push_back({{"id", s.id}, {"title", s.title}, {"status", s.status}});
  }
  return j;
}

Plan plan_from_json(const nlohmann::json& j) {
  Plan p;
  p.title = j.value("title", "");
  if (j.contains("steps") && j["steps"].is_array()) {
    for (auto& s : j["steps"]) {
      PlanStep st;
      st.id = s.value("id", 0);
      st.title = s.value("title", "");
      st.status = s.value("status", "pending");
      p.steps.push_back(std::move(st));
    }
  }
  return p;
}

std::string plan_render(const Plan& p) {
  std::string out;
  out += "Plan";
  if (!p.title.empty()) out += " · " + p.title;
  out += "\n";
  if (p.steps.empty()) {
    out += "  (no steps yet)\n";
    return out;
  }
  int done = 0;
  for (auto& s : p.steps) {
    if (s.status == "done") ++done;
    out += "  ";
    out += status_mark(s.status);
    out += " ";
    out += std::to_string(s.id);
    out += ". ";
    out += s.title;
    out += "\n";
  }
  out += "  ── ";
  out += std::to_string(done);
  out += "/";
  out += std::to_string(p.steps.size());
  out += " done\n";
  return out;
}

std::string plan_format_result(const std::string& body) {
  size_t i = 0;
  while (i < body.size() && (body[i] == ' ' || body[i] == '\n' || body[i] == '\r' || body[i] == '\t'))
    ++i;
  if (i < body.size() && body[i] == '{') {
    try {
      return plan_render(plan_from_json(nlohmann::json::parse(body.substr(i))));
    } catch (...) {
    }
  }
  return body;
}

void set_plan_handlers(std::function<std::string()> load,
                       std::function<void(const std::string& json)> save) {
  std::lock_guard<std::mutex> g(g_plan_mu);
  g_plan_load = std::move(load);
  g_plan_save = std::move(save);
}

std::string plan_load_json() {
  std::lock_guard<std::mutex> g(g_plan_mu);
  if (!g_plan_load) return {};
  return g_plan_load();
}

void plan_save_json(const std::string& json) {
  std::function<void(const std::string&)> save;
  {
    std::lock_guard<std::mutex> g(g_plan_mu);
    save = g_plan_save;
  }
  if (save) save(json);
}

}  // namespace termclerk
