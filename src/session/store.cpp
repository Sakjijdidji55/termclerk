#include "termclerk/session.hpp"

#include "termclerk/config.hpp"
#include "termclerk/log.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <nlohmann/json.hpp>

namespace termclerk {

static int64_t now_sec() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

SessionStore::SessionStore(std::string dir) : dir_(std::move(dir)) {
  std::error_code ec;
  std::filesystem::create_directories(paths::from_utf8(dir_), ec);
  std::lock_guard<std::mutex> g(mu_);
  scan_next_num_unlocked();
  active_ = load_active_id();
}

void SessionStore::scan_next_num_unlocked() {
  next_c_ = 1;
  next_a_ = 1;
  std::error_code ec;
  auto root = paths::from_utf8(dir_);
  for (auto& e : std::filesystem::directory_iterator(root, ec)) {
    auto name = e.path().stem().string();
    if (name.size() < 2) continue;
    try {
      int n = std::stoi(name.substr(1));
      if (name[0] == 'c' && n >= next_c_) next_c_ = n + 1;
      if (name[0] == 'a' && n >= next_a_) next_a_ = n + 1;
    } catch (...) {
    }
  }
}

std::filesystem::path SessionStore::path_for(const std::string& id) const {
  return paths::from_utf8(dir_) / (id + ".json");
}

std::filesystem::path SessionStore::active_path() const {
  return paths::from_utf8(dir_) / ".active";
}

std::string SessionStore::load_active_id() const {
  try {
    std::ifstream in(active_path());
    if (!in) return {};
    std::string id;
    std::getline(in, id);
    while (!id.empty() && (id.back() == '\r' || id.back() == '\n' || id.back() == ' ')) id.pop_back();
    return id;
  } catch (...) {
    return {};
  }
}

std::string SessionStore::active_id() const {
  std::lock_guard<std::mutex> g(mu_);
  return active_;
}

void SessionStore::set_active(const std::string& id) {
  std::lock_guard<std::mutex> g(mu_);
  active_ = id;
  try {
    std::ofstream out(active_path());
    if (out) out << id;
  } catch (...) {
  }
}

std::string SessionStore::create_chat(const std::string& title, CreateChatOpts opts) {
  std::lock_guard<std::mutex> g(mu_);
  const bool as_sub = opts.sub_agent || !opts.parent_id.empty();
  std::string id = as_sub ? ("a" + std::to_string(next_a_++)) : ("c" + std::to_string(next_c_++));
  ChatData c;
  c.meta.id = id;
  c.meta.title = title.empty() ? id : title;
  c.meta.parent_id = opts.parent_id;
  c.meta.updated_at = now_sec();
  save_unlocked(c);
  if (opts.activate) {
    active_ = id;
    try {
      std::ofstream out(active_path());
      if (out) out << id;
    } catch (...) {
    }
  }
  return id;
}

bool SessionStore::save_unlocked(const ChatData& chat) {
  try {
    nlohmann::json j;
    j["id"] = chat.meta.id;
    j["title"] = chat.meta.title;
    j["parent_id"] = chat.meta.parent_id;
    j["goal"] = chat.meta.goal;
    j["running"] = chat.meta.running;
    j["deleted"] = chat.meta.deleted;
    j["deleted_at"] = chat.meta.deleted_at;
    j["updated_at"] = now_sec();
    j["prompt_tokens"] = chat.meta.prompt_tokens;
    j["completion_tokens"] = chat.meta.completion_tokens;
    j["estimated_tokens"] = chat.meta.estimated_tokens;
    j["goal_text"] = chat.goal_text;
    j["goal_extra"] = chat.goal_extra;
    j["plan_json"] = chat.plan_json;
    nlohmann::json arr = nlohmann::json::array();
    for (auto& m : chat.messages) arr.push_back(m.to_api_json());
    j["messages"] = arr;
    std::ofstream out(path_for(chat.meta.id), std::ios::binary);
    if (!out) {
      Logger::instance().error("session save: cannot open " + chat.meta.id);
      return false;
    }
    out << utf8::ensure_valid(j.dump(2));
    if (!out.good()) {
      Logger::instance().error("session save: write failed " + chat.meta.id);
      return false;
    }
    Logger::instance().debug("persist chat=" + chat.meta.id +
                             " running=" + std::string(chat.meta.running ? "1" : "0"));
    return true;
  } catch (const std::exception& e) {
    Logger::instance().error(std::string("session save: ") + e.what());
    return false;
  }
}

bool SessionStore::save(const ChatData& chat) {
  std::lock_guard<std::mutex> g(mu_);
  return save_unlocked(chat);
}

std::optional<ChatData> SessionStore::load_unlocked(const std::string& id) {
  try {
    auto path = path_for(id);
    std::error_code ec;
    auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz == 0) return std::nullopt;  // skip empty/corrupt stubs (avoid parse spam)
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    nlohmann::json j;
    in >> j;
    ChatData c;
    c.meta.id = j.value("id", id);
    c.meta.title = j.value("title", id);
    c.meta.parent_id = j.value("parent_id", "");
    c.meta.goal = j.value("goal", false);
    c.meta.running = j.value("running", false);
    c.meta.deleted = j.value("deleted", false);
    c.meta.deleted_at = j.value("deleted_at", (int64_t)0);
    c.meta.updated_at = j.value("updated_at", (int64_t)0);
    c.meta.prompt_tokens = j.value("prompt_tokens", 0);
    c.meta.completion_tokens = j.value("completion_tokens", 0);
    c.meta.estimated_tokens = j.value("estimated_tokens", 0);
    c.goal_text = j.value("goal_text", "");
    c.goal_extra = j.value("goal_extra", "");
    c.plan_json = j.value("plan_json", "");
    if (j.contains("messages") && j["messages"].is_array()) {
      for (auto& m : j["messages"]) c.messages.push_back(Message::from_api_json(m));
    }
    return c;
  } catch (const std::exception& e) {
    Logger::instance().error(std::string("session load: ") + e.what());
    return std::nullopt;
  }
}

std::optional<ChatData> SessionStore::load(const std::string& id) {
  std::lock_guard<std::mutex> g(mu_);
  return load_unlocked(id);
}

bool SessionStore::set_running(const std::string& id, bool running) {
  std::lock_guard<std::mutex> g(mu_);
  auto c = load_unlocked(id);
  if (!c) return false;
  c->meta.running = running;
  return save_unlocked(*c);
}

std::vector<ChatMeta> SessionStore::list(bool include_deleted) {
  std::lock_guard<std::mutex> g(mu_);
  std::vector<ChatMeta> out;
  std::error_code ec;
  auto root = paths::from_utf8(dir_);
  for (auto& e : std::filesystem::directory_iterator(root, ec)) {
    if (e.path().extension() != ".json") continue;
    auto id = e.path().stem().string();
    auto c = load_unlocked(id);
    if (!c) continue;
    if (c->meta.deleted && !include_deleted) continue;
    out.push_back(c->meta);
  }
  std::sort(out.begin(), out.end(), [](const ChatMeta& a, const ChatMeta& b) {
    if (a.updated_at != b.updated_at) return a.updated_at > b.updated_at;
    return a.id > b.id;
  });
  return out;
}

bool SessionStore::mark_delete(const std::string& id) {
  std::lock_guard<std::mutex> g(mu_);
  auto c = load_unlocked(id);
  if (!c) return false;
  c->meta.deleted = true;
  c->meta.deleted_at = now_sec();
  return save_unlocked(*c);
}

bool SessionStore::restore(const std::string& id) {
  std::lock_guard<std::mutex> g(mu_);
  auto c = load_unlocked(id);
  if (!c) return false;
  c->meta.deleted = false;
  c->meta.deleted_at = 0;
  return save_unlocked(*c);
}

void SessionStore::purge_expired(int64_t older_than_sec) {
  auto now = now_sec();
  for (auto& m : list(true)) {
    if (!m.deleted) continue;
    if (m.deleted_at > 0 && now - m.deleted_at >= older_than_sec) {
      std::lock_guard<std::mutex> g(mu_);
      std::error_code ec;
      std::filesystem::remove(path_for(m.id), ec);
      Logger::instance().info("purged chat " + m.id);
    }
  }
}

void SessionStore::background_cleanup_tick() {
  int hours = 24;
  try {
    hours = Config::instance().delete_purge_hours;
  } catch (...) {
  }
  if (hours < 1) hours = 1;
  purge_expired(static_cast<int64_t>(hours) * 3600);
}

}  // namespace termclerk
