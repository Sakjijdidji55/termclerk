#include "termclerk/config.hpp"

#include "termclerk/log.hpp"
#include "termclerk/paths.hpp"

#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>

namespace termclerk {

Config& Config::instance() {
  static Config c;
  return c;
}

std::string Config::config_dir() const { return paths::to_utf8(paths::config_dir()); }
std::string Config::config_path() const {
  return paths::to_utf8(paths::config_dir() / "config.json");
}

void Config::apply_agent_mode() {
  // Progressive ladder — each mode fully sets thinking / effort / goal rounds.
  // goal_max_rounds == 0 means unlimited (/goal never stops on round count).
  if (agent_mode == "normal") {
    // Fast & cheap: no thinking chain
    thinking_enabled = false;
    reasoning_effort = "high";
    goal_max_rounds = 20;
  } else if (agent_mode == "high") {
    // Daily coding: thinking on, moderate effort
    thinking_enabled = true;
    reasoning_effort = "high";
    goal_max_rounds = 50;
  } else if (agent_mode == "max") {
    // Unrestricted: strongest, no /goal round cap
    thinking_enabled = true;
    reasoning_effort = "max";
    goal_max_rounds = 0;
  } else {
    // ultra (default): agent-grade effort with a finite /goal ceiling
    agent_mode = "ultra";
    thinking_enabled = true;
    reasoning_effort = "max";
    goal_max_rounds = 100;
  }
}

bool Config::load() {
  paths::ensure_dirs();
  std::ifstream in(paths::from_utf8(config_path()), std::ios::binary);
  if (!in) {
    if (const char* k = std::getenv("DEEPSEEK_API_KEY")) api_key = k;
    if (api_key.empty()) {
      if (const char* k = std::getenv("OPENAI_API_KEY")) api_key = k;
    }
    return false;
  }
  try {
    nlohmann::json j;
    in >> j;
    api_key = j.value("api_key", api_key);
    base_url = j.value("base_url", base_url);
    model = j.value("model", model);
    reasoning_effort = j.value("reasoning_effort", reasoning_effort);
    thinking_enabled = j.value("thinking_enabled", thinking_enabled);
    agent_mode = j.value("agent_mode", agent_mode);
    trust_mode = j.value("trust_mode", trust_mode);
    context_limit = j.value("context_limit", context_limit);
    tool_result_max_bytes = j.value("tool_result_max_bytes", tool_result_max_bytes);
    write_max_bytes = j.value("write_max_bytes", write_max_bytes);
    shell_timeout_sec = j.value("shell_timeout_sec", shell_timeout_sec);
    shell_output_max_bytes = j.value("shell_output_max_bytes", shell_output_max_bytes);
    goal_max_rounds = j.value("goal_max_rounds", goal_max_rounds);
    compact_keep_rounds = j.value("compact_keep_rounds", compact_keep_rounds);
    auto_compact = j.value("auto_compact", auto_compact);
    auto_compact_pct = j.value("auto_compact_pct", auto_compact_pct);
    delete_purge_hours = j.value("delete_purge_hours", delete_purge_hours);
    cleanup_interval_min = j.value("cleanup_interval_min", cleanup_interval_min);
    vision_model = j.value("vision_model", vision_model);
    worker_model = j.value("worker_model", worker_model);
    reviewer_model = j.value("reviewer_model", reviewer_model);
    skillhub_url = j.value("skillhub_url", skillhub_url);
    show_thinking = j.value("show_thinking", show_thinking);
    thinking_dim = j.value("thinking_dim", thinking_dim);
    markdown_links = j.value("markdown_links", markdown_links);
    richtext_enabled = j.value("richtext_enabled", richtext_enabled);
    link_color = j.value("link_color", link_color);
    path_color = j.value("path_color", path_color);
    md_text = j.value("md_text", md_text);
    md_heading = j.value("md_heading", md_heading);
    md_code = j.value("md_code", md_code);
    md_quote = j.value("md_quote", md_quote);
    md_list = j.value("md_list", md_list);
    theme_user = j.value("theme_user", theme_user);
    theme_assistant = j.value("theme_assistant", theme_assistant);
    theme_thinking = j.value("theme_thinking", theme_thinking);
    theme_tool = j.value("theme_tool", theme_tool);
    theme_tool_result = j.value("theme_tool_result", theme_tool_result);
    theme_system = j.value("theme_system", theme_system);
    theme_error = j.value("theme_error", theme_error);
    theme_brand = j.value("theme_brand", theme_brand);
    mascot_anim = j.value("mascot_anim", mascot_anim);
    hide_help_from_model = j.value("hide_help_from_model", hide_help_from_model);
    if (j.contains("search")) {
      search.provider = j["search"].value("provider", search.provider);
      search.api_url = j["search"].value("api_url", search.api_url);
      search.api_key = j["search"].value("api_key", search.api_key);
      search.bing_api_key = j["search"].value("bing_api_key", search.bing_api_key);
      search.tavily_api_key = j["search"].value("tavily_api_key", search.tavily_api_key);
      search.brave_api_key = j["search"].value("brave_api_key", search.brave_api_key);
      search.searx_url = j["search"].value("searx_url", search.searx_url);
      search.timeout_ms = j["search"].value("timeout_ms", search.timeout_ms);
      search.total_timeout_ms = j["search"].value("total_timeout_ms", search.total_timeout_ms);
      search.follow_links = j["search"].value("follow_links", search.follow_links);
      search.max_follow = j["search"].value("max_follow", search.max_follow);
      if (search.timeout_ms < 1000) search.timeout_ms = 1000;
      if (search.timeout_ms > 60000) search.timeout_ms = 60000;
      if (search.total_timeout_ms < 3000) search.total_timeout_ms = 3000;
      if (search.total_timeout_ms > 120000) search.total_timeout_ms = 120000;
      if (search.max_follow < 0) search.max_follow = 0;
      if (search.max_follow > 8) search.max_follow = 8;
      // legacy alias
      if (search.provider == "duckduckgo") { /* keep */ }
    }
    // Env overrides for search keys (do not overwrite non-empty config)
    if (const char* k = std::getenv("BING_API_KEY")) {
      if (search.bing_api_key.empty()) search.bing_api_key = k;
    }
    if (const char* k = std::getenv("TAVILY_API_KEY")) {
      if (search.tavily_api_key.empty()) search.tavily_api_key = k;
    }
    if (const char* k = std::getenv("BRAVE_API_KEY")) {
      if (search.brave_api_key.empty()) search.brave_api_key = k;
    }
    presets.clear();
    if (j.contains("presets") && j["presets"].is_array()) {
      for (auto& p : j["presets"]) {
        ModelPreset m;
        m.id = p.value("id", "");
        m.base_url = p.value("base_url", base_url);
        m.api_key = p.value("api_key", "");
        m.model = p.value("model", model);
        m.reasoning_effort = p.value("reasoning_effort", reasoning_effort);
        m.thinking = p.value("thinking", true);
        if (!m.id.empty()) presets.push_back(std::move(m));
      }
    }
    if (const char* k = std::getenv("DEEPSEEK_API_KEY")) {
      if (api_key.empty()) api_key = k;
    }
    if (const char* k = std::getenv("OPENAI_API_KEY")) {
      if (api_key.empty()) api_key = k;
    }
    return true;
  } catch (const std::exception& e) {
    Logger::instance().error(std::string("config load: ") + e.what());
    return false;
  }
}

bool Config::save() const {
  paths::ensure_dirs();
  nlohmann::json j;
  j["api_key"] = api_key;
  j["base_url"] = base_url;
  j["model"] = model;
  j["reasoning_effort"] = reasoning_effort;
  j["thinking_enabled"] = thinking_enabled;
  j["agent_mode"] = agent_mode;
  j["trust_mode"] = trust_mode;
  j["context_limit"] = context_limit;
  j["tool_result_max_bytes"] = tool_result_max_bytes;
  j["write_max_bytes"] = write_max_bytes;
  j["shell_timeout_sec"] = shell_timeout_sec;
  j["shell_output_max_bytes"] = shell_output_max_bytes;
  j["goal_max_rounds"] = goal_max_rounds;
  j["compact_keep_rounds"] = compact_keep_rounds;
  j["auto_compact"] = auto_compact;
  j["auto_compact_pct"] = auto_compact_pct;
  j["delete_purge_hours"] = delete_purge_hours;
  j["cleanup_interval_min"] = cleanup_interval_min;
  j["vision_model"] = vision_model;
  j["worker_model"] = worker_model;
  j["reviewer_model"] = reviewer_model;
  j["skillhub_url"] = skillhub_url;
  j["show_thinking"] = show_thinking;
  j["thinking_dim"] = thinking_dim;
  j["markdown_links"] = markdown_links;
  j["richtext_enabled"] = richtext_enabled;
  j["link_color"] = link_color;
  j["path_color"] = path_color;
  j["md_text"] = md_text;
  j["md_heading"] = md_heading;
  j["md_code"] = md_code;
  j["md_quote"] = md_quote;
  j["md_list"] = md_list;
  j["theme_user"] = theme_user;
  j["theme_assistant"] = theme_assistant;
  j["theme_thinking"] = theme_thinking;
  j["theme_tool"] = theme_tool;
  j["theme_tool_result"] = theme_tool_result;
  j["theme_system"] = theme_system;
  j["theme_error"] = theme_error;
  j["theme_brand"] = theme_brand;
  j["mascot_anim"] = mascot_anim;
  j["hide_help_from_model"] = hide_help_from_model;
  j["search"] = {{"provider", search.provider},
                 {"api_url", search.api_url},
                 {"api_key", search.api_key},
                 {"bing_api_key", search.bing_api_key},
                 {"tavily_api_key", search.tavily_api_key},
                 {"brave_api_key", search.brave_api_key},
                 {"searx_url", search.searx_url},
                 {"timeout_ms", search.timeout_ms},
                 {"total_timeout_ms", search.total_timeout_ms},
                 {"follow_links", search.follow_links},
                 {"max_follow", search.max_follow}};
  nlohmann::json arr = nlohmann::json::array();
  for (auto& p : presets) {
    arr.push_back({{"id", p.id},
                   {"base_url", p.base_url},
                   {"api_key", p.api_key},
                   {"model", p.model},
                   {"reasoning_effort", p.reasoning_effort},
                   {"thinking", p.thinking}});
  }
  j["presets"] = arr;
  auto path = paths::from_utf8(config_path());
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    Logger::instance().error("config save: cannot open " + config_path());
    return false;
  }
  out << j.dump(2);
  return static_cast<bool>(out);
}

const ModelPreset* Config::find_preset(const std::string& id) const {
  for (auto& p : presets) {
    if (p.id == id) return &p;
  }
  return nullptr;
}

}  // namespace termclerk
