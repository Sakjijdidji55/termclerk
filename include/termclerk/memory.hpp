#pragma once
#include <string>
#include <vector>

#include "termclerk/llm.hpp"

namespace termclerk {

struct CompactOptions {
  int tool_rounds_to_keep = 2;      // 0 = stub ALL tool results
  int kept_tool_max_bytes = 1500;   // even kept recent tools are truncated to this
  int stub_preview_bytes = 100;     // short preview left inside stubbed tools
  bool keep_skill_defs = true;
  bool keep_tool_defs = true;
  // When false (default / auto_compact): only compress tool returns & tool_call args.
  // When true (/compact deep): also trim long pure assistant replies and reasoning.
  bool deep = false;
};

struct CompactReport {
  size_t before_bytes = 0;
  size_t after_bytes = 0;
  double system_pct = 0;
  double skill_pct = 0;
  double tool_pct = 0;
  double user_pct = 0;
  double asst_pct = 0;
  std::string summary;  // facts retained into system
};

/** Byte-based context mix (UI / model payload). Skills ≈ "## Skills" section of system. */
struct ContextBreakdown {
  size_t total_bytes = 0;
  size_t system_bytes = 0;   // system without skill section
  size_t skill_bytes = 0;
  size_t tool_bytes = 0;     // tool role results + tool_call args
  size_t user_bytes = 0;
  size_t asst_bytes = 0;
  size_t tools_schema_bytes = 0;  // OpenAI tools JSON (optional)
  double system_pct = 0;
  double skill_pct = 0;
  double tool_pct = 0;
  double user_pct = 0;
  double asst_pct = 0;
  double schema_pct = 0;
};

ContextBreakdown measure_context(const std::string& system_prompt,
                                 const std::vector<Message>& messages,
                                 size_t tools_schema_bytes = 0);
std::string format_context_breakdown(const ContextBreakdown& b);

// Compress messages in-place. Never compresses skill/tool *definitions* in system.
// Only compresses tool call records / results and redundant assistant chatter.
CompactReport compact_messages(std::vector<Message>& messages, std::string& system_prompt,
                               const CompactOptions& opt);

}  // namespace termclerk
