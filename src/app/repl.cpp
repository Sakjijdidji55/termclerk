#include "termclerk/repl.hpp"

#include "termclerk/config.hpp"
#include "termclerk/log.hpp"
#include "termclerk/memory.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/plan.hpp"
#include "termclerk/slash.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/tui.hpp"
#include "termclerk/utf8.hpp"
#include "termclerk/version.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef TERMCLERK_WINDOWS
#include <windows.h>
#endif

namespace termclerk {

extern SkillLoader* g_skill_loader;

namespace {

struct OverlaySource {
  std::string chat_id;
  std::string chat_title;
  void clear() {
    chat_id.clear();
    chat_title.clear();
  }
  void set(std::string id, std::string title) {
    chat_id = std::move(id);
    chat_title = std::move(title);
  }
};

// MinGW/winpthread: non-trivial thread_local (std::string members) can AV on first touch
// from std::thread. TLS holds only a unique_ptr (zero-init); object lives on the heap.
thread_local std::unique_ptr<OverlaySource> g_overlay_ptr;

OverlaySource& overlay_src() {
  if (!g_overlay_ptr) g_overlay_ptr = std::make_unique<OverlaySource>();
  return *g_overlay_ptr;
}

bool title_is_placeholder(const std::string& title, const std::string& id) {
  if (title.empty() || title == id) return true;
  return title == "chat" || title == "goal" || title == "eval-parent" || title == "new";
}

/** Human-readable token count: 8456 → "8.46k", 999 → "999". */
std::string format_tokens_k(int n) {
  if (n < 0) n = 0;
  if (n < 1000) return std::to_string(n);
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.2fk", n / 1000.0);
  return buf;
}

std::string auto_title_from_prompt(const std::string& prompt) {
  std::string t = prompt;
  while (!t.empty() && (t[0] == ' ' || t[0] == '\t')) t.erase(0, 1);
  auto nl = t.find('\n');
  if (nl != std::string::npos) t = t.substr(0, nl);
  while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\r')) t.pop_back();
  if (t.empty()) return {};
  if (t[0] == '/') {
    auto sp = t.find(' ');
    if (sp != std::string::npos) t = t.substr(0, std::min(sp + 24, t.size()));
  }
  while ((int)utf8::display_width(t) > 40 && t.size() > 4)
    t.resize(utf8::prev_cp(t, t.size()));
  return t;
}

}  // namespace

enum class LineKind {
  System,
  User,
  Assistant,
  Thinking,
  ToolCall,    // invoke — independent per tool
  ToolResult,  // outcome — paired visually under its call
  Error
};

struct UiLine {
  LineKind kind = LineKind::System;
  std::string text;
};

enum class OverlayMode { None, Settings, Chats, AskUser, Confirm, Completions };

struct AppState {
  std::mutex mu;
  std::condition_variable cv;  // wait with mu: ask_done / confirm_done / quit wakes
  std::vector<UiLine> lines;
  int scroll = 0;  // lines from bottom (0 = pinned to latest)
  int scroll_max = 0;  // max scroll so viewport always has content when possible
  std::string status = "ready";
  bool running = false;  // true if ANY chat job is running (drives header anim)
  int anim_frame = 0;
  std::string tool_anim;
  std::string active_tool;  // latest / primary name; tool_anim rebuilt each frame
  int active_tool_count = 0;
  std::string running_agents;  // e.g. "a5, a8, c2" for status strip
  std::string chat_id;
  std::string chat_title;
  std::string model;
  AgentStats stats{};
  // Context mix % (bytes) for status bar — updated on Usage / /context
  double ctx_sys_pct = 0, ctx_skill_pct = 0, ctx_tool_pct = 0, ctx_user_pct = 0, ctx_asst_pct = 0,
         ctx_schema_pct = 0;
  bool think_hidden = false;
  uint64_t ui_epoch = 1;  // bump to request redraw

  // overlays
  OverlayMode overlay = OverlayMode::None;
  tui::OverlayFrame ov;
  std::string confirm_path;
  std::string confirm_action;
  bool confirm_result = false;
  bool confirm_done = false;
  std::string ask_result;
  bool ask_done = false;
  int ask_opt_min = 1;  // first selectable option line in AskUser overlay
  int confirm_opt_min = 0;  // first selectable option line in Confirm overlay
  nlohmann::json ask_spec;

  // Mouse text selection (screen cell coords)
  bool sel_on = false;
  bool sel_dragging = false;
  int sel_r0 = 0, sel_c0 = 0, sel_r1 = 0, sel_c1 = 0;
  int transcript_top = 0;
  int transcript_bottom = 0;  // exclusive

  // settings fields
  std::vector<std::pair<std::string, std::string>> settings_fields;
  std::vector<std::pair<std::string, std::string>> settings_main_fields;  // cached while in subpages
  int settings_focus = 0;
  tui::InputBuffer settings_edit;
  bool settings_editing = false;
  enum class SettingsPage { Main, Presets, PresetEdit };
  SettingsPage settings_page = SettingsPage::Main;
  std::vector<ModelPreset> draft_presets;
  int preset_edit_index = -1;  // index into draft_presets; -1 = new

  // splash page (full-screen brand intro)
  bool splash = true;
  std::chrono::steady_clock::time_point splash_start{};
  bool boot_ready = false;
  std::string boot_status = "starting…";
  int boot_pct = 0;

  // exit farewell (after persist)
  bool exiting = false;
  std::chrono::steady_clock::time_point exit_start{};
  std::string exit_status = "saving…";

  void bump() { ++ui_epoch; }
};

static tui::Style style_for(LineKind k) {
  using tui::Color;
  const auto& cfg = Config::instance();
  tui::Style s;
  switch (k) {
    case LineKind::User:
      s.fg = tui::color_from_name(cfg.theme_user, Color::BrightYellow);
      s.bold = true;
      break;
    case LineKind::Assistant:
      s.fg = tui::color_from_name(cfg.theme_assistant, Color::BrightWhite);
      break;
    case LineKind::Thinking:
      s.fg = tui::color_from_name(cfg.theme_thinking, Color::BrightBlack);
      s.dim = true;
      break;
    case LineKind::ToolCall:
      s.fg = tui::color_from_name(cfg.theme_tool, Color::Orange);
      break;
    case LineKind::ToolResult:
      s.fg = tui::color_from_name(cfg.theme_tool_result, Color::SoftGray);
      break;
    case LineKind::Error:
      s.fg = tui::color_from_name(cfg.theme_error, Color::BrightRed);
      break;
    case LineKind::System:
      s.fg = tui::color_from_name(cfg.theme_system, Color::BrightBlack);
      s.dim = true;
      break;
  }
  return s;
}

/** Visual block id for spacing between transcript sections. */
static int block_id(LineKind k) {
  switch (k) {
    case LineKind::User: return 1;
    case LineKind::Thinking: return 2;
    case LineKind::Assistant: return 3;
    case LineKind::ToolCall: return 4;
    case LineKind::ToolResult: return 5;
    case LineKind::System: return 6;
    case LineKind::Error: return 7;
  }
  return 0;
}

static std::string format_bytes_short(size_t n) {
  if (n < 1000) return std::to_string(n) + "B";
  char buf[32];
  if (n < 10000)
    std::snprintf(buf, sizeof(buf), "%.1fkB", n / 1000.0);
  else
    std::snprintf(buf, sizeof(buf), "%.0fkB", n / 1000.0);
  return buf;
}

/** Multi-line tool call card body: name + key parameters (never raw JSON blob). */
static std::vector<std::string> tool_call_card_lines(const std::string& name,
                                                     const std::string& args_json) {
  std::vector<std::string> lines;
  lines.push_back(name.empty() ? "tool" : name);
  if (args_json.empty()) return lines;
  try {
    auto j = nlohmann::json::parse(args_json);
    auto add_str = [&](const char* key, size_t maxn) {
      if (!j.contains(key)) return;
      std::string v;
      if (j[key].is_string())
        v = j[key].get<std::string>();
      else if (j[key].is_number() || j[key].is_boolean())
        v = j[key].dump();
      else if (j[key].is_array())
        v = "[" + std::to_string(j[key].size()) + " items]";
      else
        return;
      v = utf8::truncate_safe(v, maxn);
      // Collapse whitespace for display
      for (char& ch : v) {
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
      }
      lines.push_back(std::string(key) + ": " + v);
    };
    if (name == "shell") {
      add_str("command", 200);
      add_str("timeout_sec", 16);
    } else if (name == "call_agent") {
      add_str("title", 80);
      add_str("task", 220);
      add_str("model", 40);
    } else if (name == "plan") {
      add_str("title", 80);
      if (j.contains("steps") && j["steps"].is_array()) {
        int n = 0;
        for (auto& s : j["steps"]) {
          if (n >= 8) {
            lines.push_back("steps: … +" + std::to_string(j["steps"].size() - 8) + " more");
            break;
          }
          std::string t = s.is_string() ? s.get<std::string>() : s.dump();
          lines.push_back("step " + std::to_string(n + 1) + ": " + utf8::truncate_safe(t, 100));
          ++n;
        }
      }
      if (j.contains("update") && j["update"].is_object()) {
        lines.push_back("update: #" + std::to_string(j["update"].value("id", 0)) + " → " +
                        j["update"].value("status", "done"));
      }
    } else if (name == "write" || name == "edit" || name == "read") {
      add_str("path", 160);
      add_str("lines", 32);
      if (name == "write" || name == "edit") {
        if (j.contains("content") && j["content"].is_string())
          lines.push_back("content: " +
                          utf8::truncate_safe(j["content"].get<std::string>(), 120) +
                          " (" + format_bytes_short(j["content"].get<std::string>().size()) + ")");
        add_str("old_string", 80);
        add_str("new_string", 80);
      }
    } else {
      // Generic: surface common keys
      for (const char* key : {"path", "pattern", "query", "command", "glob", "url", "prompt",
                              "action", "start", "end", "append"}) {
        add_str(key, 140);
      }
      if (lines.size() == 1) {
        // Fallback: show a few top-level keys
        int shown = 0;
        for (auto it = j.begin(); it != j.end() && shown < 4; ++it) {
          if (it.value().is_object() || it.value().is_array()) continue;
          std::string v = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
          lines.push_back(it.key() + ": " + utf8::truncate_safe(v, 100));
          ++shown;
        }
      }
    }
  } catch (...) {
    std::string raw = utf8::truncate_safe(args_json, 160);
    if (!raw.empty()) lines.push_back("args: " + raw);
  }
  return lines;
}

static void append_message_to_transcript(std::vector<UiLine>& out, const Message& m) {
  auto push_text = [&](LineKind kind, const std::string& text) {
    if (text.empty()) return;
    size_t i = 0;
    while (i <= text.size()) {
      size_t n = text.find('\n', i);
      UiLine row;
      row.kind = kind;
      row.text = n == std::string::npos ? text.substr(i) : text.substr(i, n - i);
      out.push_back(std::move(row));
      if (n == std::string::npos) break;
      i = n + 1;
    }
  };
  if (m.role == "user") {
    push_text(LineKind::User, m.content);
    return;
  }
  if (m.role == "assistant") {
    if (m.reasoning_content && !m.reasoning_content->empty())
      push_text(LineKind::Thinking, *m.reasoning_content);
    if (!m.content.empty()) push_text(LineKind::Assistant, m.content);
    // Each tool call is its own card (name + params); results arrive as tool messages
    for (auto& tc : m.tool_calls) {
      if (tc.name.empty()) continue;
      for (auto& row : tool_call_card_lines(tc.name, tc.arguments))
        push_text(LineKind::ToolCall, row);
    }
    return;
  }
  if (m.role == "tool") {
    std::string name = m.name.empty() ? "tool" : m.name;
    if (name == "plan") {
      std::string body = plan_format_result(m.content);
      push_text(LineKind::ToolResult, "plan");
      size_t i = 0;
      int nlines = 0;
      while (i < body.size() && nlines < 40) {
        size_t n = body.find('\n', i);
        std::string row = n == std::string::npos ? body.substr(i) : body.substr(i, n - i);
        // Keep blank separator lines inside the checklist
        push_text(LineKind::ToolResult, row.empty() ? " " : row);
        ++nlines;
        if (n == std::string::npos) break;
        i = n + 1;
      }
      return;
    }
    std::string head = name + "  ·  " + format_bytes_short(m.content.size());
    push_text(LineKind::ToolResult, head);
    const bool rich = (name == "shell" || name == "git_diff" || name == "read" ||
                       name == "grep" || name == "glob" || name == "web_search");
    std::string prev = utf8::truncate_safe(m.content, rich ? 1200 : 240);
    size_t i = 0;
    int nlines = 0;
    const int max_lines = rich ? 16 : 4;
    while (i < prev.size() && nlines < max_lines) {
      size_t n = prev.find('\n', i);
      std::string row = n == std::string::npos ? prev.substr(i) : prev.substr(i, n - i);
      if (!row.empty()) push_text(LineKind::ToolResult, row);
      ++nlines;
      if (n == std::string::npos) break;
      i = n + 1;
    }
    if (m.content.size() > prev.size()) push_text(LineKind::ToolResult, "…");
    return;
  }
  if (m.role == "system") push_text(LineKind::System, m.content);
}

static void rebuild_transcript_from_messages(AppState& st, const std::vector<Message>& msgs) {
  std::vector<UiLine> transcript;
  for (auto& m : msgs) append_message_to_transcript(transcript, m);
  std::lock_guard<std::mutex> g(st.mu);
  st.lines = std::move(transcript);
  st.scroll = 0;
  st.bump();
}

static void append_line(AppState& st, LineKind k, const std::string& t) {
  std::lock_guard<std::mutex> g(st.mu);
  size_t i = 0;
  while (i <= t.size()) {
    size_t n = t.find('\n', i);
    UiLine L;
    L.kind = k;
    L.text = n == std::string::npos ? t.substr(i) : t.substr(i, n - i);
    st.lines.push_back(std::move(L));
    if (n == std::string::npos) break;
    i = n + 1;
  }
  st.bump();
}

static void append_tool_call_card(AppState& st, const std::string& name, const std::string& args,
                                  const std::string& label_prefix = {}) {
  auto lines = tool_call_card_lines(name, args);
  if (!label_prefix.empty() && !lines.empty()) lines[0] = label_prefix + lines[0];
  for (auto& L : lines) append_line(st, LineKind::ToolCall, L);
}

static void append_stream(AppState& st, LineKind k, const std::string& chunk) {
  if (chunk.empty()) return;
  std::lock_guard<std::mutex> g(st.mu);
  size_t i = 0;
  while (i < chunk.size()) {
    size_t n = chunk.find('\n', i);
    std::string part = (n == std::string::npos) ? chunk.substr(i) : chunk.substr(i, n - i);
    if (!st.lines.empty() && st.lines.back().kind == k) {
      st.lines.back().text += part;
    } else {
      UiLine L;
      L.kind = k;
      L.text = part;
      st.lines.push_back(std::move(L));
    }
    if (n == std::string::npos) break;
    UiLine L;
    L.kind = k;
    L.text = "";
    st.lines.push_back(std::move(L));
    i = n + 1;
  }
  st.bump();
}

/** After a turn: if UI has no Assistant text, paint content or reasoning. */
static void ensure_reply_visible(AppState& st, const AgentLoop& agent) {
  std::string content, reasoning;
  auto snap = agent.messages_snapshot();
  for (auto it = snap.rbegin(); it != snap.rend(); ++it) {
    if (it->role != "assistant") continue;
    content = it->content;
    if (it->reasoning_content) reasoning = *it->reasoning_content;
    break;
  }
  bool has_asst = false;
  bool has_thinking = false;
  bool think_hidden = false;
  {
    std::lock_guard<std::mutex> g(st.mu);
    think_hidden = st.think_hidden;
    for (int i = (int)st.lines.size() - 1; i >= 0; --i) {
      auto& L = st.lines[(size_t)i];
      if (L.kind == LineKind::User) break;
      if (L.kind == LineKind::Assistant && !L.text.empty()) has_asst = true;
      if (L.kind == LineKind::Thinking && !L.text.empty()) has_thinking = true;
    }
  }
  if (has_asst) return;
  if (!content.empty()) {
    append_line(st, LineKind::Assistant, content);
    return;
  }
  if (!reasoning.empty()) {
    // Thinking already on screen — don't duplicate; if hidden/missing, promote as answer
    if (has_thinking && !think_hidden) return;
    append_line(st, LineKind::Assistant, reasoning);
    return;
  }
  append_line(st, LineKind::System, "(empty model response — check API / thinking settings)");
}

static void append_tool_result_preview(AppState& st, const std::string& name,
                                       const std::string& body,
                                       const std::string& label_prefix = {}) {
  auto with_prefix = [&](const std::string& s) {
    return label_prefix.empty() ? s : (label_prefix + s);
  };
  if (name == "plan") {
    std::string text = plan_format_result(body);
    append_line(st, LineKind::ToolResult, with_prefix("plan"));
    size_t i = 0;
    int nlines = 0;
    while (i <= text.size() && nlines < 40) {
      size_t n = text.find('\n', i);
      std::string row = n == std::string::npos ? text.substr(i) : text.substr(i, n - i);
      append_line(st, LineKind::ToolResult, row.empty() ? " " : row);
      ++nlines;
      if (n == std::string::npos) break;
      i = n + 1;
    }
    return;
  }
  std::string tag;
  if (name == "call_agent") {
    auto p = body.find('`');
    if (p != std::string::npos) {
      auto q = body.find('`', p + 1);
      if (q != std::string::npos && q > p + 1) tag = body.substr(p + 1, q - p - 1);
    }
  }
  std::string head = name;
  if (!tag.empty()) head += " → " + tag;
  head += "  ·  " + format_bytes_short(body.size());
  append_line(st, LineKind::ToolResult, with_prefix(head));

  // Shell / write output is what the user actually needs — show more of it
  const bool rich = (name == "shell" || name == "git_diff" || name == "read" ||
                     name == "grep" || name == "glob" || name == "web_search");
  const size_t max_bytes = rich ? 1200 : 280;
  const int max_lines = rich ? 16 : 5;
  std::string prev = utf8::truncate_safe(body, max_bytes);
  size_t i = 0;
  int nlines = 0;
  while (i < prev.size() && nlines < max_lines) {
    size_t n = prev.find('\n', i);
    std::string row = n == std::string::npos ? prev.substr(i) : prev.substr(i, n - i);
    if (!row.empty()) append_line(st, LineKind::ToolResult, row);
    ++nlines;
    if (n == std::string::npos) break;
    i = n + 1;
  }
  if (body.size() > prev.size()) append_line(st, LineKind::ToolResult, "…");
}

/** Best-effort text for clipboard: last assistant, else last tool card, else recent lines. */
static std::string collect_copy_text(AppState& st) {
  std::lock_guard<std::mutex> g(st.mu);
  auto join_kind = [&](LineKind want) -> std::string {
    std::string last;
    for (int i = (int)st.lines.size() - 1; i >= 0; --i) {
      if (st.lines[(size_t)i].kind != want) {
        if (!last.empty()) break;
        continue;
      }
      last = st.lines[(size_t)i].text + (last.empty() ? "" : "\n") + last;
    }
    return last;
  };
  std::string asst = join_kind(LineKind::Assistant);
  if (!asst.empty()) return asst;
  std::string tools = join_kind(LineKind::ToolResult);
  if (tools.empty()) tools = join_kind(LineKind::ToolCall);
  if (!tools.empty()) return tools;
  // Fallback: everything after last User line
  std::string out;
  int start = 0;
  for (int i = (int)st.lines.size() - 1; i >= 0; --i) {
    if (st.lines[(size_t)i].kind == LineKind::User) {
      start = i + 1;
      break;
    }
  }
  for (int i = start; i < (int)st.lines.size(); ++i) {
    auto k = st.lines[(size_t)i].kind;
    if (k == LineKind::System) continue;
    if (!out.empty()) out += "\n";
    out += st.lines[(size_t)i].text;
  }
  return out;
}

static bool copy_text_to_clipboard(const std::string& text) {
  if (text.empty()) return false;
#ifdef TERMCLERK_WINDOWS
  int wlen = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  if (wlen <= 0) return false;
  HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)wlen * sizeof(wchar_t));
  if (!h) return false;
  auto* w = (wchar_t*)GlobalLock(h);
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, w, wlen);
  GlobalUnlock(h);
  HWND wnd = GetConsoleWindow();
  if (!OpenClipboard(wnd ? wnd : nullptr)) {
    GlobalFree(h);
    return false;
  }
  EmptyClipboard();
  SetClipboardData(CF_UNICODETEXT, h);
  CloseClipboard();
  return true;
#else
  (void)text;
  return false;
#endif
}

static std::vector<std::string> wrap_text(const std::string& text, int width) {
  std::vector<std::string> out;
  if (width < 8) width = 8;
  size_t i = 0;
  while (i < text.size()) {
    size_t w = 0, j = i, last = i;
    while (j < text.size()) {
      size_t n = utf8::next_cp(text, j);
      size_t cw = utf8::display_width(std::string_view(text.data() + j, n - j));
      if (w + cw > (size_t)width) break;
      w += cw;
      last = n;
      j = n;
    }
    if (last == i) last = utf8::next_cp(text, i);
    out.push_back(text.substr(i, last - i));
    i = last;
  }
  if (out.empty()) out.push_back("");
  return out;
}

static std::string fit_display(const std::string& s, int width) {
  if (width < 1) return "";
  if ((int)utf8::display_width(s) <= width) return s;
  std::string out = s;
  while (!out.empty() && (int)utf8::display_width(out) > width)
    out.resize(utf8::prev_cp(out, out.size()));
  return out;
}

static std::string pad_display(const std::string& s, int width) {
  std::string t = fit_display(s, width);
  int dw = (int)utf8::display_width(t);
  if (dw < width) t.append((size_t)(width - dw), ' ');
  return t;
}

static void render_app(tui::Screen& scr, AppState& st, tui::InputBuffer& input,
                       const std::vector<const SlashCmd*>* comps, int comp_sel, int& caret_row_out,
                       int& caret_col_out) {
  const int rows = scr.rows();
  const int cols = scr.cols();
  scr.clear();

  // Short lock: copy state so the agent thread can keep appending stream tokens
  std::vector<UiLine> lines;
  int scroll = 0;
  bool running = false;
  bool think_hidden = false;
  bool splash = false;
  int anim_frame = 0;
  std::string chat_id, chat_title, model, status, tool_anim, boot_status;
  int boot_pct = -1;
  std::chrono::steady_clock::time_point splash_start{};
  AgentStats stats{};
  double ctx_sys = 0, ctx_skill = 0, ctx_tool = 0, ctx_user = 0, ctx_asst = 0, ctx_schema = 0;
  OverlayMode overlay = OverlayMode::None;
  tui::OverlayFrame ov;
  {
    std::lock_guard<std::mutex> g(st.mu);
    splash = st.splash;
    splash_start = st.splash_start;
    boot_status = st.boot_status;
    boot_pct = st.boot_pct;
    anim_frame = st.anim_frame;
    if (!splash) {
      lines = st.lines;
      scroll = st.scroll;
      running = st.running;
      think_hidden = st.think_hidden;
      chat_id = st.chat_id;
      chat_title = st.chat_title;
      model = st.model;
      status = st.status;
      tool_anim = st.tool_anim;
      stats = st.stats;
      ctx_sys = st.ctx_sys_pct;
      ctx_skill = st.ctx_skill_pct;
      ctx_tool = st.ctx_tool_pct;
      ctx_user = st.ctx_user_pct;
      ctx_asst = st.ctx_asst_pct;
      ctx_schema = st.ctx_schema_pct;
      overlay = st.overlay;
      ov = st.ov;
    }
  }

  if (splash) {
    int ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - splash_start)
                 .count();
    tui::draw_splash_page(scr, anim_frame, ms, boot_status, boot_pct);
    caret_row_out = rows - 1;
    caret_col_out = 0;
    return;
  }

  // Fixed chrome: brand + workspace guide + ghost + sep + input + status
  constexpr int kGuide = 1;
  constexpr int kGhost = 1;
  constexpr int kSep = 1;
  constexpr int kStatus = 1;
  constexpr int kInputMin = 2;
  const int kInputMax = std::max(kInputMin, std::min(10, rows / 3));
  const int status_row = rows - 1;
  // Measure wrapped input first so the composer can grow with newlines / long lines
  int in_cr = 0, in_cc = 0;
  auto in_lines_all = input.wrapped(std::max(8, cols - 4), in_cr, in_cc);
  int input_h = (int)in_lines_all.size();
  if (input_h < kInputMin) input_h = kInputMin;
  if (input_h > kInputMax) input_h = kInputMax;
  const int input_top = rows - kStatus - input_h;
  const int sep_row = input_top - kSep;
  const int ghost_row = sep_row - kGhost;

  // Chat identity for chrome: id + short title so user always knows which conversation
  std::string chat_label = chat_id;
  if (!chat_title.empty() && chat_title != chat_id) {
    std::string t = chat_title;
    while ((int)utf8::display_width(t) > 28 && t.size() > 4)
      t.resize(utf8::prev_cp(t, t.size()));
    chat_label += "·" + t;
  }

  int transcript_top =
      tui::draw_brand_header(scr, anim_frame, running, chat_label, model, status, tool_anim);

  // Fixed workspace guide under brand rule (always visible)
  {
    tui::Style gs{tui::Color::BrightBlack};
    gs.dim = true;
    scr.fill_row(transcript_top, {});
    std::string guide = "  workspace: " + paths::to_utf8(paths::workspace()) + " · /help";
    while ((int)utf8::display_width(guide) > cols && guide.size() > 12) {
      guide.resize(utf8::prev_cp(guide, guide.size()));
    }
    scr.put(transcript_top, 0, guide, gs);
  }
  transcript_top += kGuide;
  const int transcript_h = std::max(1, ghost_row - transcript_top);

  // Transcript
  struct FlatRow {
    std::vector<std::pair<tui::Style, std::string>> spans;
  };
  std::vector<FlatRow> flat;

  auto push_tool_flat = [&](const std::string& icon, const std::vector<std::string>& body_lines,
                            tui::Style head_style, tui::Style body_style) {
    if (!flat.empty()) flat.push_back({});
    if (body_lines.empty()) {
      flat.push_back({{{head_style, icon}}});
      return;
    }
    // First line: icon + text; following lines indented (no box borders)
    {
      FlatRow row;
      row.spans.push_back({head_style, icon + " "});
      row.spans.push_back({body_style, body_lines[0]});
      flat.push_back(std::move(row));
    }
    const int indent_w = (int)utf8::display_width(icon) + 1;
    std::string pad(static_cast<size_t>(std::max(0, indent_w)), ' ');
    for (size_t i = 1; i < body_lines.size(); ++i) {
      for (auto& wr : wrap_text(body_lines[i], std::max(8, cols - indent_w - 1))) {
        FlatRow row;
        row.spans.push_back({body_style, pad + wr});
        flat.push_back(std::move(row));
      }
    }
  };

  // While agent is running: plain-wrap Thinking + latest Assistant for instant stream paint
  int last_asst = -1;
  for (int i = (int)lines.size() - 1; i >= 0; --i) {
    if (lines[(size_t)i].kind == LineKind::Assistant) {
      last_asst = i;
      break;
    }
  }

  int prev_block = 0;

  for (int li = 0; li < (int)lines.size(); ++li) {
    auto& L = lines[(size_t)li];
    if (L.kind == LineKind::Thinking && think_hidden) continue;

    const int cur_block = block_id(L.kind);
    // Breathing room between sections — tool cards manage their own gaps
    if (prev_block != 0 && cur_block != 0 && prev_block != cur_block) {
      const bool entering_tool = (L.kind == LineKind::ToolCall || L.kind == LineKind::ToolResult);
      if (!entering_tool) {
        flat.push_back({});
        if (prev_block == block_id(LineKind::User)) flat.push_back({});
      }
    }
    prev_block = cur_block;

    bool stream_plain =
        running && (L.kind == LineKind::Thinking ||
                    (li == last_asst && L.kind == LineKind::Assistant));

    if (L.kind == LineKind::User) {
      auto sty = style_for(L.kind);
      bool first = (li == 0 || lines[(size_t)li - 1].kind != LineKind::User);
      std::string body = first ? (std::string("> ") + L.text) : (std::string("  ") + L.text);
      auto wrapped = wrap_text(body, std::max(8, cols - 2));
      for (auto& w : wrapped) flat.push_back({{{sty, w}}});
      continue;
    }

    if (L.kind == LineKind::Thinking) {
      auto sty = style_for(L.kind);
      bool block_start = (li == 0 || lines[(size_t)li - 1].kind != LineKind::Thinking);
      if (block_start) {
        flat.push_back({{{sty, "thinking ›"}}});
      }
      // Content on following lines (not glued to the label)
      auto wrapped = wrap_text(std::string("  ") + L.text, std::max(8, cols - 2));
      for (auto& w : wrapped) flat.push_back({{{sty, w}}});
      continue;
    }

    if (L.kind == LineKind::ToolCall) {
      // Group name + following "key: value" / "step N:" lines
      std::vector<std::string> body;
      int j = li;
      body.push_back(lines[(size_t)j].text);
      ++j;
      while (j < (int)lines.size() && lines[(size_t)j].kind == LineKind::ToolCall) {
        const std::string& t = lines[(size_t)j].text;
        bool is_param = (t.find(':') != std::string::npos) || t.rfind("step ", 0) == 0;
        if (!is_param) break;
        body.push_back(t);
        ++j;
      }
      tui::Style head = style_for(L.kind);
      tui::Style body_s = head;
      body_s.bold = false;
      std::string icon = "⚙";
      if (!body.empty() && body[0].rfind("子代理 ", 0) == 0) icon = "◈";
      push_tool_flat(icon, body, head, body_s);
      li = j - 1;
      continue;
    }

    if (L.kind == LineKind::ToolResult) {
      std::vector<std::string> body;
      int j = li;
      while (j < (int)lines.size() && lines[(size_t)j].kind == LineKind::ToolResult) {
        body.push_back(lines[(size_t)j].text);
        ++j;
      }
      std::string icon = "✓";
      tui::Style head = style_for(L.kind);
      tui::Style body_s = head;
      if (!body.empty() && (body[0] == "plan" || body[0].rfind("Plan", 0) == 0)) {
        icon = "☰";
        head.fg = tui::Color::BrightYellow;
        head.bold = true;
        if (body[0] == "plan") body.erase(body.begin());
      } else if (!body.empty() && body[0].rfind("子代理 ", 0) == 0) {
        icon = "◈";
        head.fg = tui::Color::BrightMagenta;
        head.bold = true;
      } else if (!body.empty()) {
        const std::string& b0 = body[0];
        if (b0.rfind("error", 0) == 0 || b0.rfind("Error", 0) == 0 || b0.rfind("FAIL", 0) == 0 ||
            b0.find("failed") != std::string::npos) {
          icon = "✗";
          head = style_for(LineKind::Error);
        }
      }
      push_tool_flat(icon, body, head, body_s);
      li = j - 1;
      continue;
    }

    // Assistant: original markdown conversation layout
    if (L.kind == LineKind::Assistant && !stream_plain) {
      auto md = tui::render_markdown_chunk(L.text, std::max(8, cols - 2));
      if (md.empty() && !L.text.empty()) {
        auto wrapped = wrap_text(L.text, std::max(8, cols - 2));
        auto sty = style_for(L.kind);
        for (auto& w : wrapped) flat.push_back({{{sty, w}}});
      } else {
        for (auto& m : md) {
          FlatRow row;
          if (!m.spans.empty()) {
            for (auto& sp : m.spans) row.spans.push_back({sp.style, sp.text});
          } else {
            auto sty = m.style.fg == tui::Color::Default ? style_for(L.kind) : m.style;
            row.spans.push_back({sty, m.text});
          }
          flat.push_back(std::move(row));
        }
      }
    } else {
      auto wrapped = wrap_text(L.text, std::max(8, cols - 2));
      auto sty = style_for(L.kind);
      for (auto& w : wrapped) flat.push_back({{{sty, w}}});
    }
  }
  int total = (int)flat.size();
  int max_scroll = std::max(0, total - transcript_h);
  if (scroll > max_scroll) scroll = max_scroll;
  if (scroll < 0) scroll = 0;
  {
    std::lock_guard<std::mutex> g(st.mu);
    st.scroll_max = max_scroll;
    if (st.scroll > max_scroll) st.scroll = max_scroll;
    scroll = st.scroll;
  }
  int end = total - scroll;
  if (end < 0) end = 0;
  if (end > total) end = total;
  int start = end - transcript_h;
  if (start < 0) start = 0;

  for (int i = 0; i < transcript_h; ++i) {
    scr.fill_row(transcript_top + i, {});
    int idx = start + i;
    if (idx >= end) continue;
    auto& row = flat[(size_t)idx];
    int col = 2;
    for (auto& sp : row.spans) {
      if (col >= cols) break;
      if (sp.second.empty() && row.spans.size() == 1) break;
      scr.put(transcript_top + i, col, sp.second, sp.first);
      col += (int)utf8::display_width(sp.second);
    }
  }

  // Ghost slash completion (usage + brief help above the separator)
  scr.fill_row(ghost_row, {});
  if (comps && !comps->empty() && overlay == OverlayMode::None) {
    const int sel = std::min(comp_sel, (int)comps->size() - 1);
    auto* c = (*comps)[(size_t)sel];
    std::string brief = c->help;
    auto nl = brief.find('\n');
    if (nl != std::string::npos) brief = brief.substr(0, nl);
    // Keep the tip short — full docs are in /help
    const bool long_help = (int)utf8::display_width(brief) > 48;
    while ((int)utf8::display_width(brief) > 48 && brief.size() > 4)
      brief.resize(utf8::prev_cp(brief, brief.size()));
    if (long_help) brief += "...";
    std::string usage = c->usage.empty() ? ("/" + c->name) : c->usage;
    std::string prefix;
    if (comps->size() > 1)
      prefix = "[" + std::to_string(sel + 1) + "/" + std::to_string(comps->size()) + "] ";
    // Two-tone: usage (example) then short comment; Tab/Enter still only insert /name
    tui::Style use_st{tui::Color::BrightCyan};
    use_st.bold = true;
    tui::Style dim{tui::Color::BrightBlack};
    dim.dim = true;
    std::string left = "  " + prefix + usage;
    while ((int)utf8::display_width(left) > std::max(8, cols - 12) && left.size() > 4)
      left.resize(utf8::prev_cp(left, left.size()));
    scr.put(ghost_row, 0, left, use_st);
    int col = (int)utf8::display_width(left);
    if (col + 3 < cols && !brief.empty()) {
      std::string tip = "  · " + brief;
      while (col + (int)utf8::display_width(tip) > cols && tip.size() > 4)
        tip.resize(utf8::prev_cp(tip, tip.size()));
      scr.put(ghost_row, col, tip, dim);
    }
  }

  // Separator + live status between transcript and input
  tui::draw_status_separator(scr, sep_row, anim_frame, running, status, tool_anim);

  // Input zone — grows with soft-wrap / newlines; scrolls so caret stays visible
  int cr = in_cr, cc = in_cc;
  int view_top = 0;
  if (cr >= input_h) view_top = cr - input_h + 1;
  tui::Style inbox{tui::Color::BrightYellow};
  inbox.bold = true;
  constexpr const char* kPrompt = "> ";
  const int prompt_w = 2;
  for (int i = 0; i < input_h; ++i) {
    scr.fill_row(input_top + i, {});
    int src = view_top + i;
    std::string line = src < (int)in_lines_all.size() ? in_lines_all[(size_t)src] : "";
    bool show_prompt = (src == 0);
    if (show_prompt) {
      scr.put(input_top + i, 0, std::string(kPrompt) + line, inbox);
      if (!line.empty()) scr.put(input_top + i, prompt_w, line, tui::Style{tui::Color::White});
    } else if (!line.empty()) {
      // Continuation rows: indent under prompt
      scr.put(input_top + i, prompt_w, line, tui::Style{tui::Color::White});
    }
    if (comps && !comps->empty() && src == cr && overlay == OverlayMode::None) {
      auto* c = (*comps)[(size_t)std::min(comp_sel, (int)comps->size() - 1)];
      std::string full = "/" + c->name;
      if (full.size() > input.text.size() && full.compare(0, input.text.size(), input.text) == 0) {
        tui::Style gstyle{tui::Color::BrightBlack};
        gstyle.dim = true;
        scr.put(input_top + i, prompt_w + cc, full.substr(input.text.size()), gstyle);
      }
    }
  }
  caret_row_out = input_top + (cr - view_top);
  caret_col_out = prompt_w + cc;

  // Status (fixed bottom): tokens + context mix + chat id
  double pct = 0;
  int limit = Config::instance().context_limit;
  if (limit > 0) pct = 100.0 * stats.estimated_total / limit;
  char buf[400];
  if (ctx_sys + ctx_skill + ctx_tool + ctx_user + ctx_asst + ctx_schema > 0.05) {
    std::snprintf(buf, sizeof(buf),
                  "tokens %s  ctx %.2f%%  sys:%.2f%% skill:%.2f%% tool:%.2f%% user:%.2f%% "
                  "asst:%.2f%% schema:%.2f%%  [%s]",
                  format_tokens_k(stats.estimated_total).c_str(), pct, ctx_sys, ctx_skill, ctx_tool,
                  ctx_user, ctx_asst, ctx_schema, chat_label.c_str());
  } else {
    std::snprintf(buf, sizeof(buf),
                  "tokens %s  prompt %s / completion %s  context %.2f%%  [%s]",
                  format_tokens_k(stats.estimated_total).c_str(),
                  format_tokens_k(stats.prompt_tokens).c_str(),
                  format_tokens_k(stats.completion_tokens).c_str(), pct, chat_label.c_str());
  }
  scr.fill_row(status_row, {});
  tui::Style st_style{running ? tui::Color::BrightCyan : tui::Color::BrightBlack};
  if (!running) st_style.dim = true;
  scr.put(status_row, 0, buf, st_style);

  if (overlay != OverlayMode::None && overlay != OverlayMode::Completions) {
    int oc_r = caret_row_out, oc_c = caret_col_out;
    draw_overlay(scr, ov, &oc_r, &oc_c);
    caret_row_out = oc_r;
    caret_col_out = oc_c;
  }

  // Remember transcript band for mouse hit-testing; paint selection highlight last
  bool sel_on = false;
  int sr0 = 0, sc0 = 0, sr1 = 0, sc1 = 0;
  {
    std::lock_guard<std::mutex> g(st.mu);
    st.transcript_top = transcript_top;
    st.transcript_bottom = sep_row;  // exclusive: above separator
    sel_on = st.sel_on;
    sr0 = st.sel_r0;
    sc0 = st.sel_c0;
    sr1 = st.sel_r1;
    sc1 = st.sel_c1;
  }
  if (sel_on) scr.highlight_selection(sr0, sc0, sr1, sc1);
}

static std::vector<std::string> settings_enum_options(const std::string& key) {
  if (key == "agent_mode") return {"normal", "high", "ultra", "max"};
  if (key == "reasoning_effort") return {"high", "max"};
  if (key == "thinking_enabled" || key == "trust_mode" || key == "show_thinking" ||
      key == "thinking_dim" || key == "markdown_links" || key == "richtext_enabled" ||
      key == "hide_help_from_model" || key == "thinking" || key == "auto_compact" ||
      key == "mascot_anim")
    return {"0", "1"};
  if (key == "search.provider")
    return {"auto", "bing", "tavily", "brave", "baidu", "sogou", "wikipedia", "duckduckgo",
            "custom"};
  if (key == "search.follow_links") return {"0", "1"};
  if (key == "link_color" || key == "path_color" || key == "md_text" || key == "md_heading" ||
      key == "md_code" || key == "md_quote" || key == "md_list" || key == "theme_user" ||
      key == "theme_assistant" || key == "theme_thinking" || key == "theme_tool" ||
      key == "theme_tool_result" || key == "theme_system" || key == "theme_error" ||
      key == "theme_brand")
    // Sober palette first; bright accents last
    return {"soft_gray",    "bright_black", "white",         "bright_white", "orange",
            "cyan",         "green",        "yellow",        "blue",         "red",
            "magenta",      "bright_cyan",  "bright_green",  "bright_yellow","bright_blue",
            "bright_red",   "bright_magenta"};
  if (key == "model" || key == "worker_model" || key == "reviewer_model" || key == "vision_model") {
    std::vector<std::string> ids;
    for (const auto& p : Config::instance().presets) ids.push_back(p.id);
    return ids;
  }
  return {};
}

static void cycle_setting_value(std::string& cur, const std::vector<std::string>& opts) {
  if (opts.empty()) return;
  for (size_t i = 0; i < opts.size(); ++i) {
    if (opts[i] == cur) {
      cur = opts[(i + 1) % opts.size()];
      return;
    }
  }
  cur = opts[0];
}

static void refresh_settings_lines(AppState& st) {
  st.ov.lines.clear();
  if (st.settings_page == AppState::SettingsPage::Presets) {
    if (st.draft_presets.empty()) {
      st.ov.lines.push_back("(no presets yet — press a to add)");
    } else {
      for (size_t i = 0; i < st.draft_presets.size(); ++i) {
        auto& p = st.draft_presets[i];
        std::string line = p.id + "  · " + (p.model.empty() ? "(no model)" : p.model);
        if (!p.base_url.empty()) line += "  ·  " + p.base_url;
        st.ov.lines.push_back(line);
      }
    }
    return;
  }

  for (size_t i = 0; i < st.settings_fields.size(); ++i) {
    auto& f = st.settings_fields[i];
    if (f.first == "__nav_presets__") {
      int n = (int)st.draft_presets.size();
      std::string line = "Model presets  · ";
      line += std::to_string(n);
      line += (n == 1) ? " configured" : " configured";
      line += "  [Enter]";
      st.ov.lines.push_back(line);
      continue;
    }
    bool secret = f.first.find("api_key") != std::string::npos;
    std::string v = f.second;
    if (st.settings_editing && (int)i == st.settings_focus) {
      v = st.settings_edit.text + "|";
    } else if (secret && !v.empty()) {
      v = "****";
    } else if (v.empty()) {
      v = "(empty)";
    }
    std::string line = f.first + ": " + v;
    auto opts = settings_enum_options(f.first);
    if (!opts.empty() && !(st.settings_editing && (int)i == st.settings_focus)) {
      line += "  [Enter=cycle]";
    }
    st.ov.lines.push_back(line);
  }
}

static void show_settings_main(AppState& st) {
  auto& cfg = Config::instance();
  st.settings_page = AppState::SettingsPage::Main;
  st.settings_editing = false;
  if (!st.settings_main_fields.empty()) {
    st.settings_fields = st.settings_main_fields;
  } else {
    st.settings_fields = {
        {"api_key", cfg.api_key},
        {"base_url", cfg.base_url},
        {"model", cfg.model},
        {"agent_mode", cfg.agent_mode},
        {"reasoning_effort", cfg.reasoning_effort},
        {"thinking_enabled", cfg.thinking_enabled ? "1" : "0"},
        {"trust_mode", cfg.trust_mode ? "1" : "0"},
        {"context_limit", std::to_string(cfg.context_limit)},
        {"tool_result_max_bytes", std::to_string(cfg.tool_result_max_bytes)},
        {"write_max_bytes", std::to_string(cfg.write_max_bytes)},
        {"shell_timeout_sec", std::to_string(cfg.shell_timeout_sec)},
        {"shell_output_max_bytes", std::to_string(cfg.shell_output_max_bytes)},
        {"goal_max_rounds", std::to_string(cfg.goal_max_rounds)},
        {"compact_keep_rounds", std::to_string(cfg.compact_keep_rounds)},
        {"auto_compact", cfg.auto_compact ? "1" : "0"},
        {"auto_compact_pct", std::to_string(cfg.auto_compact_pct)},
        {"delete_purge_hours", std::to_string(cfg.delete_purge_hours)},
        {"cleanup_interval_min", std::to_string(cfg.cleanup_interval_min)},
        {"worker_model", cfg.worker_model},
        {"reviewer_model", cfg.reviewer_model},
        {"vision_model", cfg.vision_model},
        {"search.provider", cfg.search.provider},
        {"search.api_url", cfg.search.api_url},
        {"search.api_key", cfg.search.api_key},
        {"search.bing_api_key", cfg.search.bing_api_key},
        {"search.tavily_api_key", cfg.search.tavily_api_key},
        {"search.brave_api_key", cfg.search.brave_api_key},
        {"search.searx_url", cfg.search.searx_url},
        {"search.timeout_ms", std::to_string(cfg.search.timeout_ms)},
        {"search.total_timeout_ms", std::to_string(cfg.search.total_timeout_ms)},
        {"search.follow_links", cfg.search.follow_links ? "1" : "0"},
        {"search.max_follow", std::to_string(cfg.search.max_follow)},
        {"skillhub_url", cfg.skillhub_url},
        {"show_thinking", cfg.show_thinking ? "1" : "0"},
        {"thinking_dim", cfg.thinking_dim ? "1" : "0"},
        {"markdown_links", cfg.markdown_links ? "1" : "0"},
        {"richtext_enabled", cfg.richtext_enabled ? "1" : "0"},
        {"link_color", cfg.link_color},
        {"path_color", cfg.path_color},
        {"md_text", cfg.md_text},
        {"md_heading", cfg.md_heading},
        {"md_code", cfg.md_code},
        {"md_quote", cfg.md_quote},
        {"md_list", cfg.md_list},
        {"theme_user", cfg.theme_user},
        {"theme_assistant", cfg.theme_assistant},
        {"theme_thinking", cfg.theme_thinking},
        {"theme_tool", cfg.theme_tool},
        {"theme_tool_result", cfg.theme_tool_result},
        {"theme_system", cfg.theme_system},
        {"theme_error", cfg.theme_error},
        {"theme_brand", cfg.theme_brand},
        {"mascot_anim", cfg.mascot_anim ? "1" : "0"},
        {"hide_help_from_model", cfg.hide_help_from_model ? "1" : "0"},
        {"__nav_presets__", ""},
    };
    st.settings_main_fields = st.settings_fields;
  }
  st.settings_focus = 0;
  st.ov.title = "Settings";
  st.ov.selected = 0;
  st.ov.list_scroll = 0;
  st.ov.input_mode = false;
  st.ov.footer = "Enter cycle/edit · ↑↓ · s save · Esc quit";
  refresh_settings_lines(st);
}

static void show_presets_list(AppState& st) {
  if (st.settings_page == AppState::SettingsPage::Main) {
    st.settings_main_fields = st.settings_fields;
  }
  st.settings_page = AppState::SettingsPage::Presets;
  st.settings_editing = false;
  st.settings_fields.clear();
  st.settings_focus = 0;
  st.ov.title = "Model presets";
  st.ov.selected = 0;
  st.ov.list_scroll = 0;
  st.ov.input_mode = false;
  st.ov.footer = "a add · Enter edit · d delete · Esc back";
  refresh_settings_lines(st);
}

static void show_preset_edit(AppState& st, int index, bool is_new) {
  st.settings_page = AppState::SettingsPage::PresetEdit;
  st.settings_editing = false;
  st.preset_edit_index = index;
  ModelPreset p;
  if (!is_new && index >= 0 && index < (int)st.draft_presets.size()) {
    p = st.draft_presets[(size_t)index];
  } else {
    p.reasoning_effort = "max";
    p.thinking = true;
    p.base_url = Config::instance().base_url;
  }
  st.settings_fields = {
      {"id", p.id},
      {"model", p.model},
      {"base_url", p.base_url},
      {"api_key", p.api_key},
      {"reasoning_effort", p.reasoning_effort.empty() ? "max" : p.reasoning_effort},
      {"thinking", p.thinking ? "1" : "0"},
  };
  st.settings_focus = 0;
  st.ov.title = is_new ? "New preset" : ("Edit preset · " + (p.id.empty() ? "?" : p.id));
  st.ov.selected = 0;
  st.ov.list_scroll = 0;
  st.ov.input_mode = false;
  st.ov.footer = "Enter edit · s save preset · Esc back";
  refresh_settings_lines(st);
}

static void open_settings_overlay(AppState& st) {
  auto& cfg = Config::instance();
  st.overlay = OverlayMode::Settings;
  st.bump();
  st.draft_presets = cfg.presets;
  st.settings_main_fields.clear();
  st.ov.chat_id = st.chat_id;
  show_settings_main(st);
}

static bool parse_bool01(const std::string& v) {
  return v == "1" || v == "true" || v == "yes" || v == "y" || v == "on";
}

static bool commit_preset_edit(AppState& st) {
  ModelPreset p;
  for (auto& f : st.settings_fields) {
    if (f.first == "id") p.id = f.second;
    else if (f.first == "model") p.model = f.second;
    else if (f.first == "base_url") p.base_url = f.second;
    else if (f.first == "api_key") p.api_key = f.second;
    else if (f.first == "reasoning_effort") p.reasoning_effort = f.second;
    else if (f.first == "thinking") p.thinking = parse_bool01(f.second);
  }
  if (p.id.empty() || p.model.empty()) return false;
  if (st.preset_edit_index >= 0 && st.preset_edit_index < (int)st.draft_presets.size()) {
    // keep id unique: if renamed, ok
    st.draft_presets[(size_t)st.preset_edit_index] = p;
  } else {
    // replace same id or append
    bool found = false;
    for (auto& x : st.draft_presets) {
      if (x.id == p.id) {
        x = p;
        found = true;
        break;
      }
    }
    if (!found) st.draft_presets.push_back(p);
  }
  return true;
}

static void apply_settings(AppState& st) {
  auto& cfg = Config::instance();
  if (st.settings_page == AppState::SettingsPage::Main) {
    st.settings_main_fields = st.settings_fields;
  }
  const auto& fields =
      (!st.settings_main_fields.empty()) ? st.settings_main_fields : st.settings_fields;
  for (auto& f : fields) {
    const auto& k = f.first;
    const auto& v = f.second;
    if (k == "__nav_presets__") continue;
    if (k == "api_key") cfg.api_key = v;
    else if (k == "base_url") cfg.base_url = v;
    else if (k == "model") {
      const ModelPreset* hit = nullptr;
      for (auto& p : st.draft_presets) {
        if (p.id == v) {
          hit = &p;
          break;
        }
      }
      if (hit) {
        cfg.model = hit->model;
        if (!hit->api_key.empty()) cfg.api_key = hit->api_key;
        if (!hit->base_url.empty()) cfg.base_url = hit->base_url;
        if (!hit->reasoning_effort.empty()) cfg.reasoning_effort = hit->reasoning_effort;
        cfg.thinking_enabled = hit->thinking;
      } else {
        cfg.model = v;
      }
    } else if (k == "agent_mode")
      cfg.agent_mode = v;
    else if (k == "reasoning_effort")
      cfg.reasoning_effort = v;
    else if (k == "thinking_enabled")
      cfg.thinking_enabled = parse_bool01(v);
    else if (k == "trust_mode")
      cfg.trust_mode = parse_bool01(v);
    else if (k == "context_limit") {
      try {
        cfg.context_limit = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "tool_result_max_bytes") {
      try {
        cfg.tool_result_max_bytes = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "write_max_bytes") {
      try {
        cfg.write_max_bytes = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "shell_timeout_sec") {
      try {
        cfg.shell_timeout_sec = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "shell_output_max_bytes") {
      try {
        cfg.shell_output_max_bytes = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "goal_max_rounds") {
      try {
        cfg.goal_max_rounds = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "compact_keep_rounds") {
      try {
        cfg.compact_keep_rounds = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "auto_compact") {
      cfg.auto_compact = (v == "1" || v == "true" || v == "y" || v == "on");
    } else if (k == "auto_compact_pct") {
      try {
        int n = std::stoi(v);
        if (n < 50) n = 50;
        if (n > 99) n = 99;
        cfg.auto_compact_pct = n;
      } catch (...) {
      }
    } else if (k == "delete_purge_hours") {
      try {
        cfg.delete_purge_hours = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "cleanup_interval_min") {
      try {
        cfg.cleanup_interval_min = std::stoi(v);
      } catch (...) {
      }
    } else if (k == "worker_model") {
      cfg.worker_model = v;
      for (auto& p : st.draft_presets)
        if (p.id == v) cfg.worker_model = p.model;
    } else if (k == "reviewer_model") {
      cfg.reviewer_model = v;
      for (auto& p : st.draft_presets)
        if (p.id == v) cfg.reviewer_model = p.model;
    } else if (k == "vision_model") {
      cfg.vision_model = v;
      for (auto& p : st.draft_presets)
        if (p.id == v) cfg.vision_model = p.model;
    } else if (k == "search.provider")
      cfg.search.provider = v;
    else if (k == "search.api_url")
      cfg.search.api_url = v;
    else if (k == "search.api_key")
      cfg.search.api_key = v;
    else if (k == "search.bing_api_key")
      cfg.search.bing_api_key = v;
    else if (k == "search.tavily_api_key")
      cfg.search.tavily_api_key = v;
    else if (k == "search.brave_api_key")
      cfg.search.brave_api_key = v;
    else if (k == "search.searx_url")
      cfg.search.searx_url = v;
    else if (k == "search.timeout_ms") {
      try {
        int n = std::stoi(v);
        if (n < 1000) n = 1000;
        if (n > 60000) n = 60000;
        cfg.search.timeout_ms = n;
      } catch (...) {
      }
    } else if (k == "search.total_timeout_ms") {
      try {
        int n = std::stoi(v);
        if (n < 3000) n = 3000;
        if (n > 120000) n = 120000;
        cfg.search.total_timeout_ms = n;
      } catch (...) {
      }
    } else if (k == "search.follow_links")
      cfg.search.follow_links = parse_bool01(v);
    else if (k == "search.max_follow") {
      try {
        int n = std::stoi(v);
        if (n < 0) n = 0;
        if (n > 8) n = 8;
        cfg.search.max_follow = n;
      } catch (...) {
      }
    } else if (k == "skillhub_url")
      cfg.skillhub_url = v;
    else if (k == "show_thinking")
      cfg.show_thinking = parse_bool01(v);
    else if (k == "thinking_dim")
      cfg.thinking_dim = parse_bool01(v);
    else if (k == "markdown_links")
      cfg.markdown_links = parse_bool01(v);
    else if (k == "richtext_enabled")
      cfg.richtext_enabled = parse_bool01(v);
    else if (k == "link_color")
      cfg.link_color = v;
    else if (k == "path_color")
      cfg.path_color = v;
    else if (k == "md_text")
      cfg.md_text = v;
    else if (k == "md_heading")
      cfg.md_heading = v;
    else if (k == "md_code")
      cfg.md_code = v;
    else if (k == "md_quote")
      cfg.md_quote = v;
    else if (k == "md_list")
      cfg.md_list = v;
    else if (k == "theme_user")
      cfg.theme_user = v;
    else if (k == "theme_assistant")
      cfg.theme_assistant = v;
    else if (k == "theme_thinking")
      cfg.theme_thinking = v;
    else if (k == "theme_tool")
      cfg.theme_tool = v;
    else if (k == "theme_tool_result")
      cfg.theme_tool_result = v;
    else if (k == "theme_system")
      cfg.theme_system = v;
    else if (k == "theme_error")
      cfg.theme_error = v;
    else if (k == "theme_brand")
      cfg.theme_brand = v;
    else if (k == "mascot_anim")
      cfg.mascot_anim = parse_bool01(v);
    else if (k == "hide_help_from_model")
      cfg.hide_help_from_model = parse_bool01(v);
  }
  cfg.presets = st.draft_presets;
  cfg.apply_agent_mode();
  cfg.save();
  st.model = cfg.model;
  st.think_hidden = !cfg.show_thinking;
}

static void open_chats_overlay(AppState& st, SessionStore& store) {
  st.overlay = OverlayMode::Chats;
  st.ov.title = st.chat_id.empty() ? "Chats" : ("Chats · current " + st.chat_id);
  st.ov.chat_id = st.chat_id;
  st.ov.input_mode = false;
  st.ov.footer = "↑↓ focus · Enter switch · r refresh · Esc · ● = current";
  st.ov.lines.clear();
  st.ov.selected = 0;
  int idx = 0;
  // Soft-deleted chats stay on disk until purge, but stay out of the picker
  for (auto& m : store.list(/*include_deleted=*/false)) {
    const bool is_current = (m.id == st.chat_id);
    std::string line = is_current ? "● " : "  ";
    line += m.id + "  " + m.title;
    if (is_current) line += "  [current]";
    if (!m.parent_id.empty()) line += "  [sub·" + m.parent_id + "]";
    if (m.goal) line += "  [goal]";
    if (m.running) line += "  · running";
    if (m.estimated_tokens > 0) line += "  tokens " + format_tokens_k(m.estimated_tokens);
    if (is_current) st.ov.selected = idx;
    st.ov.lines.push_back(line);
    ++idx;
  }
  if (st.ov.lines.empty()) st.ov.lines.push_back("(empty)");
}

int run_repl() {
  paths::ensure_dirs();
  auto& cfg = Config::instance();
  cfg.load();
  if (cfg.api_key.empty()) {
    if (const char* k = std::getenv("DEEPSEEK_API_KEY")) cfg.api_key = k;
  }

  Logger::instance().set_file(paths::to_utf8(paths::logs_dir() / "termclerk.log"));
  Logger::instance().set_stderr_mirror(false);  // TUI owns the console
  Logger::instance().info("TermClerk TUI start");

  tui::Terminal term;
  if (!term.init()) {
    Logger::instance().set_stderr_mirror(true);
    Logger::instance().error("terminal init failed");
    return 1;
  }
  term.set_title(std::string(kAppName) + " · " + paths::to_utf8(paths::workspace()));

  tui::Screen screen;
  int rows = 24, cols = 80;
  term.size(rows, cols);
  screen.resize(rows, cols);

  SessionStore store(paths::to_utf8(paths::chats_dir()));
  ChatData chat;  // filled by async boot

  SkillLoader skills;
  g_skill_loader = &skills;

  ToolRegistry tools;
  register_builtin_tools(tools);
  set_plan_handlers(
      [&]() -> std::string { return chat.plan_json; },
      [&](const std::string& json) {
        chat.plan_json = json;
        store.save(chat);
      });

  LlmClient client(cfg.base_url, cfg.api_key, cfg.model);
  client.set_thinking(cfg.thinking_enabled);
  client.set_reasoning_effort(cfg.reasoning_effort);

  AgentLoop agent(&client, &tools);
  std::string system = default_system_prompt(paths::to_utf8(paths::workspace()));
  agent.set_system_prompt(system);
  set_compact_targets(&agent, &system);

  AppState st;
  st.model = cfg.model;
  st.think_hidden = !cfg.show_thinking;
  st.splash = true;
  st.splash_start = std::chrono::steady_clock::now();
  st.boot_ready = false;
  st.boot_status = "loading workspace…";
  st.boot_pct = 0;
  bool pending_settings = cfg.api_key.empty();

  // Async boot: chats / history / skills while splash animates
  std::mutex boot_mu;
  struct BootResult {
    ChatData chat;
    std::vector<UiLine> transcript;
    std::string skills_block;
    int chat_count = 0;
  };
  BootResult boot_result;
  std::atomic<bool> boot_done{false};
  std::thread boot_thread([&]() {
    auto set_prog = [&](const std::string& msg, int pct) {
      std::lock_guard<std::mutex> g(st.mu);
      st.boot_status = msg;
      st.boot_pct = pct;
      st.bump();
    };
    try {
      set_prog("scanning chats…", 15);
      auto existing = store.list(false);
      {
        std::lock_guard<std::mutex> g(boot_mu);
        boot_result.chat_count = (int)existing.size();
      }
      set_prog("loading conversation…", 40);
      ChatData loaded_chat;
      std::string prefer = store.load_active_id();
      if (!prefer.empty()) {
        auto loaded = store.load(prefer);
        if (loaded && !loaded->meta.deleted) loaded_chat = *loaded;
      }
      if (loaded_chat.meta.id.empty() && !existing.empty()) {
        auto loaded = store.load(existing.front().id);  // newest by updated_at
        if (loaded) loaded_chat = *loaded;
      }
      if (loaded_chat.meta.id.empty()) {
        loaded_chat = *store.load(store.create_chat());
      }
      // No agents are running at process start ? clear stale running flags from crashes
      for (auto& m : store.list(false)) {
        if (m.running) store.set_running(m.id, false);
      }
      loaded_chat.meta.running = false;
      store.save(loaded_chat);  // persist cleared running + active chat meta
      store.set_active(loaded_chat.meta.id);

      set_prog("restoring transcript…", 60);
      std::vector<UiLine> transcript;
      for (auto& m : loaded_chat.messages) append_message_to_transcript(transcript, m);

      set_prog("loading skills…", 80);
      skills.reload();
      std::string sblock = skills.system_block();

      set_prog("almost ready…", 95);
      {
        std::lock_guard<std::mutex> g(boot_mu);
        boot_result.chat = std::move(loaded_chat);
        boot_result.transcript = std::move(transcript);
        boot_result.skills_block = std::move(sblock);
      }
      set_prog("ready", 100);
    } catch (const std::exception& e) {
      set_prog(std::string("boot error: ") + e.what(), 100);
      std::lock_guard<std::mutex> g(boot_mu);
      if (boot_result.chat.meta.id.empty()) {
        boot_result.chat = *store.load(store.create_chat());
      }
    }
    boot_done.store(true);
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.boot_ready = true;
      st.bump();
    }
  });

  tui::InputBuffer input;
  std::vector<std::string> input_hist;
  int hist_idx = -1;
  int comp_sel = 0;
  std::atomic<bool> quit{false};
  // Workers must not touch AppState / store after this flips false (joined before teardown).
  std::atomic<bool> ui_alive{true};
  // Filled after ReplContext is constructed — stop paths reset dangling agent*
  AgentLoop** p_ctx_agent = nullptr;
  // Ask/approve slot: busy flag + CV. Waiters must NOT hold ui_ask_mu while
  // blocked on the user (that caused tool-thread pileups under the old gate lock).
  std::mutex ui_ask_mu;
  std::condition_variable ui_ask_cv;
  bool ui_ask_busy = false;

  auto wake_ui_waiters = [&]() {
    st.cv.notify_all();
    ui_ask_cv.notify_all();
  };
  auto request_quit = [&]() {
    quit = true;
    wake_ui_waiters();
  };
  bool boot_applied = false;

  // Multi-chat runners: each chat can run its own agent in the background.
  struct ChatJob {
    std::string id;
    std::string parent_id;  // set for call_agent children
    std::unique_ptr<LlmClient> client;
    std::unique_ptr<AgentLoop> agent;
    std::thread worker;
    std::atomic<bool> running{false};
    std::atomic<bool> finished{false};
    std::string finish_summary;  // for call_agent waiter
    // Snapshots for worker thread — never read live Config/system via [&].
    std::string system_prompt;
    std::string rev_model;
    std::string rev_key;
    std::string rev_url;
    std::chrono::steady_clock::time_point last_persist{};
  };
  std::mutex jobs_mu;
  std::unordered_map<std::string, std::shared_ptr<ChatJob>> jobs;
  // Keeps ChatJob alive while ctx.agent points into job->agent (prevents UAF on erase).
  std::shared_ptr<ChatJob> pinned_job;

  // Background call_agent batches: wait until all children done, then resume parent if idle.
  struct SubChildDone {
    std::string id;
    std::string title;
    std::string summary;
  };
  struct SubBatch {
    std::string topic;
    std::unordered_set<std::string> pending;
    std::vector<SubChildDone> done;
    bool flush_queued = false;
    bool notified_busy = false;
  };
  std::mutex sub_mu;
  std::unordered_map<std::string, SubBatch> sub_batches;
  std::function<void(const std::string&)> try_resume_parent = [](const std::string&) {};

  auto find_job = [&](const std::string& id) -> std::shared_ptr<ChatJob> {
    std::lock_guard<std::mutex> g(jobs_mu);
    auto it = jobs.find(id);
    return it == jobs.end() ? nullptr : it->second;
  };

  auto join_job_worker = [](const std::shared_ptr<ChatJob>& j) {
    if (!j) return;
    if (j->worker.joinable()) {
      try {
        j->worker.join();
      } catch (...) {
      }
    }
  };

  auto focused_agent_ptr = [&]() -> AgentLoop* {
    pinned_job = find_job(chat.meta.id);
    if (pinned_job && pinned_job->agent) return pinned_job->agent.get();
    pinned_job.reset();
    return &agent;
  };

  auto cancel_ui_prompts = [&]() {
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.confirm_result = false;
      st.confirm_done = true;
      st.ask_result = "(cancelled)";
      st.ask_done = true;
      st.overlay = OverlayMode::None;
      st.bump();
    }
    {
      std::lock_guard<std::mutex> lk(ui_ask_mu);
      ui_ask_busy = false;
    }
    st.cv.notify_all();
    ui_ask_cv.notify_all();
  };

  auto stop_all_jobs = [&]() {
    // Drop shared ownership of focused job first so raw ctx.agent is not left dangling
    pinned_job.reset();
    if (p_ctx_agent) *p_ctx_agent = &agent;
    set_compact_targets(&agent, &system);

    shell_request_stop();
    std::vector<std::shared_ptr<ChatJob>> snap;
    {
      std::lock_guard<std::mutex> g(jobs_mu);
      snap.reserve(jobs.size());
      for (auto& kv : jobs) {
        if (kv.second && kv.second->agent) kv.second->agent->request_stop();
        if (kv.second) snap.push_back(kv.second);
      }
    }
    agent.request_stop();
    cancel_ui_prompts();
    wake_ui_waiters();
    // Join only after a worker leaves `running` — prefer child jobs first.
    // (Parents no longer block inside call_agent wait.)
    auto job_depth = [&](const std::shared_ptr<ChatJob>& j) -> int {
      if (!j) return 0;
      int d = 0;
      std::string pid = j->parent_id;
      for (int guard = 0; guard < 32 && !pid.empty(); ++guard) {
        ++d;
        std::string next;
        for (auto& x : snap) {
          if (x && x->id == pid) {
            next = x->parent_id;
            break;
          }
        }
        pid = next;
      }
      return d;
    };
    std::sort(snap.begin(), snap.end(),
              [&](const std::shared_ptr<ChatJob>& a, const std::shared_ptr<ChatJob>& b) {
                return job_depth(a) > job_depth(b);
              });
    for (int i = 0; i < 200; ++i) {
      bool any_running = false;
      bool joined_any = false;
      for (auto& j : snap) {
        if (!j) continue;
        if (j->running.load()) {
          any_running = true;
          continue;
        }
        if (j->worker.joinable()) {
          join_job_worker(j);
          joined_any = true;
        }
      }
      if (!any_running) break;
      if (!joined_any) {
        cancel_ui_prompts();
        wake_ui_waiters();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
    }
    // Final join (threads should already be done; still required before erase)
    for (auto& j : snap) join_job_worker(j);
    {
      std::lock_guard<std::mutex> g(jobs_mu);
      jobs.clear();
    }
  };

  auto stop_job_and_children = [&](const std::string& root_id) {
    shell_request_stop();
    std::vector<std::string> ids;
    ids.push_back(root_id);
    // Collect descendants (parent_id chain) from store + live jobs
    for (int pass = 0; pass < 8; ++pass) {
      size_t n0 = ids.size();
      for (auto& m : store.list(/*include_deleted=*/true)) {
        if (m.parent_id.empty()) continue;
        bool parent_in = false;
        for (auto& id : ids) {
          if (id == m.parent_id) {
            parent_in = true;
            break;
          }
        }
        if (!parent_in) continue;
        bool have = false;
        for (auto& id : ids) {
          if (id == m.id) {
            have = true;
            break;
          }
        }
        if (!have) ids.push_back(m.id);
      }
      {
        std::lock_guard<std::mutex> g(jobs_mu);
        for (auto& kv : jobs) {
          if (!kv.second || kv.second->parent_id.empty()) continue;
          bool parent_in = false;
          for (auto& id : ids) {
            if (id == kv.second->parent_id) {
              parent_in = true;
              break;
            }
          }
          if (!parent_in) continue;
          bool have = false;
          for (auto& id : ids) {
            if (id == kv.first) {
              have = true;
              break;
            }
          }
          if (!have) ids.push_back(kv.first);
        }
      }
      if (ids.size() == n0) break;
    }
    {
      std::lock_guard<std::mutex> g(jobs_mu);
      for (auto& id : ids) {
        auto it = jobs.find(id);
        if (it != jobs.end() && it->second && it->second->agent)
          it->second->agent->request_stop();
      }
    }
    if (root_id == chat.meta.id) agent.request_stop();
    cancel_ui_prompts();
    wake_ui_waiters();
    Logger::instance().info("stop job tree root=" + root_id +
                            " count=" + std::to_string(ids.size()));
  };

  auto stop_focused_job = [&]() { stop_job_and_children(chat.meta.id); };

  // Title cache so sync_running_ui does not hit disk every main-loop tick (was a stutter source).
  std::unordered_map<std::string, std::string> job_title_cache;
  auto last_sync_running = std::chrono::steady_clock::now() - std::chrono::seconds(1);

  auto sync_running_ui = [&](bool force = false) {
    auto now = std::chrono::steady_clock::now();
    if (!force && now - last_sync_running < std::chrono::milliseconds(200)) return;
    last_sync_running = now;

    std::vector<std::string> ids;
    {
      std::lock_guard<std::mutex> g(jobs_mu);
      for (auto& kv : jobs) {
        if (kv.second && kv.second->running.load()) ids.push_back(kv.first);
      }
    }
    std::vector<std::string> labels;
    labels.reserve(ids.size());
    for (auto& id : ids) {
      std::string lab = id;
      auto it = job_title_cache.find(id);
      if (it == job_title_cache.end()) {
        std::string t;
        if (auto c = store.load(id)) {
          if (!c->meta.title.empty() && c->meta.title != id) t = c->meta.title;
        }
        while ((int)utf8::display_width(t) > 16 && t.size() > 4)
          t.resize(utf8::prev_cp(t, t.size()));
        it = job_title_cache.emplace(id, std::move(t)).first;
      }
      if (!it->second.empty()) lab += "·" + it->second;
      labels.push_back(lab);
    }
    std::string joined;
    for (size_t i = 0; i < labels.size(); ++i) {
      if (i) joined += ", ";
      joined += labels[i];
    }
    std::lock_guard<std::mutex> g(st.mu);
    st.running = !labels.empty();
    st.running_agents = joined;
    if (st.running) {
      if (st.status == "ready" || st.status.empty()) st.status = "running";
      // Do not overwrite tool_anim here — the anim tick owns the spinner text.
      // Overwriting every loop stripped the spinner and caused visible stutter.
    } else if (!st.exiting) {
      st.status = "ready";
      st.tool_anim.clear();
      st.active_tool.clear();
      st.active_tool_count = 0;
    }
  };

  // Worker → main: apply finished job state without racing on `chat`.
  struct JobDoneSync {
    std::string id;
    std::vector<Message> messages;
    AgentStats stats{};
    bool clear_goal = false;
    bool pending = false;
  };
  std::mutex job_done_mu;
  JobDoneSync job_done_sync;
  std::function<void()> apply_job_done_sync = [] {};

  auto persist_chat_from_agent = [&](const std::string& id, AgentLoop* ag, bool running_flag,
                                     bool sync_focus_chat = true) {
    if (!ag || id.empty()) return;
    auto c = store.load(id);
    if (!c) return;
    c->messages = ag->messages_snapshot();
    c->meta.running = running_flag;
    c->meta.prompt_tokens = ag->stats().prompt_tokens;
    c->meta.completion_tokens = ag->stats().completion_tokens;
    c->meta.estimated_tokens = ag->stats().estimated_total;
    store.save(*c);
    // Only the UI/main thread may mutate `chat` — workers must pass sync_focus_chat=false.
    if (sync_focus_chat && id == chat.meta.id) {
      chat.messages = c->messages;
      chat.meta.running = running_flag;
      chat.meta.prompt_tokens = c->meta.prompt_tokens;
      chat.meta.completion_tokens = c->meta.completion_tokens;
      chat.meta.estimated_tokens = c->meta.estimated_tokens;
    }
  };

  auto refresh_focus_ui_running = [&]() {
    sync_running_ui(/*force=*/true);
    std::lock_guard<std::mutex> g(st.mu);
    st.bump();
  };

  auto persist_everything = [&]() {
    apply_job_done_sync();
    std::vector<std::shared_ptr<ChatJob>> snap;
    {
      std::lock_guard<std::mutex> g(jobs_mu);
      snap.reserve(jobs.size());
      for (auto& kv : jobs) {
        if (kv.second) snap.push_back(kv.second);
      }
    }
    for (auto& j : snap) {
      if (j && j->agent)
        persist_chat_from_agent(j->id, j->agent.get(), j->running.load(),
                                /*sync_focus_chat=*/(j->id == chat.meta.id));
    }
    if (!chat.meta.id.empty() && !find_job(chat.meta.id)) {
      chat.messages = agent.messages_snapshot();
      chat.meta.running = false;
      chat.meta.prompt_tokens = agent.stats().prompt_tokens;
      chat.meta.completion_tokens = agent.stats().completion_tokens;
      chat.meta.estimated_tokens = agent.stats().estimated_total;
      store.save(chat);
    }
  };

  auto begin_exit = [&](const std::string& why = {}) {
    bool already = false;
    {
      std::lock_guard<std::mutex> g(st.mu);
      already = st.exiting;
      if (!already) {
        st.exiting = true;
        st.exit_start = std::chrono::steady_clock::now();
        st.exit_status = why.empty() ? "stopping agents…" : why;
        st.splash = false;
        st.overlay = OverlayMode::None;
        st.bump();
      }
    }
    if (already) return;
    // Force-stop every agent (and sub-agents), unblock ask/approve, then persist
    stop_all_jobs();
    sync_running_ui(/*force=*/true);
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.exit_status = "saving session…";
      st.bump();
    }
    persist_everything();
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.exit_status = "session saved";
      st.running = false;
      st.bump();
    }
  };

  auto switch_to_chat = [&](const std::string& id) -> bool {
    if (id.empty() || id == chat.meta.id) return true;
    apply_job_done_sync();
    // Persist current focus (live job or idle agent) without stopping runners
    if (auto j = find_job(chat.meta.id)) {
      persist_chat_from_agent(chat.meta.id, j->agent.get(), j->running.load());
    } else {
      chat.messages = agent.messages_snapshot();
      chat.meta.running = false;
      chat.meta.prompt_tokens = agent.stats().prompt_tokens;
      chat.meta.completion_tokens = agent.stats().completion_tokens;
      chat.meta.estimated_tokens = agent.stats().estimated_total;
      store.save(chat);
    }
    auto c = store.load(id);
    if (!c || c->meta.deleted) return false;
    chat = *c;
    if (chat.meta.running && !find_job(id)) {
      // Stale flag from crash
      chat.meta.running = false;
      store.save(chat);
    }
    store.set_active(id);
    if (auto j = find_job(id)) {
      // Follow live job transcript (disk fallback so sub-agent isn't blank pre-first-token)
      auto msgs = j->agent->messages_snapshot();
      if (msgs.empty()) {
        if (auto disk = store.load(id)) msgs = disk->messages;
      }
      rebuild_transcript_from_messages(st, msgs);
      set_compact_targets(j->agent.get(), &system);
    } else {
      agent.set_messages(chat.messages);
      rebuild_transcript_from_messages(st, chat.messages);
      set_compact_targets(&agent, &system);
      if (chat.meta.goal && !chat.goal_text.empty()) {
        agent.set_extra_system(goal_worker_extra(chat.goal_text, /*round=*/1,
                                                 cfg.goal_max_rounds, chat.goal_extra));
      } else {
        agent.set_extra_system("");
      }
    }
    if (!chat.meta.parent_id.empty()) {
      append_line(st, LineKind::System,
                  "📍 子代理 " + chat.meta.id + " · 父对话 " + chat.meta.parent_id +
                      " · " + chat.meta.title +
                      (find_job(id) && find_job(id)->running.load() ? " · running" : ""));
    }
    {
      AgentLoop* ag =
          find_job(id) ? find_job(id)->agent.get() : &agent;
      auto br = measure_context(ag->system_prompt_snapshot(), ag->messages_snapshot(),
                                tools.openai_tools_schema().dump().size());
      std::lock_guard<std::mutex> g(st.mu);
      st.chat_id = chat.meta.id;
      st.chat_title = chat.meta.title;
      st.stats.prompt_tokens = chat.meta.prompt_tokens;
      st.stats.completion_tokens = chat.meta.completion_tokens;
      st.stats.estimated_total = chat.meta.estimated_tokens;
      st.ctx_sys_pct = br.system_pct;
      st.ctx_skill_pct = br.skill_pct;
      st.ctx_tool_pct = br.tool_pct;
      st.ctx_user_pct = br.user_pct;
      st.ctx_asst_pct = br.asst_pct;
      st.ctx_schema_pct = br.schema_pct;
      st.bump();
    }
    refresh_focus_ui_running();
    return true;
  };

  auto create_and_focus = [&](const std::string& title) -> std::string {
    if (auto j = find_job(chat.meta.id)) {
      persist_chat_from_agent(chat.meta.id, j->agent.get(), j->running.load());
    } else if (!chat.meta.id.empty()) {
      chat.messages = agent.messages_snapshot();
      store.save(chat);
    }
    auto nid = store.create_chat(title);
    switch_to_chat(nid);
    return nid;
  };

  auto apply_boot_if_ready = [&]() -> bool {
    if (boot_applied) return true;
    if (!boot_done.load()) return false;
    BootResult br;
    {
      std::lock_guard<std::mutex> g(boot_mu);
      br = std::move(boot_result);
    }
    chat = std::move(br.chat);
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.chat_id = chat.meta.id;
      st.chat_title = chat.meta.title;
      st.stats.prompt_tokens = chat.meta.prompt_tokens;
      st.stats.completion_tokens = chat.meta.completion_tokens;
      st.stats.estimated_total = chat.meta.estimated_tokens;
      st.lines = std::move(br.transcript);
      st.boot_status = "ready";
      st.boot_pct = 100;
      st.boot_ready = true;
      st.running = false;
      st.status = "ready";
      st.tool_anim.clear();
      st.active_tool.clear();
      st.active_tool_count = 0;
      st.bump();
    }
    agent.set_messages(chat.messages);
    if (!br.skills_block.empty()) {
      system += br.skills_block;
      agent.set_system_prompt(system);
    }
    if (chat.meta.goal && !chat.goal_text.empty()) {
      agent.set_extra_system(goal_worker_extra(chat.goal_text, /*round=*/1,
                                               cfg.goal_max_rounds, chat.goal_extra));
    } else {
      agent.set_extra_system("");
    }
    boot_applied = true;
    return true;
  };

  auto stop_worker = [&]() { stop_all_jobs(); };

  ReplContext ctx;
  p_ctx_agent = &ctx.agent;
  ctx.store = &store;
  ctx.chat = &chat;
  ctx.agent = &agent;
  ctx.skills = &skills;
  ctx.tools = &tools;
  ctx.system_prompt = &system;
  ctx.think_hidden = st.think_hidden;
  ctx.open_settings = [&] { open_settings_overlay(st); };
  ctx.open_chats = [&] { open_chats_overlay(st, store); };
  ctx.clear_transcript = [&] {
    std::lock_guard<std::mutex> g(st.mu);
    st.lines.clear();
    st.scroll = 0;
    st.stats = {};
    st.bump();
  };
  apply_job_done_sync = [&]() {
    JobDoneSync s;
    {
      std::lock_guard<std::mutex> g(job_done_mu);
      if (!job_done_sync.pending) return;
      s = std::move(job_done_sync);
      job_done_sync = {};
    }
    if (s.id.empty()) return;
    std::shared_ptr<ChatJob> done_job;
    {
      std::lock_guard<std::mutex> g(jobs_mu);
      auto it = jobs.find(s.id);
      if (it != jobs.end()) {
        done_job = it->second;
        jobs.erase(it);
      }
    }
    // Join finished worker before dropping last shared_ptr (safe: worker already posted sync)
    join_job_worker(done_job);

    // Retarget compact / ctx BEFORE destroying AgentLoop — otherwise compact_context
    // or slash paths can lock a freed msg_mu_ (AV read @ 0x1 in pthread_mutex_lock).
    AgentLoop* dying = (done_job && done_job->agent) ? done_job->agent.get() : nullptr;
    if (dying && compact_target_is(dying)) set_compact_targets(&agent, &system);
    if (pinned_job && pinned_job->id == s.id) {
      pinned_job.reset();
      ctx.agent = &agent;
    }
    if (p_ctx_agent && *p_ctx_agent == dying) *p_ctx_agent = &agent;

    std::string child_parent_id;
    std::string child_summary;
    std::string child_title;
    if (done_job) {
      child_parent_id = done_job->parent_id;
      child_summary = done_job->finish_summary;
      if (auto c = store.load(s.id)) child_title = c->meta.title;
    }

    done_job.reset();

    auto note_sub_finished = [&](const std::string& parent_id, const std::string& child_id,
                                 const std::string& title, const std::string& summary) {
      if (parent_id.empty() || child_id.empty()) return;
      bool all_done = false;
      {
        std::lock_guard<std::mutex> g(sub_mu);
        auto it = sub_batches.find(parent_id);
        if (it == sub_batches.end()) return;
        it->second.pending.erase(child_id);
        SubChildDone d;
        d.id = child_id;
        d.title = title;
        d.summary = summary.empty() ? std::string("(no summary)") : summary;
        it->second.done.push_back(std::move(d));
        all_done = it->second.pending.empty();
      }
      if (ui_alive.load()) {
        append_line(st, LineKind::System,
                    "→ 子代理 " + child_id + " 已结束 · /switch " + child_id);
      }
      if (all_done) try_resume_parent(parent_id);
    };

    if (!child_parent_id.empty()) {
      note_sub_finished(child_parent_id, s.id, child_title, child_summary);
      sync_running_ui(/*force=*/true);
      return;
    }

    // Non-child job finished — parent may have a queued sub-agent resume
    try_resume_parent(s.id);

    if (s.id != chat.meta.id) {
      sync_running_ui(/*force=*/true);
      return;
    }
    chat.messages = std::move(s.messages);
    chat.meta.running = false;
    chat.meta.prompt_tokens = s.stats.prompt_tokens;
    chat.meta.completion_tokens = s.stats.completion_tokens;
    chat.meta.estimated_tokens = s.stats.estimated_total;
    if (s.clear_goal) {
      chat.meta.goal = false;
      chat.goal_extra.clear();
    }
    agent.set_messages(chat.messages);
    agent.set_stats(s.stats);
    set_compact_targets(&agent, &system);
    ctx.agent = &agent;
    sync_running_ui(/*force=*/true);
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.stats = s.stats;
      st.bump();
    }
  };
  ctx.switch_chat = [&](const std::string& id) {
    bool ok = switch_to_chat(id);
    if (ok) ctx.agent = focused_agent_ptr();
    return ok;
  };
  ctx.create_and_focus = [&](const std::string& title) {
    auto id = create_and_focus(title);
    ctx.agent = focused_agent_ptr();
    return id;
  };
  ctx.focused_agent = [&]() { return focused_agent_ptr(); };
  ctx.refresh_context_stats = [&]() {
    AgentLoop* ag = focused_agent_ptr();
    if (!ag) ag = &agent;
    size_t schema_b = 0;
    try {
      schema_b = tools.openai_tools_schema().dump().size();
    } catch (...) {
    }
    auto br = measure_context(ag->system_prompt_snapshot(), ag->messages_snapshot(), schema_b);
    int est = static_cast<int>(br.total_bytes / 3);
    if (est < 0) est = 0;
    AgentStats s = ag->stats();
    s.prompt_tokens = est;
    s.estimated_total = est;
    ag->set_stats(s);
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.stats.prompt_tokens = est;
      st.stats.estimated_total = est;
      // Keep completion_tokens for reference; status "tokens" uses estimated_total
      st.ctx_sys_pct = br.system_pct;
      st.ctx_skill_pct = br.skill_pct;
      st.ctx_tool_pct = br.tool_pct;
      st.ctx_user_pct = br.user_pct;
      st.ctx_asst_pct = br.asst_pct;
      st.ctx_schema_pct = br.schema_pct;
      st.bump();
    }
    std::string fid;
    {
      std::lock_guard<std::mutex> g(st.mu);
      fid = st.chat_id;
    }
    if (fid == chat.meta.id) {
      chat.meta.prompt_tokens = est;
      chat.meta.estimated_tokens = est;
      store.save(chat);
    } else if (auto c = store.load(fid)) {
      c->meta.prompt_tokens = est;
      c->meta.estimated_tokens = est;
      c->messages = ag->messages_snapshot();
      store.save(*c);
    }
  };
  ctx.stop_focused = [&]() { stop_focused_job(); };
  ctx.stop_all = [&]() {
    stop_all_jobs();
    ctx.agent = &agent;
    sync_running_ui(/*force=*/true);
  };

  // Cross-chat ask/approve: any agent (incl. call_agent / background job) pops the
  // foreground overlay. overlay_src() (heap-backed TLS) labels the asker.

  auto acquire_ask_slot = [&]() -> bool {
    if (!ui_alive.load() || quit.load()) return false;
    std::unique_lock<std::mutex> lk(ui_ask_mu);
    ui_ask_cv.wait(lk, [&] { return !ui_ask_busy || quit.load() || !ui_alive.load(); });
    if (quit.load() || !ui_alive.load()) return false;
    ui_ask_busy = true;
    return true;
  };
  auto release_ask_slot = [&]() {
    {
      std::lock_guard<std::mutex> lk(ui_ask_mu);
      ui_ask_busy = false;
    }
    ui_ask_cv.notify_all();
  };
  struct AskSlotGuard {
    decltype(release_ask_slot)* release = nullptr;
    ~AskSlotGuard() {
      if (release) (*release)();
    }
  };

  auto resolve_overlay_source = [&]() -> OverlaySource {
    OverlaySource s = overlay_src();
    if (s.chat_id.empty()) {
      std::lock_guard<std::mutex> g(st.mu);
      s.chat_id = st.chat_id;
      s.chat_title = st.chat_title;
    }
    if (s.chat_title.empty() && !s.chat_id.empty()) {
      if (auto c = store.load(s.chat_id)) s.chat_title = c->meta.title;
    }
    if (s.chat_title.empty()) s.chat_title = s.chat_id;
    return s;
  };

  tools.set_ask_user([&](const nlohmann::json& spec) -> std::string {
    if (!acquire_ask_slot()) return "(cancelled)";
    AskSlotGuard slot_guard{&release_ask_slot};

    auto src = resolve_overlay_source();
    std::string prompt = spec.value("prompt", "(no prompt)");
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.overlay = OverlayMode::AskUser;
      st.ask_spec = spec;
      st.ask_done = false;
      st.ask_result.clear();
      st.ov.title = "ask_user";
      st.ov.chat_id = src.chat_id;
      st.ov.lines.clear();
      st.ov.lines.push_back("From [" + src.chat_id + "] " + src.chat_title);
      st.ov.lines.push_back("");
      st.ov.lines.push_back("Q: " + prompt);
      st.ask_opt_min = 3;
      if (spec.contains("options") && spec["options"].is_array() && !spec["options"].empty()) {
        int i = 0;
        for (auto& o : spec["options"]) {
          st.ov.lines.push_back(o.get<std::string>());
          (void)i;
          ++i;
        }
        st.ov.input_mode = false;
        st.ov.selected = st.ask_opt_min;
        st.ov.footer = "from " + src.chat_id + " · ↑↓ focus · Enter select · Esc cancel";
      } else {
        st.ov.input_mode = true;
        st.ov.input.clear();
        st.ov.selected = -1;  // focus is the input row, not the list
        st.ask_opt_min = 0;
        st.ov.footer = "from " + src.chat_id + " · type answer · Enter confirm · Esc cancel";
      }
      st.bump();
    }
    st.cv.notify_all();
    // Notify only chats that should care (source + its parent), with full context
    {
      std::string parent;
      if (auto c = store.load(src.chat_id)) parent = c->meta.parent_id;
      std::string who = parent.empty() ? ("[" + src.chat_id + "] " + src.chat_title)
                                       : ("子代理 " + src.chat_id + " · " + src.chat_title);
      std::string note = "📬 " + who + " 询问: " + utf8::truncate_safe(prompt, 160);
      std::string fid;
      {
        std::lock_guard<std::mutex> g(st.mu);
        fid = st.chat_id;
      }
      if (fid == src.chat_id || (!parent.empty() && fid == parent))
        append_line(st, LineKind::System, note);
    }

    std::string result;
    {
      std::unique_lock<std::mutex> lk(st.mu);
      st.cv.wait(lk, [&] { return st.ask_done || quit.load(); });
      result = st.ask_result.empty() ? "(cancelled)" : st.ask_result;
      st.overlay = OverlayMode::None;
      st.bump();
    }
    st.cv.notify_all();
    return result;
  });

  tools.set_approve([&](const std::string& path, const std::string& action) {
    if (Config::instance().trust_mode) return true;
    if (!acquire_ask_slot()) return false;
    AskSlotGuard slot_guard{&release_ask_slot};

    auto src = resolve_overlay_source();
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.overlay = OverlayMode::Confirm;
      st.confirm_done = false;
      st.confirm_result = false;
      st.confirm_path = path;
      st.confirm_action = action;
      st.ov.title = "Permission";
      st.ov.chat_id = src.chat_id;
      bool sensitive = (action == "shell" || action == "skill_install" ||
                        action == "switch_model");
      st.ov.lines.clear();
      st.ov.lines.push_back("From [" + src.chat_id + "] " + src.chat_title);
      st.ov.lines.push_back("");
      if (sensitive) {
        st.ov.lines.push_back("Allow sensitive tool `" + action + "`?");
        st.ov.lines.push_back(utf8::truncate_safe(path, 240));
      } else {
        st.ov.lines.push_back(action + " outside workspace:");
        st.ov.lines.push_back(path);
      }
      st.ov.lines.push_back("");
      st.confirm_opt_min = (int)st.ov.lines.size();
      st.ov.lines.push_back("Allow");
      st.ov.lines.push_back("Deny");
      st.ov.selected = st.confirm_opt_min;  // focus Allow
      st.ov.input_mode = false;
      st.ov.footer = "from " + src.chat_id + " · ↑↓ focus · Enter select · Y/N · Esc=Deny";
      st.bump();
    }
    st.cv.notify_all();
    {
      std::string parent;
      if (auto c = store.load(src.chat_id)) parent = c->meta.parent_id;
      std::string who =
          parent.empty() ? ("[" + src.chat_id + "] " + src.chat_title)
                         : ("子代理 " + src.chat_id + " · " + src.chat_title);
      std::string detail = action;
      if (!path.empty()) detail += " · " + utf8::truncate_safe(path, 140);
      std::string note = "📬 " + who + " 请求权限: " + detail;
      std::string fid;
      {
        std::lock_guard<std::mutex> g(st.mu);
        fid = st.chat_id;
      }
      // Do not spam unrelated chats — only source / parent see the notice
      if (fid == src.chat_id || (!parent.empty() && fid == parent))
        append_line(st, LineKind::System, note);
    }

    bool allowed = false;
    {
      std::unique_lock<std::mutex> lk(st.mu);
      st.cv.wait(lk, [&] { return st.confirm_done || quit.load(); });
      allowed = st.confirm_result;
      st.overlay = OverlayMode::None;
      st.bump();
    }
    st.cv.notify_all();
    return allowed;
  });

  set_switch_model_handler([&](const std::string& model) -> std::string {
    // Approval already handled by approve_sensitive_tool("switch_model") in the tool.
    std::string before = cfg.model;
    if (auto* p = cfg.find_preset(model)) {
      cfg.model = p->model;
      if (!p->api_key.empty()) cfg.api_key = p->api_key;
      if (!p->base_url.empty()) cfg.base_url = p->base_url;
      if (!p->reasoning_effort.empty()) cfg.reasoning_effort = p->reasoning_effort;
      cfg.thinking_enabled = p->thinking;
    } else {
      cfg.model = model;
    }
    cfg.save();
    client.set_api(cfg.base_url, cfg.api_key, cfg.model);
    client.set_thinking(cfg.thinking_enabled);
    client.set_reasoning_effort(cfg.reasoning_effort);
    {
      std::lock_guard<std::mutex> g(st.mu);
      st.model = cfg.model;
    }
    system = default_system_prompt(paths::to_utf8(paths::workspace()));
    agent.set_system_prompt(system);
    append_line(st, LineKind::System, "model switched: " + before + " → " + cfg.model);
    return "switched model " + before + " → " + cfg.model + " (preset/input=" + model + ")";
  });

  auto apply_goal_extra = [&]() {
    auto* ag = focused_agent_ptr();
    if (!ag) ag = &agent;
    if (chat.meta.goal && !chat.goal_text.empty()) {
      ag->set_extra_system(goal_worker_extra(chat.goal_text, /*round=*/1,
                                             cfg.goal_max_rounds, chat.goal_extra));
    } else {
      ag->set_extra_system("");
    }
  };

  // steal_focus=false for call_agent children (do not pin UI / steal .active).
  auto start_agent_ex = [&](const std::string& job_id, const std::string& prompt, bool steal_focus,
                            std::vector<Message> seed_msgs, std::string sys_prompt,
                            std::string parent_id, std::string ov_model = "",
                            std::string ov_key = "",
                            std::string ov_url = "") -> std::shared_ptr<ChatJob> {
    if (job_id.empty()) return nullptr;

    // If this chat already has a live runner — enqueue (task queue)
    if (auto existing = find_job(job_id)) {
      if (existing->running.load() && existing->agent) {
        existing->agent->enqueue_user(prompt);
        if (steal_focus) {
          append_line(st, LineKind::System,
                      "queued (" + std::to_string(existing->agent->queued_count()) +
                          ") · runs after current step");
        }
        return existing;
      }
      // Stale finished entry — join then replace (never destroy mutex while thread lives)
      {
        std::lock_guard<std::mutex> g(jobs_mu);
        jobs.erase(job_id);
      }
      join_job_worker(existing);
      if (existing && existing->agent && compact_target_is(existing->agent.get()))
        set_compact_targets(&agent, &system);
      if (pinned_job && pinned_job->id == job_id) {
        pinned_job.reset();
        ctx.agent = &agent;
      }
      existing.reset();
    }

    // Auto-title from first real prompt (focused chat only)
    if (steal_focus && job_id == chat.meta.id &&
        title_is_placeholder(chat.meta.title, chat.meta.id)) {
      auto t = auto_title_from_prompt(prompt);
      if (!t.empty()) {
        chat.meta.title = t;
        store.save(chat);
        std::lock_guard<std::mutex> g(st.mu);
        st.chat_title = t;
        st.bump();
      }
    }

    auto job = std::make_shared<ChatJob>();
    job->id = job_id;
    job->parent_id = std::move(parent_id);
    std::string use_model = cfg.model, use_key = cfg.api_key, use_url = cfg.base_url;
    if (!ov_model.empty()) {
      use_model = ov_model;
      if (!ov_key.empty()) use_key = ov_key;
      if (!ov_url.empty()) use_url = ov_url;
    } else if (steal_focus && chat.meta.goal && !cfg.worker_model.empty()) {
      if (auto* p = cfg.find_preset(cfg.worker_model)) {
        use_model = p->model;
        if (!p->api_key.empty()) use_key = p->api_key;
        if (!p->base_url.empty()) use_url = p->base_url;
      } else {
        use_model = cfg.worker_model;
      }
    }
    job->client = std::make_unique<LlmClient>(use_url, use_key, use_model);
    job->client->set_thinking(cfg.thinking_enabled);
    job->client->set_reasoning_effort(cfg.reasoning_effort);
    job->agent = std::make_unique<AgentLoop>(job->client.get(), &tools);
    job->rev_model = cfg.model;
    job->rev_key = cfg.api_key;
    job->rev_url = cfg.base_url;
    if (!cfg.reviewer_model.empty()) {
      if (auto* p = cfg.find_preset(cfg.reviewer_model)) {
        job->rev_model = p->model;
        if (!p->api_key.empty()) job->rev_key = p->api_key;
        if (!p->base_url.empty()) job->rev_url = p->base_url;
      } else {
        job->rev_model = cfg.reviewer_model;
      }
    }
    job->system_prompt = sys_prompt.empty() ? system : std::move(sys_prompt);
    job->agent->set_messages(std::move(seed_msgs));
    job->agent->set_system_prompt(job->system_prompt);
    bool seed_goal = false;
    std::string job_goal_text;
    int job_gmr = cfg.goal_max_rounds;
    if (steal_focus && job_id == chat.meta.id && chat.meta.goal && !chat.goal_text.empty()) {
      seed_goal = true;
      job_goal_text = chat.goal_text;
      job->agent->set_extra_system(goal_worker_extra(chat.goal_text, /*round=*/1,
                                                     cfg.goal_max_rounds, chat.goal_extra));
    }
    (void)seed_goal;

    {
      std::lock_guard<std::mutex> g(jobs_mu);
      jobs[job_id] = job;
    }
    store.set_running(job_id, true);
    if (steal_focus && job_id == chat.meta.id) {
      chat.meta.running = true;
      store.save(chat);
      pinned_job = job;
      ctx.agent = job->agent.get();
      set_compact_targets(job->agent.get(), &system);
      {
        std::lock_guard<std::mutex> g(st.mu);
        st.running = true;
        st.status = "running";
        st.tool_anim.clear();
        st.active_tool.clear();
        st.active_tool_count = 0;
          st.bump();
      }
    }

    job->running = true;
    // Capture job by value (shared_ptr). Only capture long-lived refs (&st, &store, …).
    // NEVER capture local lambdas from start_agent_ex by value/ref — that stack dies when
    // start_agent_ex returns, and the first SSE paint then UAFs (AV@0x1 in pthread_mutex_lock).
    job->worker = std::thread([job, prompt, job_goal_text, job_gmr, &store, &quit, &ui_alive,
                               &job_done_mu, &job_done_sync, &st, &tools, &ctx,
                               persist = persist_chat_from_agent]() {
      if (!job) return;
      struct FinishGuard {
        ChatJob* j;
        ~FinishGuard() {
          if (!j) return;
          j->running = false;
          j->finished = true;
        }
      } finish_guard{job.get()};

      if (!job->agent) return;

      // Paint helpers live on THIS thread's stack for the whole worker lifetime.
      auto focused_id = [&]() -> std::string {
        std::lock_guard<std::mutex> g(st.mu);
        return st.chat_id;
      };
      auto paint = [&](const std::string& id, auto&& fn) {
        if (!ui_alive.load()) return;
        if (focused_id() == id) fn();
      };
      auto paint_tools = [&](const std::string& id, const std::string& parent_id, auto&& fn_self,
                             auto&& fn_parent) {
        if (!ui_alive.load()) return;
        std::string fid = focused_id();
        if (fid == id) {
          fn_self(/*mirror=*/false);
        } else if (!parent_id.empty() && fid == parent_id) {
          fn_parent(/*mirror=*/true);
        }
      };

      Logger::instance().info("worker start chat=" + job->id +
                              " prompt_bytes=" + std::to_string(prompt.size()) +
                              " prompt_head=" + utf8::truncate_safe(prompt, 40));
      int goal_round = 0;
      std::string cur_prompt = prompt;
      bool job_goal = false;
      bool cleared_goal = false;
      std::string job_title = job->id;
      {
        auto c = store.load(job->id);
        job_goal = c && c->meta.goal;
        if (c && !c->meta.title.empty()) job_title = c->meta.title;
      }
      // So ask_user / approve from this job label the source chat
      overlay_src().set(job->id, job_title);
      AgentLoop* ag = job->agent.get();
      if (!ag) return;
      while (!quit.load() && ui_alive.load() && ag && !ag->stopping()) {
        if (job_goal) {
          std::string once;
          auto c = store.load(job->id);
          if (c && !c->goal_extra.empty()) {
            once = c->goal_extra;
            c->goal_extra.clear();
            store.save(*c);
          }
          ag->set_extra_system(goal_worker_extra(job_goal_text, goal_round + 1, job_gmr, once));
        }
        ag->run_turn(cur_prompt, [&](const AgentEvent& ev) {
          switch (ev.type) {
            case AgentEvent::Reasoning:
              paint(job->id, [&] {
                {
                  std::lock_guard<std::mutex> g(st.mu);
                  st.status = "thinking";
                }
                append_stream(st, LineKind::Thinking, ev.text);
              });
              break;
            case AgentEvent::Content:
              paint(job->id, [&] {
                {
                  std::lock_guard<std::mutex> g(st.mu);
                  st.status = "writing";
                }
                append_stream(st, LineKind::Assistant, ev.text);
              });
              break;
            case AgentEvent::ToolStart: {
              paint_tools(
                  job->id, job->parent_id,
                  [&](bool /*mirror*/) {
                    {
                      std::lock_guard<std::mutex> g(st.mu);
                      st.active_tool = ev.tool_name;
                      st.active_tool_count++;
                      st.tool_anim = "⚙ " + ev.tool_name;
                      if (st.active_tool_count > 1)
                        st.tool_anim += " ×" + std::to_string(st.active_tool_count);
                      st.status = "tool";
                      st.bump();
                    }
                    std::string prefix =
                        job->parent_id.empty() ? "" : ("子代理 " + job->id + " · ");
                    append_tool_call_card(st, ev.tool_name, ev.text, prefix);
                  },
                  [&](bool /*mirror*/) {
                    {
                      std::lock_guard<std::mutex> g(st.mu);
                      st.tool_anim = "⚙ 子代理 " + job->id + " · " + ev.tool_name;
                      st.status = "tool";
                      st.bump();
                    }
                    append_tool_call_card(st, ev.tool_name, ev.text,
                                          "子代理 " + job->id + " · ");
                  });
              break;
            }
            case AgentEvent::ToolProgress: {
              paint_tools(
                  job->id, job->parent_id,
                  [&](bool /*mirror*/) {
                    {
                      std::lock_guard<std::mutex> g(st.mu);
                      st.active_tool = ev.tool_name;
                      st.tool_anim = "⚙ " + ev.tool_name;
                      if (!ev.text.empty()) {
                        // Keep status line short
                        std::string tip = utf8::truncate_safe(ev.text, 48);
                        st.tool_anim += " · " + tip;
                      }
                      st.status = "tool";
                      st.bump();
                    }
                    std::string prefix =
                        job->parent_id.empty() ? "" : ("子代理 " + job->id + " · ");
                    append_line(st, LineKind::ToolCall, prefix + "  ◈ " + ev.text);
                  },
                  [&](bool /*mirror*/) {
                    {
                      std::lock_guard<std::mutex> g(st.mu);
                      st.tool_anim = "⚙ 子代理 " + job->id + " · " + ev.tool_name;
                      st.status = "tool";
                      st.bump();
                    }
                    append_line(st, LineKind::ToolCall,
                                "子代理 " + job->id + " ·   ◈ " + ev.text);
                  });
              break;
            }
            case AgentEvent::ToolEnd: {
              paint_tools(
                  job->id, job->parent_id,
                  [&](bool /*mirror*/) {
                    {
                      std::lock_guard<std::mutex> g(st.mu);
                      if (st.active_tool_count > 0) st.active_tool_count--;
                      if (st.active_tool_count <= 0) {
                        st.active_tool_count = 0;
                        st.active_tool.clear();
                        st.tool_anim.clear();
                      } else if (st.active_tool == ev.tool_name) {
                        st.tool_anim = "⚙ ×" + std::to_string(st.active_tool_count);
                      }
                      st.bump();
                    }
                    std::string prefix =
                        job->parent_id.empty() ? "" : ("子代理 " + job->id + " · ");
                    append_tool_result_preview(st, ev.tool_name, ev.text, prefix);
                  },
                  [&](bool /*mirror*/) {
                    {
                      std::lock_guard<std::mutex> g(st.mu);
                      st.tool_anim = "⚙ 子代理 " + job->id;
                      st.bump();
                    }
                    append_tool_result_preview(st, ev.tool_name, ev.text,
                                               "子代理 " + job->id + " · ");
                  });
              {
                auto now = std::chrono::steady_clock::now();
                if (job->last_persist.time_since_epoch().count() == 0 ||
                    now - job->last_persist > std::chrono::seconds(2)) {
                  job->last_persist = now;
                  persist(job->id, ag, true, /*sync_focus_chat=*/false);
                }
              }
              break;
            }
            case AgentEvent::Error:
              paint(job->id, [&] { append_line(st, LineKind::Error, ev.text); });
              break;
            case AgentEvent::Status:
              if (!ev.text.empty()) {
                paint(job->id, [&] {
                  {
                    std::lock_guard<std::mutex> g(st.mu);
                    st.status = "compact";
                  }
                  append_line(st, LineKind::System, ev.text);
                });
                // Auto-compact: refresh tokens/ctx% immediately (do not wait for next Usage)
                if (ev.text.rfind("auto-compact", 0) == 0 && focused_id() == job->id) {
                  if (ctx.refresh_context_stats) ctx.refresh_context_stats();
                }
              }
              break;
            case AgentEvent::Usage:
              paint(job->id, [&] {
                static size_t schema_b = 0;
                if (schema_b == 0) schema_b = tools.openai_tools_schema().dump().size();
                auto br = measure_context(ag->system_prompt_snapshot(), ag->messages_snapshot(),
                                          schema_b);
                std::lock_guard<std::mutex> g(st.mu);
                st.stats.prompt_tokens = ev.prompt_tokens;
                st.stats.completion_tokens = ev.completion_tokens;
                st.stats.estimated_total = ev.prompt_tokens + ev.completion_tokens;
                st.ctx_sys_pct = br.system_pct;
                st.ctx_skill_pct = br.skill_pct;
                st.ctx_tool_pct = br.tool_pct;
                st.ctx_user_pct = br.user_pct;
                st.ctx_asst_pct = br.asst_pct;
                st.ctx_schema_pct = br.schema_pct;
                st.bump();
              });
              {
                auto now = std::chrono::steady_clock::now();
                if (job->last_persist.time_since_epoch().count() == 0 ||
                    now - job->last_persist > std::chrono::seconds(2)) {
                  job->last_persist = now;
                  persist(job->id, ag, true, /*sync_focus_chat=*/false);
                }
              }
              break;
            default:
              break;
          }
        });
        paint(job->id, [&] { ensure_reply_visible(st, *ag); });

        if (!job_goal || ag->stopping() || quit.load()) break;

        std::string worker_summary;
        {
          auto snap = ag->messages_snapshot();
          for (auto it = snap.rbegin(); it != snap.rend(); ++it) {
            if (it->role == "assistant" && it->tool_calls.empty() && !it->content.empty()) {
              worker_summary = it->content;
              break;
            }
          }
        }
        if (worker_summary.empty()) {
          worker_summary =
              "(Worker ended with no final assistant text — treat as incomplete unless "
              "tools already fully satisfied the goal.)";
        }
        ++goal_round;
        LlmClient rev(job->rev_url, job->rev_key, job->rev_model);
        rev.set_thinking(false);
        Message sys;
        sys.role = "system";
        sys.content = goal_reviewer_system();
        Message usr;
        usr.role = "user";
        usr.content = goal_reviewer_user(job_goal_text, worker_summary);
        paint(job->id, [&] {
          append_line(st, LineKind::System,
                      "goal: reviewer checking (round " + std::to_string(goal_round) + ")...");
        });
        auto rr = rev.chat({sys, usr}, false);
        if (!rr.ok()) {
          paint(job->id, [&] { append_line(st, LineKind::Error, "reviewer: " + rr.error); });
          break;
        }
        paint(job->id, [&] { append_line(st, LineKind::System, "[reviewer] " + rr.message.content); });
        auto jr = parse_reviewer_json(rr.message.content);
        if (jr.empty()) {
          paint(job->id, [&] {
            append_line(st, LineKind::Error,
                        "goal: reviewer reply was not valid JSON — stopping goal loop");
          });
          break;
        }
        if (jr.value("done", false)) {
          paint(job->id, [&] { append_line(st, LineKind::System, "goal: DONE (reviewer accepted)"); });
          job_goal = false;
          cleared_goal = true;
          auto c = store.load(job->id);
          if (c) {
            c->meta.goal = false;
            c->goal_extra.clear();
            store.save(*c);
          }
          ag->set_extra_system("");
          break;
        }
        if (job_gmr > 0 && goal_round >= job_gmr) {
          paint(job->id, [&] {
            append_line(st, LineKind::System,
                        "goal: max rounds reached (reviewer still not done)");
          });
          break;
        }
        cur_prompt = jr.value("feedback", "Continue improving toward the goal.");
        if (cur_prompt.empty()) cur_prompt = "Continue improving toward the goal.";
        paint(job->id, [&] { append_line(st, LineKind::User, cur_prompt); });
      }

      // Re-resolve agent; never touch a null AgentLoop (mutex UAF / AV).
      ag = job->agent.get();
      if (ag) {
        persist(job->id, ag, false, /*sync_focus_chat=*/false);
        {
          std::string summary;
          auto snap = ag->messages_snapshot();
          for (auto it = snap.rbegin(); it != snap.rend(); ++it) {
            if (it->role == "assistant" && it->tool_calls.empty() && !it->content.empty()) {
              summary = it->content;
              break;
            }
          }
          job->finish_summary = utf8::truncate_safe(summary, 4000);
        }
      }
      job->running = false;
      job->finished = true;
      overlay_src().clear();
      if (ag && ui_alive.load()) {
        std::lock_guard<std::mutex> g(job_done_mu);
        job_done_sync.id = job->id;
        job_done_sync.messages = ag->messages_snapshot();
        job_done_sync.stats = ag->stats();
        job_done_sync.clear_goal = cleared_goal;
        job_done_sync.pending = true;
      }
      if (ui_alive.load()) {
        std::lock_guard<std::mutex> g(st.mu);
        st.bump();  // wake main loop to apply_job_done_sync
      }
      // Do not erase from jobs here — main applies job_done_sync, joins, then drops.
      Logger::instance().info("worker end chat=" + job->id);
    });
    // Keep joinable — stop_all / apply_job_done_sync join before destroying AgentLoop
    return job;
  };

  auto start_agent = [&](const std::string& prompt) {
    start_agent_ex(chat.meta.id, prompt, /*steal_focus=*/true, agent.messages_snapshot(), system,
                   /*parent_id=*/"");
  };

  try_resume_parent = [&](const std::string& parent_id) {
    if (parent_id.empty() || quit.load() || !ui_alive.load()) return;
    SubBatch batch;
    {
      std::lock_guard<std::mutex> g(sub_mu);
      auto it = sub_batches.find(parent_id);
      if (it == sub_batches.end()) return;
      if (!it->second.pending.empty()) return;
      if (it->second.done.empty()) {
        sub_batches.erase(it);
        return;
      }
      batch = std::move(it->second);
      sub_batches.erase(it);
    }

    auto parent = find_job(parent_id);
    if (parent && parent->running.load()) {
      bool need_notify = false;
      {
        std::lock_guard<std::mutex> g(sub_mu);
        batch.flush_queued = true;
        need_notify = !batch.notified_busy;
        batch.notified_busy = true;
        sub_batches[parent_id] = std::move(batch);
      }
      if (need_notify && ui_alive.load()) {
        append_line(st, LineKind::System,
                    "→ 子代理已全部完成，汇总已排队（父代理忙完后自动切回原话题）");
      }
      return;
    }

    std::ostringstream o;
    o << "[子代理全部完成 · 切回原话题]\n";
    if (!batch.topic.empty()) o << "原话题摘要: " << batch.topic << "\n";
    for (auto& d : batch.done) {
      o << "- `" << d.id << "`";
      if (!d.title.empty()) o << " (" << d.title << ")";
      o << ":\n" << utf8::truncate_safe(d.summary, 2500) << "\n";
    }
    o << "请基于以上结果继续原话题。";
    std::string resume_prompt = o.str();

    if (ui_alive.load()) {
      append_line(st, LineKind::System, "→ 子代理汇总注入，切回原话题 · 父对话 " + parent_id);
      if (parent_id == chat.meta.id || st.chat_id == parent_id)
        append_line(st, LineKind::User, resume_prompt);
    }

    std::vector<Message> seed;
    std::string sys = system;
    if (auto c = store.load(parent_id)) {
      seed = c->messages;
    } else if (parent_id == chat.meta.id) {
      seed = agent.messages_snapshot();
    }
    bool steal = (parent_id == chat.meta.id);
    start_agent_ex(parent_id, resume_prompt, steal, std::move(seed), sys, /*parent_id=*/"");
  };

  set_call_agent_handler([&](const std::string& task, const std::string& model,
                             const std::string& title) -> std::string {
    // Fire-and-forget: spawn in background; results resume parent when all children done.
    std::string use_model = cfg.model, use_key = cfg.api_key, use_url = cfg.base_url;
    if (!model.empty()) {
      if (auto* p = cfg.find_preset(model)) {
        use_model = p->model;
        if (!p->api_key.empty()) use_key = p->api_key;
        if (!p->base_url.empty()) use_url = p->base_url;
      } else
        use_model = model;
    }
    std::string parent_id = overlay_src().chat_id;
    if (parent_id.empty()) {
      std::lock_guard<std::mutex> g(st.mu);
      parent_id = st.chat_id;
    }
    std::string label = title;
    if (label.empty()) label = "sub: " + utf8::truncate_safe(task, 40);

    // Snapshot parent topic (last user message) on first child of this batch
    std::string topic;
    if (auto pj = find_job(parent_id); pj && pj->agent) {
      auto snap = pj->agent->messages_snapshot();
      for (auto it = snap.rbegin(); it != snap.rend(); ++it) {
        if (it->role == "user" && !it->content.empty()) {
          topic = utf8::truncate_safe(it->content, 600);
          break;
        }
      }
    } else if (auto c = store.load(parent_id)) {
      for (auto it = c->messages.rbegin(); it != c->messages.rend(); ++it) {
        if (it->role == "user" && !it->content.empty()) {
          topic = utf8::truncate_safe(it->content, 600);
          break;
        }
      }
    }

    CreateChatOpts opts;
    opts.activate = false;
    opts.parent_id = parent_id;
    opts.sub_agent = true;
    auto sid = store.create_chat(label, opts);

    std::string sub_sys = system;
    sub_sys += "\n\nYou are a sub-agent chat `" + sid + "` (parent `" + parent_id +
               "`). You have the same tools and capabilities as the main agent. "
               "Focus on the assigned task. The user can open this chat via /chats.";

    if (auto c = store.load(sid)) {
      Message u;
      u.role = "user";
      u.content = task;
      c->messages.push_back(std::move(u));
      c->meta.running = true;
      store.save(*c);
    } else {
      store.set_running(sid, true);
    }

    {
      std::lock_guard<std::mutex> g(sub_mu);
      auto& b = sub_batches[parent_id];
      if (b.topic.empty() && !topic.empty()) b.topic = topic;
      b.pending.insert(sid);
      b.flush_queued = false;
      b.notified_busy = false;
    }

    Logger::instance().info("call_agent spawn chat=" + sid + " parent=" + parent_id +
                            " title=" + label + " tid=background");
    append_line(st, LineKind::System,
                "→ 子代理 " + sid + " 后台启动 · " + label +
                    " · 请自动解耦；子任务大小要适量（勿过大/过碎） · /switch " + sid);

    auto job = start_agent_ex(sid, task, /*steal_focus=*/false, /*seed_msgs=*/{}, sub_sys, parent_id,
                              use_model, use_key, use_url);
    if (!job || !job->agent) {
      std::lock_guard<std::mutex> g(sub_mu);
      auto it = sub_batches.find(parent_id);
      if (it != sub_batches.end()) {
        it->second.pending.erase(sid);
        if (it->second.pending.empty() && it->second.done.empty()) sub_batches.erase(it);
      }
      return "call_agent: failed to start " + sid;
    }

    return "子代理 `" + sid + "` 已在后台启动（父对话 `" + parent_id +
           "`）。结果完成后会汇总注入父对话；可用 /switch " + sid + " 查看进度。";
  });


  int caret_row = 0, caret_col = 0;
  auto last_anim = std::chrono::steady_clock::now();
  auto last_cleanup = last_anim;
  uint64_t drawn_epoch = 0;
  std::string last_input;
  size_t last_caret = (size_t)-1;
  int last_comp_sel = -1;
  int last_composer_h = 2;
  OverlayMode last_overlay = OverlayMode::None;
  bool force_draw = true;
  bool cursor_show_cached = false;
  auto last_full_paint = std::chrono::steady_clock::now();
  bool content_pending = false;

  while (!quit.load()) {
    apply_job_done_sync();
    sync_running_ui();
    bool need_full = force_draw;
    force_draw = false;
    bool anim_only = false;
    auto now_tp = std::chrono::steady_clock::now();

    bool splash_now = false;
    bool running_now = false;
    bool exiting_now = false;
    std::string running_agents;
    {
      std::lock_guard<std::mutex> g(st.mu);
      splash_now = st.splash;
      running_now = st.running;
      exiting_now = st.exiting;
      running_agents = st.running_agents;
    }

    // Exit farewell: persist already done in begin_exit; play short retract then quit
    if (exiting_now) {
      int anim_frame = 0;
      int ms = 0;
      std::string exit_status;
      {
        std::lock_guard<std::mutex> g(st.mu);
        if (now_tp - last_anim > std::chrono::milliseconds(50)) {
          st.anim_frame++;
          last_anim = now_tp;
        }
        anim_frame = st.anim_frame;
        ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - st.exit_start)
                 .count();
        exit_status = st.exit_status;
      }
      tui::draw_exit_page(screen, anim_frame, ms, exit_status);
      screen.present(-1, -1, false);
      if (ms >= 900) request_quit();
      tui::Event ev;
      term.poll(ev, 16);
      continue;
    }

    int nr, nc;
    term.size(nr, nc);
    if (nr != screen.rows() || nc != screen.cols()) {
      screen.resize(nr, nc);
      need_full = true;
    }

    bool epoch_changed = false;
    {
      std::lock_guard<std::mutex> g(st.mu);
      epoch_changed = (st.ui_epoch != drawn_epoch);
      if (st.overlay != last_overlay) need_full = true;
    }
    // While streaming, coalesce full transcript paints so chrome anim can tick in between
    constexpr auto kContentPaintMin = std::chrono::milliseconds(100);
    if (epoch_changed) {
      if (running_now && !need_full && !splash_now) {
        if (now_tp - last_full_paint < kContentPaintMin) {
          content_pending = true;
        } else {
          need_full = true;
          last_full_paint = now_tp;
          content_pending = false;
        }
      } else {
        need_full = true;
        last_full_paint = now_tp;
        content_pending = false;
      }
    }
    if (content_pending && now_tp - last_full_paint >= kContentPaintMin) {
      need_full = true;
      last_full_paint = now_tp;
      content_pending = false;
    }

    bool input_dirty =
        input.text != last_input || input.caret != last_caret || comp_sel != last_comp_sel;
    if (input_dirty) {
      // Growing/shrinking the composer changes transcript geometry → full redraw
      int nr0 = 0, nc0 = 0;
      term.size(nr0, nc0);
      int tcr = 0, tcc = 0;
      auto tl = input.wrapped(std::max(8, nc0 - 4), tcr, tcc);
      int h = (int)tl.size();
      const int hmax = std::max(2, std::min(10, nr0 / 3));
      if (h < 2) h = 2;
      if (h > hmax) h = hmax;
      if (h != last_composer_h) need_full = true;
      last_composer_h = h;
      // Slash completion tip (usage/help) lives above the separator — needs full paint
      if (!input.text.empty() && input.text[0] == '/') need_full = true;
    }

    // Chrome anim tick (~20fps). Always tick when mascot is on — idle cat must move too.
    const bool mascot_on = Config::instance().mascot_anim;
    if ((splash_now || running_now || (mascot_on && !exiting_now && !splash_now)) &&
        now_tp - last_anim > std::chrono::milliseconds(50)) {
      std::lock_guard<std::mutex> g(st.mu);
      st.anim_frame++;
      if (!st.active_tool.empty()) {
        st.tool_anim = std::string("⚙ ") + st.active_tool;
        if (!st.running_agents.empty()) st.tool_anim += " · " + st.running_agents;
      } else if (!st.running_agents.empty()) {
        st.tool_anim = std::string("⚙ ") + st.running_agents;
      } else {
        st.tool_anim.clear();
      }
      if (!st.splash) anim_only = true;
      last_anim = now_tp;
    }
    (void)running_agents;

    // Splash: dedicated full-screen path (no transcript rebuild each tick)
    if (splash_now) {
      apply_boot_if_ready();
      int anim_frame = 0;
      int ms = 0;
      std::string boot_status;
      int boot_pct = 0;
      {
        std::lock_guard<std::mutex> g(st.mu);
        anim_frame = st.anim_frame;
        ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - st.splash_start)
                 .count();
        boot_status = st.boot_status;
        boot_pct = st.boot_pct;
      }
      tui::draw_splash_page(screen, anim_frame, ms, boot_status, boot_pct);
      screen.present(-1, -1, false);
      bool ready = boot_applied && st.boot_ready;
      if ((ready && ms >= 3600) || ms >= 10000) {
        apply_boot_if_ready();
        {
          std::lock_guard<std::mutex> g(st.mu);
          st.splash = false;
          st.bump();
        }
        screen.force_full_redraw();
        force_draw = true;
      }
      tui::Event ev;
      bool key = term.poll(ev, 16);
      if (key && ev.kind == tui::EventKind::Key && ms >= 1200) {
        apply_boot_if_ready();
        {
          std::lock_guard<std::mutex> g(st.mu);
          st.splash = false;
          st.bump();
        }
        screen.force_full_redraw();
        force_draw = true;
      }
      continue;
    } else {
      apply_boot_if_ready();
    }

    // open settings once splash finishes (first-run api_key)
    if (!st.splash && pending_settings && st.overlay == OverlayMode::None) {
      pending_settings = false;
      open_settings_overlay(st);
      st.settings_editing = true;
      st.settings_focus = 0;
      st.ov.selected = 0;
      st.settings_edit.text.clear();
      st.settings_edit.caret = 0;
      st.ov.input_mode = false;
      st.ov.footer = "paste api_key inline · Enter commit · s save · Esc quit";
      refresh_settings_lines(st);
      st.status = "set api_key";
      st.bump();
      append_line(st, LineKind::System,
                  "workspace: " + paths::to_utf8(paths::workspace()) + " · /help");
      need_full = true;
    }
    if (!st.splash && !pending_settings) {
      // ensure welcome hint once
      static bool welcomed = false;
      if (!welcomed) {
        welcomed = true;
        if (st.lines.empty()) {
          append_line(st, LineKind::System,
                      "workspace: " + paths::to_utf8(paths::workspace()) + " · /help");
        }
      }
    }
    if (std::chrono::steady_clock::now() - last_cleanup >
        std::chrono::minutes(std::max(1, Config::instance().cleanup_interval_min))) {
      store.background_cleanup_tick();
      last_cleanup = std::chrono::steady_clock::now();
    }

    std::vector<const SlashCmd*> comps;
    OverlayMode overlay_for_input = OverlayMode::None;
    {
      std::lock_guard<std::mutex> g(st.mu);
      overlay_for_input = st.overlay;
    }
    if (overlay_for_input == OverlayMode::None && !input.text.empty() && input.text[0] == '/' &&
        input.text.find(' ') == std::string::npos) {
      comps = slash_completions(input.text);
      if (comp_sel >= (int)comps.size()) comp_sel = 0;
    }

    bool show_caret = false;
    {
      OverlayMode ov = OverlayMode::None;
      bool ask_in = false;
      bool splash = false;
      {
        std::lock_guard<std::mutex> g(st.mu);
        ov = st.overlay;
        ask_in = st.ov.input_mode;
        splash = st.splash;
      }
      if (!splash && ov == OverlayMode::None) show_caret = true;
      else if (ov == OverlayMode::AskUser) show_caret = ask_in;
    }

    if (need_full) {
      render_app(screen, st, input, comps.empty() ? nullptr : &comps, comp_sel, caret_row, caret_col);
      screen.present(caret_row, caret_col, show_caret);
      {
        std::lock_guard<std::mutex> g(st.mu);
        drawn_epoch = st.ui_epoch;
        last_overlay = st.overlay;
      }
      last_input = input.text;
      last_caret = input.caret;
      last_comp_sel = comp_sel;
      cursor_show_cached = show_caret;
      anim_only = false;
      input_dirty = false;
    } else if (anim_only || input_dirty) {
      if (anim_only) {
        std::string status, tool_anim;
        bool running = false;
        int anim_frame = 0;
        {
          std::lock_guard<std::mutex> g(st.mu);
          running = st.running;
          anim_frame = st.anim_frame;
          status = st.status;
          tool_anim = st.tool_anim;
        }
        // Light chrome tick: top strip + composer separator (where ⚙ shell spins)
        tui::draw_brand_header_anim(screen, anim_frame, running, status, tool_anim);
        const int rows = screen.rows();
        constexpr int kStatus = 1;
        int input_h = last_composer_h;
        if (input_h < 2) input_h = 2;
        int sep_row = rows - kStatus - input_h - 1;
        tui::draw_status_separator(screen, sep_row, anim_frame, running, status, tool_anim);
      }
      if (input_dirty) {
        const int rows = screen.rows();
        const int cols = screen.cols();
        constexpr int kStatus = 1;
        const int hmax = std::max(2, std::min(10, rows / 3));
        int cr = 0, cc = 0;
        auto in_lines = input.wrapped(std::max(8, cols - 4), cr, cc);
        int input_h = (int)in_lines.size();
        if (input_h < 2) input_h = 2;
        if (input_h > hmax) input_h = hmax;
        int view_top = 0;
        if (cr >= input_h) view_top = cr - input_h + 1;
        const int input_top = rows - kStatus - input_h;
        tui::Style inbox{tui::Color::BrightYellow};
        inbox.bold = true;
        constexpr const char* kPrompt = "> ";
        const int prompt_w = 2;
        for (int i = 0; i < input_h; ++i) {
          screen.fill_row(input_top + i, {});
          int src = view_top + i;
          std::string line = src < (int)in_lines.size() ? in_lines[(size_t)src] : "";
          if (src == 0) {
            screen.put(input_top + i, 0, std::string(kPrompt) + line, inbox);
            if (!line.empty())
              screen.put(input_top + i, prompt_w, line, tui::Style{tui::Color::White});
          } else if (!line.empty()) {
            screen.put(input_top + i, prompt_w, line, tui::Style{tui::Color::White});
          }
          if (!comps.empty() && src == cr && overlay_for_input == OverlayMode::None) {
            auto* c = comps[(size_t)std::min(comp_sel, (int)comps.size() - 1)];
            std::string full = "/" + c->name;
            if (full.size() > input.text.size() &&
                full.compare(0, input.text.size(), input.text) == 0) {
              tui::Style gstyle{tui::Color::BrightBlack};
              gstyle.dim = true;
              screen.put(input_top + i, prompt_w + cc, full.substr(input.text.size()), gstyle);
            }
          }
        }
        caret_row = input_top + (cr - view_top);
        caret_col = prompt_w + cc;
      }
      screen.present(caret_row, caret_col, show_caret);
      last_input = input.text;
      last_caret = input.caret;
      last_comp_sel = comp_sel;
      cursor_show_cached = show_caret;
    } else if (show_caret != cursor_show_cached) {
      screen.present(caret_row, caret_col, show_caret);
      cursor_show_cached = show_caret;
    } else {
      term.set_ime_pos(caret_row, caret_col);
    }

    tui::Event ev;
    bool busy = need_full || anim_only || input_dirty;
    {
      std::lock_guard<std::mutex> g(st.mu);
      if (st.running || st.splash) busy = true;
    }
    if (!term.poll(ev, busy ? 16 : 50)) continue;

    // Typing in the main prompt is covered by input_dirty. Other events need a full frame.
    {
      bool main_prompt = false;
      {
        std::lock_guard<std::mutex> g(st.mu);
        main_prompt = !st.splash && st.overlay == OverlayMode::None;
      }
      bool typing = ev.kind == tui::EventKind::Paste ||
                    (ev.kind == tui::EventKind::Key &&
                     (ev.key == tui::Key::Char || ev.key == tui::Key::Newline ||
                      ev.key == tui::Key::Backspace || ev.key == tui::Key::Delete ||
                      ev.key == tui::Key::Left || ev.key == tui::Key::Right ||
                      ev.key == tui::Key::Home || ev.key == tui::Key::End ||
                      ev.key == tui::Key::Up || ev.key == tui::Key::Down));
      if (!(main_prompt && typing)) force_draw = true;
    }

        // Splash: key dismiss only after boot ready (and min time soft-skip)
    {
      bool on_splash = false;
      {
        std::lock_guard<std::mutex> g(st.mu);
        on_splash = st.splash;
      }
      if (on_splash) {
        if (ev.kind == tui::EventKind::Key || ev.kind == tui::EventKind::MouseClick ||
            ev.kind == tui::EventKind::MouseDown || ev.kind == tui::EventKind::Paste) {
          apply_boot_if_ready();
          auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - st.splash_start)
                        .count();
          if (boot_applied && ms >= 1200) {
            {
              std::lock_guard<std::mutex> g(st.mu);
              st.splash = false;
              st.bump();
            }
            screen.force_full_redraw();
          } else if (!boot_applied) {
            std::lock_guard<std::mutex> g(st.mu);
            st.boot_status =
                st.boot_status.empty() ? "still loading?" : st.boot_status + " · wait";
            st.bump();
          }
        }
        continue;
      }
    }

    // Overlay handling ? snapshot under lock (workers mutate overlay concurrently)
    OverlayMode cur_overlay = OverlayMode::None;
    bool ask_input_mode = false;
    {
      std::lock_guard<std::mutex> g(st.mu);
      cur_overlay = st.overlay;
      ask_input_mode = st.ov.input_mode;
    }

    if (cur_overlay == OverlayMode::Confirm) {
      if (ev.kind == tui::EventKind::Key) {
        auto finish_confirm = [&](bool allow) {
          {
            std::lock_guard<std::mutex> g(st.mu);
            st.confirm_result = allow;
            st.confirm_done = true;
          }
          st.cv.notify_all();
        };
        if (ev.key == tui::Key::Char && (ev.text == "y" || ev.text == "Y")) {
          finish_confirm(true);
        } else if (ev.key == tui::Key::Esc ||
                   (ev.key == tui::Key::Char && (ev.text == "n" || ev.text == "N"))) {
          finish_confirm(false);
        } else if (ev.key == tui::Key::Up) {
          std::lock_guard<std::mutex> g(st.mu);
          if (st.ov.selected > st.confirm_opt_min) st.ov.selected--;
        } else if (ev.key == tui::Key::Down) {
          std::lock_guard<std::mutex> g(st.mu);
          if (st.ov.selected + 1 < (int)st.ov.lines.size()) st.ov.selected++;
        } else if (ev.key == tui::Key::Enter) {
          bool allow = true;
          {
            std::lock_guard<std::mutex> g(st.mu);
            // Focused option: Allow is first selectable row
            allow = (st.ov.selected == st.confirm_opt_min);
            if (st.ov.selected >= 0 && st.ov.selected < (int)st.ov.lines.size()) {
              if (st.ov.lines[(size_t)st.ov.selected] == "Deny") allow = false;
              if (st.ov.lines[(size_t)st.ov.selected] == "Allow") allow = true;
            }
          }
          finish_confirm(allow);
        }
      }
      continue;
    }

    if (cur_overlay == OverlayMode::AskUser) {
      if (ev.kind == tui::EventKind::Paste && ask_input_mode) {
        std::lock_guard<std::mutex> g(st.mu);
        st.ov.input += ev.text;
        continue;
      }
      if (ev.kind == tui::EventKind::Key) {
        if (ev.key == tui::Key::Esc) {
          {
            std::lock_guard<std::mutex> g(st.mu);
            st.ask_result.clear();
            st.ask_done = true;
          }
          st.cv.notify_all();
        } else if (ev.key == tui::Key::Enter) {
          {
            std::lock_guard<std::mutex> g(st.mu);
            if (st.ov.input_mode) {
              st.ask_result = st.ov.input;
            } else if (st.ov.selected >= st.ask_opt_min &&
                       st.ov.selected < (int)st.ov.lines.size()) {
              st.ask_result = st.ov.lines[(size_t)st.ov.selected];
            }
            st.ask_done = true;
          }
          st.cv.notify_all();
        } else if (ev.key == tui::Key::Up && !ask_input_mode) {
          std::lock_guard<std::mutex> g(st.mu);
          if (st.ov.selected > st.ask_opt_min) st.ov.selected--;
        } else if (ev.key == tui::Key::Down && !ask_input_mode) {
          std::lock_guard<std::mutex> g(st.mu);
          if (st.ov.selected + 1 < (int)st.ov.lines.size()) st.ov.selected++;
        } else if (ev.key == tui::Key::Char && ask_input_mode) {
          std::lock_guard<std::mutex> g(st.mu);
          st.ov.input += ev.text;
        } else if (ev.key == tui::Key::Backspace && ask_input_mode) {
          std::lock_guard<std::mutex> g(st.mu);
          if (!st.ov.input.empty()) {
            size_t p = utf8::prev_cp(st.ov.input, st.ov.input.size());
            st.ov.input.erase(p);
          }
        }
      }
      continue;
    }

    if (cur_overlay == OverlayMode::Chats) {
      if (ev.kind == tui::EventKind::Key) {
        if (ev.key == tui::Key::Esc) {
          st.overlay = OverlayMode::None;
        } else if (ev.key == tui::Key::Char && (ev.text == "r" || ev.text == "R")) {
          open_chats_overlay(st, store);
        } else if (ev.key == tui::Key::Up && st.ov.selected > 0)
          st.ov.selected--;
        else if (ev.key == tui::Key::Down && st.ov.selected + 1 < (int)st.ov.lines.size())
          st.ov.selected++;
        else if (ev.key == tui::Key::Enter) {
          auto list = store.list(/*include_deleted=*/false);
          if (st.ov.selected >= 0 && st.ov.selected < (int)list.size()) {
            auto id = list[(size_t)st.ov.selected].id;
            if (id == st.chat_id) {
              st.overlay = OverlayMode::None;
              continue;
            }
            if (!switch_to_chat(id)) {
              append_line(st, LineKind::System, "switch failed");
            } else {
              ctx.agent = focused_agent_ptr();
              std::string tip = "now in [" + id + "] " + chat.meta.title;
              if (!chat.meta.parent_id.empty()) tip += " (sub?" + chat.meta.parent_id + ")";
              if (chat.meta.goal) tip += " [goal]";
              if (find_job(id) && find_job(id)->running.load()) tip += " · running";
              tip += " · /new starts another chat without stopping others";
              append_line(st, LineKind::System, tip);
            }
          }
          st.overlay = OverlayMode::None;
        }
      }
      continue;
    }

    if (cur_overlay == OverlayMode::Settings) {
      if (ev.kind == tui::EventKind::Key) {
        auto sync_main_cache = [&] {
          if (st.settings_page == AppState::SettingsPage::Main)
            st.settings_main_fields = st.settings_fields;
        };
        auto save_and_close = [&] {
          if (st.settings_editing) {
            st.settings_fields[(size_t)st.settings_focus].second = st.settings_edit.text;
            st.settings_editing = false;
          }
          sync_main_cache();
          apply_settings(st);
          st.overlay = OverlayMode::None;
          append_line(st, LineKind::System, "settings saved");
          client.set_api(cfg.base_url, cfg.api_key, cfg.model);
          client.set_thinking(cfg.thinking_enabled);
          client.set_reasoning_effort(cfg.reasoning_effort);
          st.model = cfg.model;
          st.think_hidden = !cfg.show_thinking;
          system = default_system_prompt(paths::to_utf8(paths::workspace()));
          if (g_skill_loader) system += g_skill_loader->system_block();
          agent.set_system_prompt(system);
        };
        auto quit_without_save = [&] {
          st.settings_editing = false;
          cfg.load();  // restore disk
          st.overlay = OverlayMode::None;
          append_line(st, LineKind::System, "settings discarded");
        };

        // --- page: Presets list ---
        if (st.settings_page == AppState::SettingsPage::Presets) {
          if (ev.key == tui::Key::Esc) {
            show_settings_main(st);
          } else if (ev.key == tui::Key::Up && st.ov.selected > 0) {
            st.ov.selected--;
            if (st.ov.selected < st.ov.list_scroll) st.ov.list_scroll = st.ov.selected;
          } else if (ev.key == tui::Key::Down && st.ov.selected + 1 < (int)st.ov.lines.size()) {
            st.ov.selected++;
          } else if (ev.key == tui::Key::Char && (ev.text == "a" || ev.text == "A")) {
            show_preset_edit(st, -1, true);
          } else if (ev.key == tui::Key::Char && (ev.text == "d" || ev.text == "D")) {
            if (!st.draft_presets.empty() && st.ov.selected >= 0 &&
                st.ov.selected < (int)st.draft_presets.size()) {
              st.draft_presets.erase(st.draft_presets.begin() + st.ov.selected);
              if (st.ov.selected >= (int)st.draft_presets.size() && st.ov.selected > 0)
                st.ov.selected--;
              refresh_settings_lines(st);
              st.ov.footer = "deleted · a add · Enter edit · Esc back";
            }
          } else if (ev.key == tui::Key::Enter) {
            if (!st.draft_presets.empty() && st.ov.selected >= 0 &&
                st.ov.selected < (int)st.draft_presets.size()) {
              show_preset_edit(st, st.ov.selected, false);
            }
          } else if (ev.key == tui::Key::Char && (ev.text == "s" || ev.text == "S")) {
            save_and_close();
          }
          continue;
        }

        // --- page: Preset edit ---
        if (st.settings_page == AppState::SettingsPage::PresetEdit) {
          if (ev.key == tui::Key::Esc) {
            if (st.settings_editing) {
              st.settings_editing = false;
              refresh_settings_lines(st);
              st.ov.footer = "Enter edit · s save preset · Esc back";
            } else {
              show_presets_list(st);
            }
          } else if (!st.settings_editing && ev.key == tui::Key::Char &&
                     (ev.text == "s" || ev.text == "S")) {
            if (commit_preset_edit(st)) {
              show_presets_list(st);
              st.ov.footer = "preset saved · a add · Enter edit · Esc back";
            } else {
              st.ov.footer = "need id + model · Enter edit · Esc back";
            }
          } else if (!st.settings_editing) {
            if (ev.key == tui::Key::Up && st.ov.selected > 0) {
              st.ov.selected--;
              st.settings_focus = st.ov.selected;
            } else if (ev.key == tui::Key::Down &&
                       st.ov.selected + 1 < (int)st.ov.lines.size()) {
              st.ov.selected++;
              st.settings_focus = st.ov.selected;
            } else if (ev.key == tui::Key::Enter) {
              auto& field = st.settings_fields[(size_t)st.settings_focus];
              auto opts = settings_enum_options(field.first);
              if (!opts.empty()) {
                cycle_setting_value(field.second, opts);
                refresh_settings_lines(st);
              } else {
                st.settings_editing = true;
                st.settings_edit.text = field.second;
                st.settings_edit.caret = st.settings_edit.text.size();
                refresh_settings_lines(st);
                st.ov.footer = "inline edit · Enter commit · Esc cancel";
              }
            }
          } else {
            if (ev.key == tui::Key::Enter) {
              st.settings_fields[(size_t)st.settings_focus].second = st.settings_edit.text;
              st.settings_editing = false;
              refresh_settings_lines(st);
              st.ov.selected = st.settings_focus;
              st.ov.footer = "Enter edit · s save preset · Esc back";
            } else if (ev.key == tui::Key::Char) {
              st.settings_edit.insert_utf8(ev.text);
              refresh_settings_lines(st);
            } else if (ev.key == tui::Key::Backspace) {
              st.settings_edit.backspace();
              refresh_settings_lines(st);
            } else if (ev.key == tui::Key::Left) {
              st.settings_edit.move_left();
              refresh_settings_lines(st);
            } else if (ev.key == tui::Key::Right) {
              st.settings_edit.move_right();
              refresh_settings_lines(st);
            }
          }
          continue;
        }

        // --- page: Main ---
        if (ev.key == tui::Key::Esc) {
          if (st.settings_editing) {
            st.settings_editing = false;
            refresh_settings_lines(st);
            st.ov.selected = st.settings_focus;
            st.ov.footer = "Enter cycle/edit · ↑↓ · s save · Esc quit";
          } else {
            quit_without_save();
          }
        } else if (!st.settings_editing && ev.key == tui::Key::Char &&
                   (ev.text == "s" || ev.text == "S")) {
          save_and_close();
        } else if (!st.settings_editing) {
          if (ev.key == tui::Key::Up && st.ov.selected > 0) {
            st.ov.selected--;
            st.settings_focus = st.ov.selected;
            if (st.ov.selected < st.ov.list_scroll) st.ov.list_scroll = st.ov.selected;
          } else if (ev.key == tui::Key::Down && st.ov.selected + 1 < (int)st.ov.lines.size()) {
            st.ov.selected++;
            st.settings_focus = st.ov.selected;
          } else if (ev.key == tui::Key::Enter) {
            auto& field = st.settings_fields[(size_t)st.settings_focus];
            if (field.first == "__nav_presets__") {
              sync_main_cache();
              show_presets_list(st);
            } else {
              auto opts = settings_enum_options(field.first);
              if (!opts.empty()) {
                cycle_setting_value(field.second, opts);
                sync_main_cache();
                refresh_settings_lines(st);
                st.ov.footer =
                    "cycled " + field.first + " ? " + field.second + " · s save · Esc quit";
              } else {
                st.settings_editing = true;
                st.settings_edit.text = field.second;
                st.settings_edit.caret = st.settings_edit.text.size();
                st.ov.input_mode = false;
                refresh_settings_lines(st);
                st.ov.footer = "inline edit · Enter commit · Esc cancel";
              }
            }
          }
        } else {
          if (ev.key == tui::Key::Enter) {
            st.settings_fields[(size_t)st.settings_focus].second = st.settings_edit.text;
            st.settings_editing = false;
            sync_main_cache();
            int keep = st.settings_focus;
            refresh_settings_lines(st);
            st.settings_focus = keep;
            st.ov.selected = keep;
            st.ov.footer = "Enter cycle/edit · ↑↓ · s save · Esc quit";
          } else if (ev.key == tui::Key::Char) {
            st.settings_edit.insert_utf8(ev.text);
            refresh_settings_lines(st);
          } else if (ev.key == tui::Key::Backspace) {
            st.settings_edit.backspace();
            refresh_settings_lines(st);
          } else if (ev.key == tui::Key::Left) {
            st.settings_edit.move_left();
            refresh_settings_lines(st);
          } else if (ev.key == tui::Key::Right) {
            st.settings_edit.move_right();
            refresh_settings_lines(st);
          }
        }
      }
      continue;
    }

    // Main view events
    if (ev.kind == tui::EventKind::MouseWheel) {
      std::lock_guard<std::mutex> g(st.mu);
      st.scroll += ev.mouse_dy;
      if (st.scroll < 0) st.scroll = 0;
      if (st.scroll > st.scroll_max) st.scroll = st.scroll_max;
      // scrolling clears selection (coords are viewport-relative)
      st.sel_on = false;
      st.sel_dragging = false;
      st.bump();
      continue;
    }

    // Mouse drag-select text in the transcript viewport
    if (ev.kind == tui::EventKind::MouseDown || ev.kind == tui::EventKind::MouseDrag ||
        ev.kind == tui::EventKind::MouseUp) {
      int mx = ev.mouse_x;
      int my = ev.mouse_y;
      int top = 0, bot = 0, cols = screen.cols(), rows = screen.rows();
      {
        std::lock_guard<std::mutex> g(st.mu);
        top = st.transcript_top;
        bot = st.transcript_bottom;
      }
      if (bot <= top) bot = rows - 3;
      auto clamp_pt = [&](int& r, int& c) {
        if (r < top) r = top;
        if (r >= bot) r = bot - 1;
        if (c < 0) c = 0;
        if (c >= cols) c = cols - 1;
      };

      if (ev.kind == tui::EventKind::MouseDown) {
        if (my >= top && my < bot && st.overlay == OverlayMode::None) {
          clamp_pt(my, mx);
          std::lock_guard<std::mutex> g(st.mu);
          st.sel_dragging = true;
          st.sel_on = true;
          st.sel_r0 = st.sel_r1 = my;
          st.sel_c0 = st.sel_c1 = mx;
          st.bump();
        } else {
          std::lock_guard<std::mutex> g(st.mu);
          st.sel_on = false;
          st.sel_dragging = false;
          st.bump();
        }
        continue;
      }
      if (ev.kind == tui::EventKind::MouseDrag) {
        bool dragging = false;
        {
          std::lock_guard<std::mutex> g(st.mu);
          dragging = st.sel_dragging;
        }
        if (dragging) {
          clamp_pt(my, mx);
          std::lock_guard<std::mutex> g(st.mu);
          st.sel_r1 = my;
          st.sel_c1 = mx;
          st.sel_on = true;
          st.bump();
        }
        continue;
      }
      if (ev.kind == tui::EventKind::MouseUp) {
        bool dragging = false;
        int r0, c0, r1, c1;
        {
          std::lock_guard<std::mutex> g(st.mu);
          dragging = st.sel_dragging;
          st.sel_dragging = false;
          if (dragging) {
            clamp_pt(my, mx);
            st.sel_r1 = my;
            st.sel_c1 = mx;
            st.sel_on = true;
          }
          r0 = st.sel_r0;
          c0 = st.sel_c0;
          r1 = st.sel_r1;
          c1 = st.sel_c1;
          st.bump();
        }
        // Click without move ? clear selection
        if (dragging && r0 == r1 && c0 == c1) {
          std::lock_guard<std::mutex> g(st.mu);
          st.sel_on = false;
          st.bump();
        } else if (dragging && (r0 != r1 || c0 != c1)) {
          // QuickEdit-style: releasing the drag copies selection (silent)
          int cr = 0, cc = 0;
          render_app(screen, st, input, comps.empty() ? nullptr : &comps, comp_sel, cr, cc);
          std::string sel = screen.selection_text(r0, c0, r1, c1);
          screen.present(cr, cc, true);
          {
            std::lock_guard<std::mutex> g(st.mu);
            drawn_epoch = st.ui_epoch;
          }
          if (!sel.empty()) (void)copy_text_to_clipboard(sel);
          force_draw = false;
        }
        continue;
      }
    }

    if (ev.kind == tui::EventKind::Paste) {
      if (!ev.text.empty()) {
        input.insert_utf8(ev.text);
        std::lock_guard<std::mutex> g(st.mu);
        st.scroll = 0;
      }
      continue;
    }
    if (ev.kind == tui::EventKind::Resize) {
      {
        std::lock_guard<std::mutex> g(st.mu);
        st.sel_on = false;
        st.sel_dragging = false;
      }
      screen.force_full_redraw();
      continue;
    }
    if (ev.kind != tui::EventKind::Key) continue;

    if (ev.key == tui::Key::CtrlC) {
      // Prefer copying active mouse selection
      bool had_sel = false;
      std::string sel;
      {
        std::lock_guard<std::mutex> g(st.mu);
        had_sel = st.sel_on;
        if (had_sel) {
          sel = screen.selection_text(st.sel_r0, st.sel_c0, st.sel_r1, st.sel_c1);
        }
      }
      if (had_sel && !sel.empty()) {
        if (copy_text_to_clipboard(sel)) {
          append_line(st, LineKind::System,
                      "copied selection (" + std::to_string(sel.size()) + " bytes)");
        } else {
          append_line(st, LineKind::System, "clipboard busy");
        }
        continue;
      }
      if (st.running) {
        stop_focused_job();
        append_line(st, LineKind::System, "stop requested (this chat only)");
      } else {
        begin_exit("saving session…");
      }
      continue;
    }
    if (ev.key == tui::Key::CtrlD) {
      begin_exit("saving session…");
      continue;
    }
    if (ev.key == tui::Key::CopyLast) {
      std::string last;
      {
        std::lock_guard<std::mutex> g(st.mu);
        if (st.sel_on) last = screen.selection_text(st.sel_r0, st.sel_c0, st.sel_r1, st.sel_c1);
      }
      if (last.empty()) last = collect_copy_text(st);
      if (last.empty()) {
        append_line(st, LineKind::System, "nothing to copy");
      } else if (copy_text_to_clipboard(last)) {
        append_line(st, LineKind::System,
                    "copied (" + std::to_string(last.size()) +
                        " bytes) · drag-select · Ctrl+C / Ctrl+Shift+C / /copy");
      } else {
        append_line(st, LineKind::System, "clipboard busy — try /copy");
      }
      continue;
    }

    // Tab / Enter on incomplete slash ? accept ghost
    if (!comps.empty() && input.text.find(' ') == std::string::npos) {
      std::string full = "/" + comps[(size_t)comp_sel]->name;
      if (ev.key == tui::Key::Tab ||
          (ev.key == tui::Key::Enter && input.text != full && input.text.size() < full.size())) {
        input.text = full;
        input.caret = input.text.size();
        continue;
      }
    }

    if (ev.key == tui::Key::Up) {
      if (!comps.empty()) {
        if (comp_sel > 0) comp_sel--;
      } else if (!input_hist.empty()) {
        if (hist_idx < 0) hist_idx = (int)input_hist.size() - 1;
        else if (hist_idx > 0)
          hist_idx--;
        input.text = input_hist[(size_t)hist_idx];
        input.caret = input.text.size();
      }
      continue;
    }
    if (ev.key == tui::Key::Down) {
      if (!comps.empty()) {
        if (comp_sel + 1 < (int)comps.size()) comp_sel++;
      } else if (hist_idx >= 0) {
        hist_idx++;
        if (hist_idx >= (int)input_hist.size()) {
          hist_idx = -1;
          input.text.clear();
          input.caret = 0;
        } else {
          input.text = input_hist[(size_t)hist_idx];
          input.caret = input.text.size();
        }
      }
      continue;
    }
    if (ev.key == tui::Key::PageUp) {
      std::lock_guard<std::mutex> g(st.mu);
      st.scroll = std::min(st.scroll_max, st.scroll + screen.rows() / 2);
      st.bump();
      continue;
    }
    if (ev.key == tui::Key::PageDown) {
      std::lock_guard<std::mutex> g(st.mu);
      st.scroll = std::max(0, st.scroll - screen.rows() / 2);
      st.bump();
      continue;
    }
    if (ev.key == tui::Key::Left) {
      input.move_left();
      continue;
    }
    if (ev.key == tui::Key::Right) {
      input.move_right();
      continue;
    }
    if (ev.key == tui::Key::Home) {
      input.move_home();
      continue;
    }
    if (ev.key == tui::Key::End) {
      input.move_end();
      continue;
    }
    if (ev.key == tui::Key::Backspace) {
      input.backspace();
      continue;
    }
    if (ev.key == tui::Key::Delete) {
      input.del_forward();
      continue;
    }
    if (ev.key == tui::Key::Newline) {
      input.insert_utf8("\n");
      {
        std::lock_guard<std::mutex> g(st.mu);
        st.scroll = 0;
      }
      continue;
    }
    if (ev.key == tui::Key::Char) {
      input.insert_utf8(ev.text);
      {
        std::lock_guard<std::mutex> g(st.mu);
        st.scroll = 0;  // follow latest when typing
      }
      continue;
    }
    if (ev.key == tui::Key::Enter) {
      std::string line = input.text;
      if (line.empty()) continue;
      input_hist.push_back(line);
      hist_idx = -1;
      input.text.clear();
      input.caret = 0;

      auto sr = handle_slash(line, ctx);
      {
        std::lock_guard<std::mutex> g(st.mu);
        st.think_hidden = ctx.think_hidden;
      }
      if (sr.handled) {
        term.set_title(std::string(kAppName) + " · " + paths::to_utf8(paths::workspace()));
        if (sr.ui_message == "__COPY_LAST__") {
          std::string last;
          {
            std::lock_guard<std::mutex> g(st.mu);
            if (st.sel_on) last = screen.selection_text(st.sel_r0, st.sel_c0, st.sel_r1, st.sel_c1);
          }
          if (last.empty()) last = collect_copy_text(st);
          if (last.empty()) {
            append_line(st, LineKind::System, "nothing to copy");
          } else {
            auto b64 = [](const std::string& s) {
              static const char* t =
                  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
              std::string o;
              int val = 0, valb = -6;
              for (unsigned char c : s) {
                val = (val << 8) + c;
                valb += 8;
                while (valb >= 0) {
                  o.push_back(t[(val >> valb) & 0x3F]);
                  valb -= 6;
                }
              }
              if (valb > -6) o.push_back(t[((val << 8) >> (valb + 8)) & 0x3F]);
              while (o.size() % 4) o.push_back('=');
              return o;
            };
            term.write_raw("\x1b]52;c;" + b64(last) + "\x07");
            if (copy_text_to_clipboard(last)) {
              append_line(st, LineKind::System,
                          "copied (" + std::to_string(last.size()) +
                              " bytes) · drag-select · Ctrl+C / Ctrl+Shift+C / /copy");
            } else {
              append_line(st, LineKind::System,
                          "OSC52 sent (" + std::to_string(last.size()) +
                              " bytes); native clipboard busy");
            }
          }
        } else if (!sr.ui_message.empty()) {
          append_line(st, LineKind::System, sr.ui_message);
        }
        if (sr.exit) {
          begin_exit("saving session…");
          continue;  // play exit anim in main loop, then request_quit
        }
        {
          std::lock_guard<std::mutex> g(st.mu);
          st.chat_id = chat.meta.id;
          st.chat_title = chat.meta.title;
          st.model = cfg.model;
          st.bump();
        }
        client.set_api(cfg.base_url, cfg.api_key, cfg.model);
        client.set_thinking(cfg.thinking_enabled);
        client.set_reasoning_effort(cfg.reasoning_effort);
        if (line.rfind("/goal", 0) == 0 && line.find("clear") == std::string::npos &&
            line.find("status") == std::string::npos && line.find("rounds") == std::string::npos &&
            line.size() > 6) {
          // Show the user's goal text + instruct Worker to finish with a full summary
          line = goal_first_turn_prompt(chat.goal_text);
        } else {
          continue;
        }
      } else if (chat.meta.goal) {
        // Continue in a goal chat: fold user text into goal (permanent) + one-shot note
        chat.goal_extra = line;
        if (!chat.goal_text.empty()) chat.goal_text += "\n\n";
        chat.goal_text += "[Added requirement]\n" + line;
        store.save(chat);
      }

      append_line(st, LineKind::User, line);
      if (cfg.api_key.empty()) {
        append_line(st, LineKind::Error, "Configure API key via /settings");
        continue;
      }
      start_agent(line);
    }
  }

  ui_alive = false;
  cancel_ui_prompts();
  request_quit();
  stop_worker();  // joins all job workers before stack teardown
  if (boot_thread.joinable()) boot_thread.join();
  apply_boot_if_ready();
  // begin_exit already persisted; keep a final safety save if we quit without it
  if (!st.exiting) persist_everything();
  if (p_ctx_agent) *p_ctx_agent = &agent;
  pinned_job.reset();
  term.shutdown();
  return 0;
}

int run_eval_once(const std::string& prompt, bool long_round) {
  paths::ensure_dirs();
  auto& cfg = Config::instance();
  cfg.load();
  if (cfg.api_key.empty()) {
    if (const char* k = std::getenv("DEEPSEEK_API_KEY")) cfg.api_key = k;
  }
  if (cfg.api_key.empty()) {
    std::fprintf(stderr, "no api key\n");
    return 1;
  }
  SessionStore store(paths::to_utf8(paths::chats_dir()));
  CreateChatOpts popts;
  popts.activate = true;
  std::string parent_id = store.create_chat("eval-parent", popts);

  ToolRegistry tools;
  register_builtin_tools(tools);
  tools.set_approve([](const std::string&, const std::string&) { return true; });
  tools.set_ask_user([](const nlohmann::json& spec) -> std::string {
    if (spec.contains("options") && spec["options"].is_array() && !spec["options"].empty())
      return spec["options"][0].get<std::string>();
    return "eval-default";
  });
  set_call_agent_handler([&](const std::string& task, const std::string& model,
                             const std::string& title) -> std::string {
    std::string use_model = cfg.model, use_key = cfg.api_key, use_url = cfg.base_url;
    if (!model.empty()) {
      if (auto* p = cfg.find_preset(model)) {
        use_model = p->model;
        if (!p->api_key.empty()) use_key = p->api_key;
        if (!p->base_url.empty()) use_url = p->base_url;
      } else
        use_model = model;
    }
    CreateChatOpts opts;
    opts.activate = false;
    opts.parent_id = parent_id;
    opts.sub_agent = true;
    std::string label = title.empty() ? ("sub: " + utf8::truncate_safe(task, 40)) : title;
    auto sid = store.create_chat(label, opts);
    store.set_running(sid, true);
    LlmClient sc(use_url, use_key, use_model);
    sc.set_thinking(cfg.thinking_enabled);
    sc.set_reasoning_effort(cfg.reasoning_effort);
    ToolRegistry stools;
    register_builtin_tools(stools);
    stools.set_approve(tools.approve());
    stools.set_ask_user(tools.ask_user());
    AgentLoop sa(&sc, &stools);
    sa.set_system_prompt(default_system_prompt(paths::to_utf8(paths::workspace())));
    std::string result;
    sa.run_turn(task, [&](const AgentEvent& ev) {
      if (ev.type == AgentEvent::Content) result += ev.text;
    });
    auto sub = store.load(sid);
    if (sub) {
      sub->messages = sa.messages_snapshot();
      sub->meta.running = false;
      sub->meta.estimated_tokens = sa.stats().estimated_total;
      store.save(*sub);
    } else {
      store.set_running(sid, false);
    }
    std::fprintf(stderr, "[call_agent] spawned %s parent=%s title=%s\n", sid.c_str(),
                 parent_id.c_str(), label.c_str());
    return "sub-agent chat `" + sid + "` (parent `" + parent_id + "`).\n" +
           utf8::truncate_safe(result, 4000);
  });

  LlmClient client(cfg.base_url, cfg.api_key, cfg.model);
  client.set_thinking(cfg.thinking_enabled);
  client.set_reasoning_effort(cfg.reasoning_effort);
  AgentLoop agent(&client, &tools);
  agent.set_system_prompt(default_system_prompt(paths::to_utf8(paths::workspace())));
  std::string out;
  agent.run_turn(prompt, [&](const AgentEvent& ev) {
    if (ev.type == AgentEvent::Content) {
      out += ev.text;
      std::fputs(ev.text.c_str(), stdout);
      std::fflush(stdout);
    } else if (ev.type == AgentEvent::ToolStart) {
      std::fprintf(stderr, "\n[tool…] %s", ev.tool_name.c_str());
      if (!ev.text.empty()) std::fprintf(stderr, "  %s", ev.text.c_str());
      std::fputc('\n', stderr);
    } else if (ev.type == AgentEvent::ToolProgress) {
      std::fprintf(stderr, "  [%s] %s\n", ev.tool_name.c_str(), ev.text.c_str());
      std::fflush(stderr);
    } else if (ev.type == AgentEvent::ToolEnd) {
      std::fprintf(stderr, "[tool…] %s (%zu B)\n", ev.tool_name.c_str(), ev.text.size());
      std::string prev = utf8::truncate_safe(ev.text, 160);
      if (!prev.empty()) std::fprintf(stderr, "  %s\n", prev.c_str());
    } else if (ev.type == AgentEvent::Error) {
      std::fprintf(stderr, "\n[error] %s\n", ev.text.c_str());
    }
  });
  if (long_round) {
    agent.run_turn("Continue and finish remaining work.", [&](const AgentEvent& ev) {
      if (ev.type == AgentEvent::Content) {
        std::fputs(ev.text.c_str(), stdout);
        std::fflush(stdout);
      }
    });
  }
  // Persist parent transcript for inspection
  {
    auto parent = store.load(parent_id);
    if (parent) {
      parent->messages = agent.messages_snapshot();
      parent->meta.running = false;
      parent->meta.estimated_tokens = agent.stats().estimated_total;
      store.save(*parent);
    }
  }
  std::fputc('\n', stdout);
  auto dir = paths::config_dir() / "eval_results";
  std::filesystem::create_directories(dir);
  auto path = dir / ("eval-" + std::to_string(std::time(nullptr)) + ".txt");
  std::ofstream f(path);
  f << prompt << "\n---\n" << out;
  std::fprintf(stderr, "saved %s\n", paths::to_utf8(path).c_str());
  return 0;
}

int run_tools_smoke() {
  paths::ensure_dirs();
  auto& cfg = Config::instance();
  cfg.load();
  // Auto-allow path actions for smoke (no UI)
  ToolRegistry tools;
  register_builtin_tools(tools);
  tools.set_approve([](const std::string&, const std::string&) { return true; });
  tools.set_ask_user([](const nlohmann::json& spec) -> std::string {
    return std::string("smoke-answer:") + spec.value("prompt", "");
  });
  SessionStore store(paths::to_utf8(paths::chats_dir()));
  set_call_agent_handler([&](const std::string& task, const std::string& /*model*/,
                             const std::string& title) -> std::string {
    CreateChatOpts opts;
    opts.activate = false;
    opts.parent_id = "c_smoke";
    opts.sub_agent = true;
    auto sid = store.create_chat(title.empty() ? "smoke-sub" : title, opts);
    store.set_running(sid, true);
    store.set_running(sid, false);
    auto c = store.load(sid);
    if (!c || c->meta.parent_id != "c_smoke" || c->meta.running || sid.empty() ||
        sid[0] != 'a') {
      return "smoke call_agent meta FAIL";
    }
    return "sub-agent chat `" + sid + "` ok task=" + utf8::truncate_safe(task, 40);
  });

  struct Case {
    const char* name;
    const char* args;
  };
  const Case cases[] = {
      {"glob", R"({"pattern":"*.md"})"},
      {"grep", R"({"pattern":"AgentLoop","path":"src","max_results":5})"},
      {"read", R"({"path":"docs/REQUIREMENTS.md","lines":"1-5"})"},
      {"read", R"({"path":"docs/REQUIREMENTS.md","lines":"2 - 3"})"},
      {"read", R"({"path":"docs/REQUIREMENTS.md","start":1,"end":2})"},
      {"shell", R"({"command":"echo termclerk-smoke-ok"})"},
      {"write", R"({"path":"_termclerk_smoke_write.txt","content":"hi"})"},
      {"git_diff", R"({})"},
      {"ask_user", R"({"prompt":"smoke?"})"},
      {"call_agent", R"({"task":"noop","title":"smoke-sub"})"},
      {"web_search", R"({"query":"termclerk terminal agent"})"},
  };

  int failed = 0;
  for (auto& c : cases) {
    std::fprintf(stderr, "smoke %s ... ", c.name);
    std::fflush(stderr);
    std::string out;
    try {
      out = tools.invoke(c.name, c.args);
    } catch (const std::exception& e) {
      out = std::string("EXC: ") + e.what();
    }
    bool ok = !out.empty() && out.find("tool exception:") == std::string::npos &&
              out.find("unknown tool:") == std::string::npos &&
              out.find("invalid tool arguments") == std::string::npos;
    // web_search may fail without network ? still count as soft ok if structured error
    if (std::string(c.name) == "web_search" && !out.empty()) ok = true;
    if (ok) {
      std::fprintf(stderr, "OK (%zu bytes) %s\n", out.size(),
                   utf8::truncate_safe(out, 80).c_str());
    } else {
      ++failed;
      std::fprintf(stderr, "FAIL %s\n", utf8::truncate_safe(out, 200).c_str());
    }
  }

  // write chunking: oversized content must be rejected with guidance
  {
    std::string big(9000, 'x');
    nlohmann::json j = {{"path", "_termclerk_smoke_big.txt"}, {"content", big}};
    auto out = tools.invoke("write", j.dump());
    if (out.find("ERROR:") == std::string::npos || out.find("append") == std::string::npos) {
      ++failed;
      std::fprintf(stderr, "smoke write_max FAIL %s\n", utf8::truncate_safe(out, 120).c_str());
    } else {
      std::fprintf(stderr, "smoke write_max OK (rejected oversized)\n");
    }
    // chunked path works
    auto a = tools.invoke("write", R"({"path":"_termclerk_smoke_chunk.txt","content":"AAA","append":false})");
    auto b = tools.invoke("write", R"({"path":"_termclerk_smoke_chunk.txt","content":"BBB","append":true})");
    if (a.find("wrote") == std::string::npos || b.find("appended") == std::string::npos) {
      ++failed;
      std::fprintf(stderr, "smoke write_append FAIL a=%s b=%s\n", a.c_str(), b.c_str());
    } else {
      std::fprintf(stderr, "smoke write_append OK\n");
    }
  }

  // Parse a realistic streamed tool_calls accumulation shape (OpenAI/DeepSeek)
  {
    std::map<int, ToolCall> tc_map;
    auto apply = [&](const char* json) {
      auto j = nlohmann::json::parse(json);
      for (auto& t : j["choices"][0]["delta"]["tool_calls"]) {
        int idx = t.value("index", 0);
        auto& slot = tc_map[idx];
        if (t.contains("id") && t["id"].is_string()) slot.id = t["id"].get<std::string>();
        if (t.contains("function")) {
          auto& fn = t["function"];
          if (fn.contains("name") && fn["name"].is_string())
            slot.name += fn["name"].get<std::string>();
          if (fn.contains("arguments") && fn["arguments"].is_string())
            slot.arguments += fn["arguments"].get<std::string>();
        }
      }
    };
    apply(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call_a","function":{"name":"glob","arguments":""}}]}}]})");
    apply(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"pat"}}]}}]})");
    apply(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"tern\":\"*.md\"}"}}]}}]})");
    apply(R"({"choices":[{"delta":{"tool_calls":[{"index":1,"id":"call_b","function":{"name":"read","arguments":"{\"path\":\"a.txt\"}"}}]}}]})");
    if (tc_map.size() != 2 || tc_map[0].name != "glob" || tc_map[1].name != "read" ||
        tc_map[0].arguments != R"({"pattern":"*.md"})") {
      ++failed;
      std::fprintf(stderr, "smoke parse_tool_calls FAIL map=%zu a.name=%s a.args=%s\n",
                   tc_map.size(), tc_map[0].name.c_str(), tc_map[0].arguments.c_str());
    } else {
      std::fprintf(stderr, "smoke parse_tool_calls OK\n");
    }
  }

  std::fprintf(stderr, "tools smoke done failed=%d\n", failed);
  return failed ? 1 : 0;
}

}  // namespace termclerk
