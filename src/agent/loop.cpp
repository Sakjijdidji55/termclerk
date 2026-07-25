#include "termclerk/agent.hpp"

#include "termclerk/config.hpp"
#include "termclerk/log.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/utf8.hpp"
#include "termclerk/version.hpp"

#include <algorithm>
#include <cstdio>
#include <future>
#include <sstream>
#include <thread>

namespace termclerk {

namespace {
thread_local AgentLoop* t_tool_agent = nullptr;
}  // namespace

AgentLoop::ToolThreadBind::ToolThreadBind(AgentLoop* self) : prev_(t_tool_agent) {
  t_tool_agent = self;
}
AgentLoop::ToolThreadBind::~ToolThreadBind() { t_tool_agent = prev_; }

AgentLoop* AgentLoop::current_tool_agent() { return t_tool_agent; }

CompactReport AgentLoop::run_compact(const CompactOptions& opt) {
  std::lock_guard<std::mutex> g(msg_mu_);
  auto rep = compact_messages(messages_, system_, opt);
  std::string sys = system_;
  if (!extra_system_.empty()) {
    sys += "\n\n";
    sys += extra_system_;
  }
  auto br = measure_context(sys, messages_, /*tools_schema_bytes=*/0);
  // Status bar uses estimated_total; refresh from compacted payload (not stale API usage)
  stats_.prompt_tokens = static_cast<int>(br.total_bytes / 3);
  stats_.estimated_total = stats_.prompt_tokens;
  rep.system_pct = br.system_pct;
  rep.skill_pct = br.skill_pct;
  rep.tool_pct = br.tool_pct;
  rep.user_pct = br.user_pct;
  rep.asst_pct = br.asst_pct;
  return rep;
}

std::string AgentLoop::base_system_snapshot() const {
  std::lock_guard<std::mutex> g(msg_mu_);
  return system_;
}

bool AgentLoop::maybe_auto_compact(EventFn on_event) {
  auto& cfg = Config::instance();
  if (!cfg.auto_compact) return false;
  const int limit = cfg.context_limit;
  if (limit < 1000) return false;
  int pct = cfg.auto_compact_pct;
  if (pct < 50) pct = 50;
  if (pct > 99) pct = 99;
  const int threshold = static_cast<int>((static_cast<long long>(limit) * pct) / 100);

  size_t schema_b = 0;
  if (tools_) {
    try {
      schema_b = tools_->openai_tools_schema().dump().size();
    } catch (...) {
    }
  }

  CompactReport rep;
  int used = 0;
  {
    std::lock_guard<std::mutex> g(msg_mu_);
    std::string sys = system_;
    if (!extra_system_.empty()) {
      sys += "\n\n";
      sys += extra_system_;
    }
    auto br = measure_context(sys, messages_, schema_b);
    // Prefer last API prompt size; fall back to byte≈token estimate (÷3, CJK-friendly).
    int from_bytes = static_cast<int>(br.total_bytes / 3);
    used = stats_.prompt_tokens;
    if (stats_.estimated_total > used) used = stats_.estimated_total;
    if (from_bytes > used) used = from_bytes;
    if (used < threshold) return false;

    CompactOptions opt;
    opt.tool_rounds_to_keep = cfg.compact_keep_rounds;
    if (opt.tool_rounds_to_keep < 0) opt.tool_rounds_to_keep = 2;
    opt.kept_tool_max_bytes = 1500;
    opt.stub_preview_bytes = 100;
    // Near/over hard limit → keep fewer / shorter tool returns (main bulk of context)
    if (used >= limit) {
      opt.tool_rounds_to_keep = 0;  // stub ALL tool results
      opt.kept_tool_max_bytes = 800;
    } else if (used >= (threshold + limit) / 2) {
      opt.tool_rounds_to_keep = std::min(opt.tool_rounds_to_keep, 1);
      opt.kept_tool_max_bytes = 1000;
    }

    rep = compact_messages(messages_, system_, opt);
    // Refresh estimate so we don't immediately re-trigger with stale prompt_tokens
    auto after = measure_context(system_, messages_, schema_b);
    stats_.prompt_tokens = static_cast<int>(after.total_bytes / 3);
    stats_.estimated_total = stats_.prompt_tokens + stats_.completion_tokens;
  }

  Logger::instance().info(
      "auto-compact used≈" + std::to_string(used) + "/" + std::to_string(limit) + " thr=" +
      std::to_string(threshold) + " bytes " + std::to_string(rep.before_bytes) + "→" +
      std::to_string(rep.after_bytes));
  if (on_event) {
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "auto-compact (~%d/%d tok, %d%%) %zu→%zu bytes", used, limit, pct,
                  rep.before_bytes, rep.after_bytes);
    on_event({AgentEvent::Status, buf});
  }
  return true;
}

std::string default_system_prompt(const std::string& workspace) {
  std::ostringstream o;
  o << "You are " << kAppName
    << ", a terminal coding agent similar to Claude Code. "
       "You help the user with software engineering tasks in their workspace.\n\n"
       "Workspace: "
    << workspace
    << "\n\n"
       "Guidelines:\n"
       "- Prefer tools to investigate before editing.\n"
       "- Use read with line ranges (start-end) for large files; never assume full file fits.\n"
       "- write MUST be chunked for long files: first write overwrites, then write with "
       "append=true for each next chunk (soft limit write_max_bytes). Oversized single "
       "writes are rejected — stream multiple write tool calls instead.\n"
       "- Use grep/glob/code_tree/code_lookup to navigate large repos; choose tools yourself.\n"
       "- call_agent: spawn BACKGROUND sub-agents (tool returns immediately with start "
       "ack; finals arrive later as a resume message when siblings finish). "
       "Automatically decouple into moderate-sized independent tasks; prefer several "
       "balanced call_agent calls in one turn over one oversized dump. Use when 2+ "
       "independent pieces, context is long, or a focus would pollute this chat. "
       "You may continue other work after spawning; do not wait for child text in the "
       "tool result. Each creates a /chats entry.\n"
       "- For multi-step work inside this chat, use plan.\n"
       "- shell runs in an isolated child process; crashes/timeouts return text to you "
       "and never kill TermClerk. Prefer finite commands; set timeout_sec for long jobs.\n"
       "- Images (.png/.jpg/.jpeg/.webp/.gif paths or http image URLs): call "
       "describe_image(path=... or url=...). Requires vision_model in /settings "
       "(OpenAI-compatible vision model / preset). Do not pretend you can see pixels "
       "without that tool.\n"
       "- Be concise in final answers; show reasoning via thinking channel.\n";

  const auto& cfg = Config::instance();
  o << "\nCurrent model: " << cfg.model << "\n";
  if (!cfg.vision_model.empty())
    o << "Vision model: " << cfg.vision_model << " (via describe_image)\n";
  else
    o << "Vision model: (not set — describe_image will ask user to configure "
         "vision_model)\n";
  if (!cfg.presets.empty()) {
    o << "\nAvailable model presets (ids the user configured). "
         "To change the active model, call switch_model with a preset id; "
         "the user must approve before the switch applies:\n";
    for (const auto& p : cfg.presets) {
      o << "- `" << p.id << "` → " << p.model;
      if (!p.reasoning_effort.empty()) o << " (effort=" << p.reasoning_effort << ")";
      o << "\n";
    }
  } else {
    o << "\nNo model presets configured yet. User can add them in Settings "
         "(preset.add_*). You may still call switch_model with a raw model name "
         "(requires approval).\n";
  }
  return o.str();
}

AgentLoop::AgentLoop(LlmClient* client, ToolRegistry* tools) : client_(client), tools_(tools) {}

void AgentLoop::set_system_prompt(const std::string& s) {
  std::lock_guard<std::mutex> g(msg_mu_);
  system_ = s;
}
void AgentLoop::set_messages(std::vector<Message> msgs) {
  std::lock_guard<std::mutex> g(msg_mu_);
  messages_ = std::move(msgs);
}
std::vector<Message> AgentLoop::messages_snapshot() const {
  std::lock_guard<std::mutex> g(msg_mu_);
  return messages_;
}
void AgentLoop::mutate_messages(const std::function<void(std::vector<Message>&)>& fn) {
  std::lock_guard<std::mutex> g(msg_mu_);
  fn(messages_);
}
AgentStats AgentLoop::stats() const {
  std::lock_guard<std::mutex> g(msg_mu_);
  return stats_;
}
void AgentLoop::reset_stats() {
  std::lock_guard<std::mutex> g(msg_mu_);
  stats_ = {};
}
void AgentLoop::set_stats(AgentStats s) {
  std::lock_guard<std::mutex> g(msg_mu_);
  stats_ = std::move(s);
}
void AgentLoop::set_extra_system(const std::string& s) {
  std::lock_guard<std::mutex> g(msg_mu_);
  extra_system_ = s;
}
void AgentLoop::request_stop() { stop_ = true; }
void AgentLoop::enqueue_user(const std::string& text) {
  std::lock_guard<std::mutex> g(queue_mu_);
  user_queue_.push_back(text);
}

size_t AgentLoop::queued_count() const {
  std::lock_guard<std::mutex> g(queue_mu_);
  return user_queue_.size();
}

bool AgentLoop::pop_queued(std::string* out) {
  std::lock_guard<std::mutex> g(queue_mu_);
  if (user_queue_.empty()) return false;
  if (out) *out = std::move(user_queue_.back());
  user_queue_.pop_back();
  return true;
}

std::vector<std::string> AgentLoop::queued_snapshot() const {
  std::lock_guard<std::mutex> g(queue_mu_);
  return {user_queue_.begin(), user_queue_.end()};
}

std::string AgentLoop::build_system() const {
  std::lock_guard<std::mutex> g(msg_mu_);
  std::string s = system_;
  if (!extra_system_.empty()) {
    s += "\n\n";
    s += extra_system_;
  }
  return s;
}

std::string AgentLoop::system_prompt_snapshot() const { return build_system(); }

std::string AgentLoop::format_request_dump(const std::vector<Message>& req,
                                          const nlohmann::json& tools_schema) const {
  std::ostringstream o;
  o << "=== TermClerk request dump ===\n";
  o << "messages: " << req.size() << "\n";
  if (!tools_schema.is_null() && tools_schema.is_array()) {
    o << "tools_schema: " << tools_schema.size() << " tools, "
      << tools_schema.dump().size() << " bytes\n";
  }
  o << "\n";
  for (size_t i = 0; i < req.size(); ++i) {
    const auto& m = req[i];
    o << "----- [" << i << "] role=" << m.role;
    if (!m.name.empty()) o << " name=" << m.name;
    if (!m.tool_call_id.empty()) o << " tool_call_id=" << m.tool_call_id;
    o << " bytes=" << m.content.size() << " -----\n";
    o << m.content << "\n";
    if (m.reasoning_content && !m.reasoning_content->empty()) {
      o << "----- reasoning_content bytes=" << m.reasoning_content->size() << " -----\n";
      o << *m.reasoning_content << "\n";
    }
    for (size_t t = 0; t < m.tool_calls.size(); ++t) {
      o << "----- tool_call[" << t << "] " << m.tool_calls[t].name << " id=" << m.tool_calls[t].id
        << " -----\n";
      o << m.tool_calls[t].arguments << "\n";
    }
    o << "\n";
  }
  if (!tools_schema.is_null() && tools_schema.is_array() && !tools_schema.empty()) {
    o << "===== tools schema (OpenAI) =====\n";
    o << tools_schema.dump(2) << "\n";
  }
  return o.str();
}

std::string AgentLoop::last_request_dump() const {
  std::lock_guard<std::mutex> g(msg_mu_);
  return last_request_dump_;
}

std::string AgentLoop::preview_request_dump() const {
  std::vector<Message> req;
  nlohmann::json schema = nlohmann::json::array();
  {
    std::lock_guard<std::mutex> g(msg_mu_);
    Message sys;
    sys.role = "system";
    sys.content = system_;
    if (!extra_system_.empty()) {
      sys.content += "\n\n";
      sys.content += extra_system_;
    }
    req.push_back(std::move(sys));
    for (auto& m : messages_) req.push_back(m);
  }
  if (tools_) schema = tools_->openai_tools_schema();
  return format_request_dump(req, schema);
}

void AgentLoop::execute_tools_parallel(const std::vector<ToolCall>& calls, EventFn on_event) {
  if (calls.empty()) return;

  auto compact_args = [](const std::string& args) -> std::string {
    if (args.empty()) return {};
    std::string s = args;
    for (char& ch : s) {
      if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
    }
    std::string out;
    out.reserve(s.size());
    bool sp = false;
    for (char ch : s) {
      if (ch == ' ') {
        if (!sp) out.push_back(ch);
        sp = true;
      } else {
        out.push_back(ch);
        sp = false;
      }
    }
    // Keep enough JSON for the UI to show real parameters (not just the tool name)
    return utf8::truncate_safe(out, 600);
  };

  auto is_fs_mutator = [](const std::string& name) {
    return name == "write" || name == "write_many" || name == "edit";
  };

  Logger::instance().info("agent tools begin count=" + std::to_string(calls.size()));

  // 1) Announce every tool up front (UI paints while work runs)
  for (auto& c : calls) {
    Logger::instance().info("agent tool start name=" + c.name + " id=" + c.id +
                            " args_bytes=" + std::to_string(c.arguments.size()));
    if (on_event) {
      AgentEvent ev{AgentEvent::ToolStart, compact_args(c.arguments), c.name, c.id};
      on_event(ev);
    }
  }

  struct Slot {
    ToolCall call;
    std::string out;
    bool ready = false;
    bool mutator = false;
  };
  std::vector<Slot> slots(calls.size());
  for (size_t i = 0; i < calls.size(); ++i) {
    slots[i].call = calls[i];
    slots[i].mutator = is_fs_mutator(calls[i].name);
  }

  auto run_one = [this, on_event](Slot& slot) {
    ToolThreadBind bind(this);  // compact_context / overlays must see THIS agent
    ToolProgressBind progress([&](const std::string& msg) {
      if (!on_event || msg.empty()) return;
      AgentEvent ev{AgentEvent::ToolProgress, msg, slot.call.name, slot.call.id};
      on_event(ev);
    });
    std::string out;
    try {
      out = tools_->invoke(slot.call.name, slot.call.arguments);
    } catch (const std::exception& e) {
      out = std::string("tool error: ") + e.what();
    } catch (...) {
      out = "tool error: unknown";
    }
    out = utf8::ensure_valid(out);
    size_t maxb = static_cast<size_t>(Config::instance().tool_result_max_bytes);
    out = utf8::truncate_safe(out, maxb);
    slot.out = std::move(out);
    slot.ready = true;
  };

  // 2a) Non-mutating tools in parallel (UI ToolEnd fired on this thread after join)
  std::vector<std::future<void>> futs;
  for (size_t i = 0; i < slots.size(); ++i) {
    if (slots[i].mutator) continue;
    futs.push_back(std::async(std::launch::async, [this, i, &slots, &run_one]() {
      run_one(slots[i]);
      Logger::instance().info("agent tool end name=" + slots[i].call.name +
                              " out_bytes=" + std::to_string(slots[i].out.size()));
    }));
  }
  for (auto& f : futs) {
    if (stop_) break;
    try {
      f.get();
    } catch (const std::exception& e) {
      Logger::instance().error(std::string("tool future: ") + e.what());
    }
  }
  for (size_t i = 0; i < slots.size(); ++i) {
    if (slots[i].mutator || !slots[i].ready) continue;
    if (on_event) {
      AgentEvent ev{AgentEvent::ToolEnd, slots[i].out, slots[i].call.name, slots[i].call.id};
      on_event(ev);
    }
  }

  // 2b) write/edit/write_many SEQUENTIALLY in call order (chunked append must not race)
  for (size_t i = 0; i < slots.size(); ++i) {
    if (stop_) break;
    if (!slots[i].mutator) continue;
    run_one(slots[i]);
    Logger::instance().info("agent tool end name=" + slots[i].call.name +
                            " out_bytes=" + std::to_string(slots[i].out.size()));
    if (on_event) {
      AgentEvent ev{AgentEvent::ToolEnd, slots[i].out, slots[i].call.name, slots[i].call.id};
      on_event(ev);
    }
  }

  // 3) Append tool messages in original call order (API / tool_call_id pairing)
  {
    std::lock_guard<std::mutex> g(msg_mu_);
    for (auto& s : slots) {
      Message tm;
      tm.role = "tool";
      tm.tool_call_id = s.call.id;
      tm.name = s.call.name;
      tm.content = s.ready ? s.out : std::string("(stopped before tool finished)");
      messages_.push_back(std::move(tm));
    }
  }
  Logger::instance().info("agent tools done");
}

void AgentLoop::run_turn(const std::string& user_text, EventFn on_event) {
  stop_ = false;
  running_ = true;
  {
    std::lock_guard<std::mutex> g(msg_mu_);
    Logger::instance().info("agent turn start bytes=" + std::to_string(user_text.size()) +
                            " msgs=" + std::to_string(messages_.size()));
    Message u;
    u.role = "user";
    u.content = user_text;
    messages_.push_back(std::move(u));
  }
  if (on_event) on_event({AgentEvent::Status, "running"});

  client_->set_tools(tools_ ? tools_->openai_tools_schema() : nlohmann::json::array());
  if (tools_) {
    auto names = tools_->names();
    std::string joined;
    for (size_t i = 0; i < names.size(); ++i) {
      if (i) joined += ",";
      joined += names[i];
    }
    Logger::instance().info("agent tools schema count=" + std::to_string(names.size()) +
                            " [" + joined + "]");
  }

  try {
    while (!stop_) {
      maybe_auto_compact(on_event);
      if (stop_) break;
      std::vector<Message> req;
      {
        std::lock_guard<std::mutex> g(msg_mu_);
        // Task queue: inject pending user turns before each LLM call
        {
          std::lock_guard<std::mutex> q(queue_mu_);
          while (!user_queue_.empty()) {
            Message u;
            u.role = "user";
            u.content = user_queue_.front();
            user_queue_.pop_front();
            messages_.push_back(std::move(u));
          }
        }
        Message sys;
        sys.role = "system";
        // Already holding msg_mu_ — do not call build_system() (would deadlock).
        sys.content = system_;
        if (!extra_system_.empty()) {
          sys.content += "\n\n";
          sys.content += extra_system_;
        }
        req.push_back(std::move(sys));
        for (auto& m : messages_) req.push_back(m);
        nlohmann::json schema =
            tools_ ? tools_->openai_tools_schema() : nlohmann::json::array();
        last_request_dump_ = format_request_dump(req, schema);
      }

      auto result = client_->chat(
          req, true, [&](const StreamDelta& d) {
            if (stop_) return;
            if (on_event) {
              if (!d.reasoning.empty())
                on_event({AgentEvent::Reasoning, d.reasoning});
              if (!d.content.empty()) on_event({AgentEvent::Content, d.content});
              if (d.prompt_tokens || d.completion_tokens) {
                AgentEvent u{AgentEvent::Usage};
                u.prompt_tokens = d.prompt_tokens;
                u.completion_tokens = d.completion_tokens;
                on_event(u);
              }
            }
          });

      if (!result.ok()) {
        Logger::instance().error("llm chat failed: " + result.error);
        if (on_event) on_event({AgentEvent::Error, result.error});
        break;
      }
      Logger::instance().info(
          "llm ok content=" + std::to_string(result.message.content.size()) +
          " reason=" +
          std::to_string(result.message.reasoning_content
                             ? result.message.reasoning_content->size()
                             : 0) +
          " tools=" + std::to_string(result.message.tool_calls.size()) +
          " prompt_tok=" + std::to_string(result.prompt_tokens) +
          " completion_tok=" + std::to_string(result.completion_tokens));
      for (size_t i = 0; i < result.message.tool_calls.size(); ++i) {
        auto& tc = result.message.tool_calls[i];
        Logger::instance().info(
            "llm tool_call[" + std::to_string(i) + "] name=" + tc.name +
            " id=" + tc.id + " args=" + utf8::truncate_safe(tc.arguments, 120));
      }

      {
        std::lock_guard<std::mutex> g(msg_mu_);
        stats_.prompt_tokens = result.prompt_tokens;
        stats_.completion_tokens += result.completion_tokens;
        stats_.reasoning_tokens += result.reasoning_tokens;
        stats_.estimated_total = stats_.prompt_tokens + stats_.completion_tokens;
        messages_.push_back(result.message);
      }

      if (result.message.tool_calls.empty()) {
        bool more = false;
        {
          std::lock_guard<std::mutex> g(queue_mu_);
          more = !user_queue_.empty();
        }
        if (more && !stop_) continue;
        break;
      }

      execute_tools_parallel(result.message.tool_calls, on_event);
      if (stop_) break;
    }
  } catch (const std::exception& e) {
    Logger::instance().error(std::string("agent: ") + e.what());
    if (on_event) on_event({AgentEvent::Error, e.what()});
  }

  running_ = false;
  Logger::instance().info(std::string("agent turn end ") + (stop_ ? "stopped" : "done") +
                          " msgs=" + std::to_string(messages_snapshot().size()));
  if (on_event) on_event({AgentEvent::Done, stop_ ? "stopped" : "done"});
}

}  // namespace termclerk
