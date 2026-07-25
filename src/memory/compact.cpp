#include "termclerk/memory.hpp"

#include "termclerk/utf8.hpp"

#include <cstdio>
#include <sstream>
#include <unordered_set>

namespace termclerk {

static size_t bytes_of(const std::vector<Message>& msgs) {
  size_t n = 0;
  for (auto& m : msgs) {
    n += m.content.size();
    if (m.reasoning_content) n += m.reasoning_content->size();
    for (auto& t : m.tool_calls) n += t.arguments.size() + t.name.size();
  }
  return n;
}

ContextBreakdown measure_context(const std::string& system_prompt,
                                 const std::vector<Message>& messages,
                                 size_t tools_schema_bytes) {
  ContextBreakdown b;
  b.system_bytes = system_prompt.size();
  b.skill_bytes = 0;
  auto sp = system_prompt.find("## Skills");
  if (sp != std::string::npos) {
    b.skill_bytes = system_prompt.size() - sp;
    b.system_bytes = sp;
  }
  for (auto& m : messages) {
    if (m.role == "tool") {
      b.tool_bytes += m.content.size();
    } else if (m.role == "user") {
      b.user_bytes += m.content.size();
    } else if (m.role == "assistant") {
      b.asst_bytes += m.content.size();
      if (m.reasoning_content) b.asst_bytes += m.reasoning_content->size();
      for (auto& t : m.tool_calls) b.tool_bytes += t.arguments.size() + t.name.size();
    } else if (m.role == "system") {
      b.system_bytes += m.content.size();
    }
  }
  b.tools_schema_bytes = tools_schema_bytes;
  b.total_bytes =
      b.system_bytes + b.skill_bytes + b.tool_bytes + b.user_bytes + b.asst_bytes + b.tools_schema_bytes;
  double total = static_cast<double>(b.total_bytes);
  if (total < 1) total = 1;
  b.system_pct = 100.0 * b.system_bytes / total;
  b.skill_pct = 100.0 * b.skill_bytes / total;
  b.tool_pct = 100.0 * b.tool_bytes / total;
  b.user_pct = 100.0 * b.user_bytes / total;
  b.asst_pct = 100.0 * b.asst_bytes / total;
  b.schema_pct = 100.0 * b.tools_schema_bytes / total;
  return b;
}

std::string format_context_breakdown(const ContextBreakdown& b) {
  char buf[384];
  std::snprintf(buf, sizeof(buf),
                "context %zu bytes | sys %.1f%% (%zu)  skill %.1f%% (%zu)  tool %.1f%% (%zu)  "
                "user %.1f%% (%zu)  asst %.1f%% (%zu)  schema %.1f%% (%zu)",
                b.total_bytes, b.system_pct, b.system_bytes, b.skill_pct, b.skill_bytes, b.tool_pct,
                b.tool_bytes, b.user_pct, b.user_bytes, b.asst_pct, b.asst_bytes, b.schema_pct,
                b.tools_schema_bytes);
  return buf;
}

static std::string one_line_preview(const std::string& s, int maxb) {
  if (maxb < 16) maxb = 16;
  std::string t = utf8::truncate_safe(s, static_cast<size_t>(maxb));
  for (char& c : t) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  }
  return t;
}

CompactReport compact_messages(std::vector<Message>& messages, std::string& system_prompt,
                               const CompactOptions& opt) {
  CompactReport rep;
  rep.before_bytes = bytes_of(messages) + system_prompt.size();

  int keep_n = opt.tool_rounds_to_keep;
  if (keep_n < 0) keep_n = 0;
  int kept_max = opt.kept_tool_max_bytes;
  if (kept_max < 200) kept_max = 200;
  int stub_prev = opt.stub_preview_bytes;
  if (stub_prev < 0) stub_prev = 0;

  // Extract user facts (simple heuristic: keep last few user messages summarized)
  std::ostringstream facts;
  int user_kept = 0;
  for (auto it = messages.rbegin(); it != messages.rend() && user_kept < 5; ++it) {
    if (it->role == "user") {
      facts << "- " << utf8::truncate_safe(it->content, 400) << "\n";
      ++user_kept;
    }
  }
  rep.summary = facts.str();
  if (!rep.summary.empty()) {
    const std::string marker = "\n## Retained user facts\n";
    auto pos = system_prompt.find(marker);
    if (pos != std::string::npos) system_prompt.erase(pos);
    system_prompt += marker + rep.summary;
  }

  // Indices of tool messages to KEEP (last keep_n tool results, from the end)
  std::vector<size_t> tool_indices;
  for (size_t i = 0; i < messages.size(); ++i) {
    if (messages[i].role == "tool") tool_indices.push_back(i);
  }
  std::unordered_set<size_t> keep_idx;
  if (keep_n > 0 && !tool_indices.empty()) {
    size_t start = tool_indices.size() > static_cast<size_t>(keep_n)
                       ? tool_indices.size() - static_cast<size_t>(keep_n)
                       : 0;
    for (size_t k = start; k < tool_indices.size(); ++k) keep_idx.insert(tool_indices[k]);
  }

  // Also remember which tool_call ids belong to kept results (to keep their args a bit longer)
  std::unordered_set<std::string> keep_call_ids;
  for (size_t i : keep_idx) {
    if (!messages[i].tool_call_id.empty()) keep_call_ids.insert(messages[i].tool_call_id);
  }

  int stubbed = 0;
  int truncated_kept = 0;
  size_t tool_bytes_saved = 0;

  std::vector<Message> out;
  out.reserve(messages.size());
  for (size_t i = 0; i < messages.size(); ++i) {
    auto& m = messages[i];
    if (m.role == "tool") {
      const bool keep = keep_idx.count(i) > 0;
      Message stub = m;
      const size_t before = stub.content.size();
      std::string label = stub.name.empty() ? "tool" : stub.name;
      if (!keep) {
        // Drop bulk of old tool returns — main context hog
        std::string preview =
            stub_prev > 0 ? one_line_preview(stub.content, stub_prev) : std::string{};
        stub.content = "[compacted " + label + "]";
        if (!preview.empty()) stub.content += " " + preview;
        ++stubbed;
        if (before > stub.content.size()) tool_bytes_saved += before - stub.content.size();
      } else if (static_cast<int>(stub.content.size()) > kept_max) {
        stub.content = utf8::truncate_safe(stub.content, static_cast<size_t>(kept_max)) +
                       "\n…[truncated by compact, was " + std::to_string(before) + " bytes]";
        ++truncated_kept;
        if (before > stub.content.size()) tool_bytes_saved += before - stub.content.size();
      }
      out.push_back(std::move(stub));
      continue;
    }

    if (m.role == "assistant" && !m.tool_calls.empty()) {
      Message a = m;
      bool trimmed_args = false;
      for (auto& tc : a.tool_calls) {
        const bool keep_args = keep_call_ids.count(tc.id) > 0;
        const int arg_cap = keep_args ? std::max(kept_max, 800) : 240;
        if (static_cast<int>(tc.arguments.size()) > arg_cap) {
          size_t before = tc.arguments.size();
          tc.arguments = utf8::truncate_safe(tc.arguments, static_cast<size_t>(arg_cap)) +
                         "…[args compacted]";
          trimmed_args = true;
          if (before > tc.arguments.size()) tool_bytes_saved += before - tc.arguments.size();
        }
      }
      // Reasoning: leave alone unless deep compact (user-requested)
      if (opt.deep && !keep_call_ids.empty() && a.reasoning_content &&
          a.reasoning_content->size() > 600) {
        bool any_kept = false;
        for (auto& tc : a.tool_calls) {
          if (keep_call_ids.count(tc.id)) {
            any_kept = true;
            break;
          }
        }
        if (!any_kept) {
          size_t before = a.reasoning_content->size();
          *a.reasoning_content = utf8::truncate_safe(*a.reasoning_content, 400);
          if (before > a.reasoning_content->size())
            tool_bytes_saved += before - a.reasoning_content->size();
          (void)trimmed_args;
        }
      }
      out.push_back(std::move(a));
      continue;
    }

    // Pure assistant replies: only deep compact trims them (preserve chat + thinking by default)
    if (opt.deep && m.role == "assistant" && m.tool_calls.empty()) {
      Message stub = m;
      bool changed = false;
      if (m.content.size() > 2000) {
        stub.content = utf8::truncate_safe(m.content, 800);
        changed = true;
      }
      if (stub.reasoning_content && stub.reasoning_content->size() > 800) {
        *stub.reasoning_content = utf8::truncate_safe(*stub.reasoning_content, 400);
        changed = true;
      }
      out.push_back(changed ? std::move(stub) : m);
      continue;
    }

    out.push_back(m);
  }
  messages.swap(out);

  {
    std::ostringstream note;
    note << "compact tools: stubbed=" << stubbed << " truncated_kept=" << truncated_kept
         << " keep_last=" << keep_n << " deep=" << (opt.deep ? "1" : "0")
         << " saved≈" << tool_bytes_saved << "B\n";
    if (!rep.summary.empty()) note << rep.summary;
    rep.summary = note.str();
  }

  rep.after_bytes = bytes_of(messages) + system_prompt.size();
  auto b = measure_context(system_prompt, messages, 0);
  rep.system_pct = b.system_pct;
  rep.skill_pct = b.skill_pct;
  rep.tool_pct = b.tool_pct;
  rep.user_pct = b.user_pct;
  rep.asst_pct = b.asst_pct;
  return rep;
}

}  // namespace termclerk
