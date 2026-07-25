#include "termclerk/repl.hpp"



#include "termclerk/config.hpp"

#include "termclerk/log.hpp"

#include "termclerk/paths.hpp"

#include "termclerk/version.hpp"



#include <iostream>

#include <string>

#include <vector>



namespace termclerk {



namespace {



bool parse_bool_line(const std::string& v) {

  return v == "1" || v == "true" || v == "y" || v == "Y" || v == "on";

}



int parse_int_clamped(const std::string& v, int lo, int hi, int fallback) {

  try {

    int n = std::stoi(v);

    if (n < lo) n = lo;

    if (n > hi) n = hi;

    return n;

  } catch (...) {

    return fallback;

  }

}



}  // namespace



void run_settings_ui() {

  auto& cfg = Config::instance();

  std::cout << "\n════ " << kAppName << " Settings ════\n";

  std::cout << "Leave blank to keep current value.\n\n";



  auto ask = [](const std::string& label, const std::string& cur) {

    std::cout << label << " [" << cur << "]: " << std::flush;

    std::string line;

    std::getline(std::cin, line);

    return line;

  };



  auto ask_bool = [&](const std::string& label, bool& field) {

    auto v = ask(label + " (0/1)", field ? "1" : "0");

    if (!v.empty()) field = parse_bool_line(v);

  };

  auto ask_int = [&](const std::string& label, int& field, int lo, int hi) {

    auto v = ask(label, std::to_string(field));

    if (!v.empty()) field = parse_int_clamped(v, lo, hi, field);

  };

  auto ask_str = [&](const std::string& label, std::string& field, bool secret = false) {

    std::string cur = field.empty() ? "(empty)" : (secret ? "****" : field);

    auto v = ask(label, cur);

    if (!v.empty()) field = (v == "(empty)" ? "" : v);

  };



  std::cout << "── API / Agent ──\n";

  ask_str("api_key", cfg.api_key, true);

  ask_str("base_url", cfg.base_url);

  ask_str("model", cfg.model);

  ask_str("agent_mode (normal|high|ultra|max)", cfg.agent_mode);

  ask_str("reasoning_effort (high|max)", cfg.reasoning_effort);

  ask_bool("thinking_enabled", cfg.thinking_enabled);

  ask_bool("trust_mode", cfg.trust_mode);



  std::cout << "\n── Limits ──\n";

  ask_int("context_limit", cfg.context_limit, 1000, 2000000);

  ask_int("tool_result_max_bytes", cfg.tool_result_max_bytes, 1000, 500000);

  ask_int("write_max_bytes", cfg.write_max_bytes, 500, 200000);

  ask_int("shell_timeout_sec", cfg.shell_timeout_sec, 1, 3600);

  ask_int("shell_output_max_bytes", cfg.shell_output_max_bytes, 1000, 2000000);

  ask_int("goal_max_rounds (0=unlimited)", cfg.goal_max_rounds, 0, 100000);

  ask_int("compact_keep_rounds", cfg.compact_keep_rounds, 0, 100);

  ask_bool("auto_compact", cfg.auto_compact);

  ask_int("auto_compact_pct (50-99)", cfg.auto_compact_pct, 50, 99);

  ask_int("delete_purge_hours", cfg.delete_purge_hours, 1, 8760);

  ask_int("cleanup_interval_min", cfg.cleanup_interval_min, 1, 1440);



  std::cout << "\n── Models ──\n";

  {

    auto v = ask("worker_model", cfg.worker_model.empty() ? cfg.model : cfg.worker_model);

    if (!v.empty()) cfg.worker_model = v;

    v = ask("reviewer_model", cfg.reviewer_model.empty() ? cfg.model : cfg.reviewer_model);

    if (!v.empty()) cfg.reviewer_model = v;

    ask_str("vision_model", cfg.vision_model);

  }



  std::cout << "\n── Search / Skills ──\n";

  ask_str("search.provider (auto|bing|tavily|brave|baidu|…)", cfg.search.provider);

  ask_str("search.api_url", cfg.search.api_url);

  ask_str("search.api_key", cfg.search.api_key, true);

  ask_str("search.bing_api_key", cfg.search.bing_api_key, true);

  ask_str("search.tavily_api_key", cfg.search.tavily_api_key, true);

  ask_str("search.brave_api_key", cfg.search.brave_api_key, true);

  ask_str("search.searx_url", cfg.search.searx_url);

  ask_int("search.timeout_ms", cfg.search.timeout_ms, 1000, 60000);

  ask_int("search.total_timeout_ms", cfg.search.total_timeout_ms, 3000, 120000);

  ask_bool("search.follow_links", cfg.search.follow_links);

  ask_int("search.max_follow", cfg.search.max_follow, 0, 8);

  ask_str("skillhub_url", cfg.skillhub_url);



  std::cout << "\n── UI / Theme ──\n";

  ask_bool("show_thinking", cfg.show_thinking);

  ask_bool("thinking_dim", cfg.thinking_dim);

  ask_bool("markdown_links", cfg.markdown_links);

  ask_bool("richtext_enabled", cfg.richtext_enabled);

  ask_str("link_color", cfg.link_color);

  ask_str("path_color", cfg.path_color);

  ask_str("md_text", cfg.md_text);

  ask_str("md_heading", cfg.md_heading);

  ask_str("md_code", cfg.md_code);

  ask_str("md_quote", cfg.md_quote);

  ask_str("md_list", cfg.md_list);

  ask_str("theme_user", cfg.theme_user);

  ask_str("theme_assistant", cfg.theme_assistant);

  ask_str("theme_thinking", cfg.theme_thinking);

  ask_str("theme_tool", cfg.theme_tool);

  ask_str("theme_tool_result", cfg.theme_tool_result);

  ask_str("theme_system", cfg.theme_system);

  ask_str("theme_error", cfg.theme_error);

  ask_str("theme_brand", cfg.theme_brand);

  ask_bool("mascot_anim", cfg.mascot_anim);

  ask_bool("hide_help_from_model", cfg.hide_help_from_model);



  std::cout << "\nAdd model preset? (y/N): " << std::flush;

  std::string yn;

  std::getline(std::cin, yn);

  if (!yn.empty() && (yn[0] == 'y' || yn[0] == 'Y')) {

    ModelPreset p;

    p.id = ask("preset id", "my-model");

    p.base_url = ask("preset base_url", cfg.base_url);

    if (p.base_url.empty()) p.base_url = cfg.base_url;

    p.api_key = ask("preset api_key", "");

    p.model = ask("preset model", cfg.model);

    p.reasoning_effort = ask("preset effort", cfg.reasoning_effort);

    auto th = ask("preset thinking (0/1)", p.thinking ? "1" : "0");

    if (!th.empty()) p.thinking = parse_bool_line(th);

    if (!p.id.empty()) cfg.presets.push_back(p);

  }



  cfg.apply_agent_mode();

  if (cfg.save())

    std::cout << "Saved to " << cfg.config_path() << "\n";

  else

    std::cout << "Failed to save config\n";

}



}  // namespace termclerk

