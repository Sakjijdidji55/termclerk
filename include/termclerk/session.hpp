#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "termclerk/llm.hpp"

namespace termclerk {

struct ChatMeta {
  std::string id;  // c1,c2… normal chats; a1,a2… call_agent sub-chats
  std::string title;
  std::string parent_id;  // non-empty if created by call_agent from another chat
  bool goal = false;
  bool running = false;
  bool deleted = false;
  int64_t deleted_at = 0;  // unix sec
  int64_t updated_at = 0;
  int prompt_tokens = 0;
  int completion_tokens = 0;
  int estimated_tokens = 0;
};

struct ChatData {
  ChatMeta meta;
  std::vector<Message> messages;
  std::string goal_text;
  std::string goal_extra;  // one-shot supplemental requirement note
  std::string plan_json;
};

struct CreateChatOpts {
  bool activate = true;   // write .active (false for sub-agents)
  std::string parent_id;  // link to parent chat when spawned by call_agent
  bool sub_agent = false; // force aN id (also implied by non-empty parent_id)
};

class SessionStore {
 public:
  explicit SessionStore(std::string dir);

  std::string create_chat(const std::string& title = "", CreateChatOpts opts = {});
  bool save(const ChatData& chat);
  std::optional<ChatData> load(const std::string& id);
  std::vector<ChatMeta> list(bool include_deleted = false);
  bool mark_delete(const std::string& id);
  bool restore(const std::string& id);
  /** Update running flag without rewriting the full message payload when possible. */
  bool set_running(const std::string& id, bool running);
  void purge_expired(int64_t older_than_sec = 86400);
  void background_cleanup_tick();  // call periodically

  std::string active_id() const;
  void set_active(const std::string& id);
  std::string load_active_id() const;  // from disk; empty if none

 private:
  mutable std::mutex mu_;
  std::string dir_;
  std::string active_;
  int next_c_ = 1;
  int next_a_ = 1;
  void scan_next_num_unlocked();
  bool save_unlocked(const ChatData& chat);
  std::optional<ChatData> load_unlocked(const std::string& id);
  std::filesystem::path path_for(const std::string& id) const;
  std::filesystem::path active_path() const;
};

}  // namespace termclerk
