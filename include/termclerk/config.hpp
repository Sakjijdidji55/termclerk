#pragma once
#include <string>
#include <vector>

namespace termclerk {

struct ModelPreset {
  std::string id;
  std::string base_url;
  std::string api_key;
  std::string model;
  std::string reasoning_effort = "max";
  bool thinking = true;
};

struct SearchConfig {
  /** Preference: auto | bing | tavily | brave | baidu | sogou | wikipedia | duckduckgo | custom */
  std::string provider = "auto";
  std::string api_url;   // custom endpoint ({q} → GET, else POST {"query"})
  std::string api_key;   // custom Bearer key
  std::string bing_api_key;    // Azure Bing Web Search v7
  std::string tavily_api_key;  // https://api.tavily.com
  std::string brave_api_key;   // Brave Search API
  std::string searx_url;       // SearXNG base, e.g. https://searx.example/search
  int timeout_ms = 8000;       // per-provider HTTP timeout
  int total_timeout_ms = 28000;  // whole web_search budget
  bool follow_links = true;    // SERP → fetch top result pages
  int max_follow = 3;
};

struct Config {
  // API
  std::string api_key;
  std::string base_url = "https://api.deepseek.com";
  std::string model = "deepseek-v4-pro";
  std::string reasoning_effort = "max";  // high | max (mapped per DeepSeek docs)
  bool thinking_enabled = true;
  std::string agent_mode = "ultra";  // normal < high < ultra < max

  // Safety / workspace
  bool trust_mode = false;

  // Limits
  int context_limit = 128000;
  int tool_result_max_bytes = 12000;
  int write_max_bytes = 8000;       // soft cap per write call — force chunked writes
  int shell_timeout_sec = 120;
  int shell_output_max_bytes = 48000;  // cap captured stdout/stderr
  int goal_max_rounds = 100;  // 0 = unlimited; overwritten by apply_agent_mode()
  int compact_keep_rounds = 2;    // default /compact keep
  bool auto_compact = true;       // compress before LLM call near context_limit
  int auto_compact_pct = 85;      // trigger when usage >= this % of context_limit
  int delete_purge_hours = 24;
  int cleanup_interval_min = 30;

  // Multi-model / multimodal
  std::string vision_model;
  std::string worker_model;
  std::string reviewer_model;
  SearchConfig search;
  std::vector<ModelPreset> presets;
  std::string skillhub_url;  // optional remote skill index URL

  // UI
  bool markdown_links = true;
  bool richtext_enabled = true;
  std::string link_color = "soft_gray";
  std::string path_color = "soft_gray";
  // Markdown render colors (sober defaults — no rainbow headings)
  std::string md_text = "white";
  std::string md_heading = "white";
  std::string md_code = "soft_gray";
  std::string md_quote = "bright_black";
  std::string md_list = "soft_gray";
  std::string theme_user = "white";
  std::string theme_assistant = "white";
  std::string theme_thinking = "bright_black";
  std::string theme_tool = "orange";
  std::string theme_tool_result = "soft_gray";
  std::string theme_system = "bright_black";
  std::string theme_error = "red";
  std::string theme_brand = "soft_gray";
  bool mascot_anim = true;
  bool show_thinking = true;
  bool thinking_dim = true;
  bool hide_help_from_model = true;  // slash UI never in messages

  static Config& instance();
  std::string config_dir() const;
  std::string config_path() const;
  bool load();
  bool save() const;
  const ModelPreset* find_preset(const std::string& id) const;

  // Apply agent_mode → effort / goal rounds defaults
  void apply_agent_mode();
};

}  // namespace termclerk
