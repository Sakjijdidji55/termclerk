#pragma once
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "termclerk/llm.hpp"
#include "termclerk/memory.hpp"
#include "termclerk/tools.hpp"

namespace termclerk {

struct AgentEvent {
  enum Type {
    Reasoning,
    Content,
    ToolStart,
    ToolProgress,  // mid-tool status (e.g. web_search provider fallback)
    ToolEnd,
    Status,
    Error,
    Usage,
    Done
  } type;
  std::string text;
  std::string tool_name;
  std::string tool_id;
  int prompt_tokens = 0;
  int completion_tokens = 0;
};

using EventFn = std::function<void(const AgentEvent&)>;

struct AgentStats {
  int prompt_tokens = 0;
  int completion_tokens = 0;
  int reasoning_tokens = 0;
  int estimated_total = 0;
};

class AgentLoop {
 public:
  AgentLoop(LlmClient* client, ToolRegistry* tools);

  void set_system_prompt(const std::string& s);
  void set_messages(std::vector<Message> msgs);
  /** Thread-safe copy for UI / persist / switch (never return a live reference). */
  std::vector<Message> messages_snapshot() const;
  /** Locked mutation (compact tool, etc.). */
  void mutate_messages(const std::function<void(std::vector<Message>&)>& fn);

  AgentStats stats() const;
  void reset_stats();
  void set_stats(AgentStats s);

  // Run until no tool calls or stop requested. May process queued user turns.
  void run_turn(const std::string& user_text, EventFn on_event);

  void request_stop();
  bool stopping() const { return stop_.load(); }
  bool running() const { return running_.load(); }

  // Queue additional user message while running.
  void enqueue_user(const std::string& text);
  size_t queued_count() const;
  /** Remove the last queued task (most recently enqueued). Returns false if empty. */
  bool pop_queued(std::string* out = nullptr);
  /** Snapshot of pending user turns (front = next to run). */
  std::vector<std::string> queued_snapshot() const;

  void set_extra_system(const std::string& s);  // e.g. goal append

  /** Compact messages + base system under msg_mu_ (safe for tool threads). */
  CompactReport run_compact(const CompactOptions& opt);
  /** Base system prompt only (no goal extra), thread-safe. */
  std::string base_system_snapshot() const;

  /** Assembled system string (base + extra), thread-safe. */
  std::string system_prompt_snapshot() const;

  /**
   * Bind this AgentLoop as the target for tools that need a live session
   * (compact_context). Uses thread_local so parallel tool threads stay safe.
   */
  struct ToolThreadBind {
    explicit ToolThreadBind(AgentLoop* self);
    ~ToolThreadBind();
    ToolThreadBind(const ToolThreadBind&) = delete;
    ToolThreadBind& operator=(const ToolThreadBind&) = delete;

   private:
    AgentLoop* prev_ = nullptr;
  };
  static AgentLoop* current_tool_agent();
  /** Last request body text sent to the LLM (roles + contents). Empty until first call. */
  std::string last_request_dump() const;
  /** Build a dump of what would be sent on the next LLM call (current state). */
  std::string preview_request_dump() const;

 private:
  void execute_tools_parallel(const std::vector<ToolCall>& calls, EventFn on_event);
  /** If near context_limit, compact in-place and notify via Status event. */
  bool maybe_auto_compact(EventFn on_event);
  std::string build_system() const;
  std::string format_request_dump(const std::vector<Message>& req,
                                  const nlohmann::json& tools_schema) const;

  LlmClient* client_;
  ToolRegistry* tools_;
  std::string system_;
  std::string extra_system_;
  std::vector<Message> messages_;
  AgentStats stats_;
  std::string last_request_dump_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> running_{false};
  mutable std::mutex queue_mu_;
  mutable std::mutex msg_mu_;  // messages_ + stats_ + last_request_dump_
  std::deque<std::string> user_queue_;
};

std::string default_system_prompt(const std::string& workspace);

/** Goal-mode helpers (Worker extra system + Reviewer prompts). */
std::string goal_worker_extra(const std::string& goal, int round, int max_rounds,
                              const std::string& extra_once = {});
/** First-turn user prompt shown in UI and sent to Worker (includes goal text). */
std::string goal_first_turn_prompt(const std::string& goal);
std::string goal_reviewer_system();
std::string goal_reviewer_user(const std::string& goal, const std::string& worker_summary);
nlohmann::json parse_reviewer_json(const std::string& raw);

}  // namespace termclerk
