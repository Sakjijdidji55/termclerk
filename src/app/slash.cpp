#include "termclerk/slash.hpp"
#include "termclerk/repl.hpp"

#include "termclerk/agent.hpp"
#include "termclerk/config.hpp"
#include "termclerk/log.hpp"
#include "termclerk/memory.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/plan.hpp"
#include "termclerk/version.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace termclerk {

static std::vector<SlashCmd> g_cmds = {
    {"help", "/help", "显示全部命令说明（只显示在界面，不会发给模型）"},
    {"stop", "/stop", "停止当前对话的 agent，以及它拉起的全部子代理；并取消权限/询问弹窗"},
    {"clear", "/clear", "清空当前对话的消息与 token 计数；对话 id 不变"},
    {"new", "/new [title]",
     "新建并切换到空对话。title=可选标题；省略则用首条消息自动起名。其他对话后台继续跑"},
    {"chats", "/chats", "打开对话列表。●/[current]=当前对话；[goal]=Goal 模式；可随时切换"},
    {"switch", "/switch [id]",
     "切换到指定对话。id=对话编号（如 c6、a3）；省略 id 则打开与 /chats 相同的选择器"},
    {"queue", "/queue", "列出当前对话等待执行的用户任务队列（agent 忙时入队的消息）"},
    {"pop", "/pop", "删除任务队列里最后一条（最近加入的那条）"},
    {"save", "/save", "立刻把当前对话写入磁盘（平时也会自动保存）"},
    {"persist", "/persist", "同 /save"},
    {"exit", "/exit", "停止全部 agent、保存会话后退出程序"},
    {"settings", "/settings", "打开设置浮层（API、模型、限额、worker/reviewer 等）"},
    {"compact", "/compact [n|deep [n]]",
     "压缩当前上下文（默认只压 tool 返回，不压纯回复/思考）。"
     "n=保留最近几条 tool；n=0 全部 stub。deep=深度压缩：顺带截断长 assistant 正文与 reasoning"},
    {"context", "/context",
     "显示上下文占用占比（按字节估计）：sys/skill/tool/user/asst/schema，不含 UI 提示"},
    {"context_limit", "/context_limit [n]",
     "查看或设置上下文窗口分母（token 量级）。n=正整数（>=1000）；省略则只显示当前值。"
     "用于状态栏占比，以及 auto_compact 触发阈值。也可在 /settings 里改"},
    {"prompt", "/prompt [save|last|preview]",
     "查看发给模型的完整提示词。save=保存到日志目录；last=上次实际发送；preview=即将发送；"
     "省略参数默认 last"},
    {"goal", "/goal …",
     "Goal 模式（Worker 干活 + Reviewer 审查，直到目标完成）。\n"
     "      /goal <目标描述>     新建对话并开启 Goal\n"
     "      /goal here <描述>   在当前对话开启 Goal（也可用 --here）\n"
     "      /goal status        查看当前目标与轮数上限\n"
     "      /goal clear         取消 Goal（对话变回普通对话）\n"
     "      /goal rounds <n>    设置最大审查轮数；n=0 表示不限制"},
    {"ungoal", "/ungoal", "取消当前对话的 Goal 模式，变成普通对话（同 /goal clear）"},
    {"delete", "/delete …",
     "软删除对话（先从列表隐藏，purge 前可 /restore）。\n"
     "      /delete             删除当前对话\n"
     "      /delete <id>        删除指定 id\n"
     "      /delete a2~         删除 a2 及编号更大的全部 a* 子对话\n"
     "      /delete a~ / c~     删除全部子对话 / 全部普通对话\n"
     "      /delete all         删除全部并新建当前对话"},
    {"restore", "/restore [id]",
     "恢复软删除的对话。省略 id=列出可恢复项；id=恢复指定对话"},
    {"think", "/think [on|off]",
     "显示或隐藏模型思考文本。on=显示；off=隐藏；省略参数则在两者间切换"},
    {"model", "/model [id]",
     "查看或切换模型预设。省略 id=列出当前模型与预设；id=预设名（在 /settings 里配置）"},
    {"copy", "/copy", "复制选中文本或最近一条助手回复（也可用拖选后 Ctrl+C）"},
    {"plan", "/plan", "显示当前对话的 plan 清单（[wait]/[doing]/[done]）"},
    {"tools", "/tools", "列出全部已注册工具名与简介"},
    {"skills", "/skills", "重新加载并列出全部 Skill"},
    {"inventory", "/inventory", "同时列出 tools 与 skills"},
    {"log", "/log [n]", "显示日志路径，并打印最近 n 行（默认 20）"},
    {"cd", "/cd [path]",
     "查看或切换工作区根路径（工具读写/ shell 的基准目录）。\n"
     "      /cd                 显示当前工作区\n"
     "      /cd <路径>          切换到该目录（支持 ~、相对路径、绝对路径）\n"
     "      /workspace …       同 /cd"},
    {"workspace", "/workspace [path]", "同 /cd：查看或切换工作区根路径"},
};

const std::vector<SlashCmd>& all_slash_commands() { return g_cmds; }

std::vector<const SlashCmd*> slash_completions(const std::string& prefix) {
  std::string p = prefix;
  if (!p.empty() && p[0] == '/') p.erase(0, 1);
  std::vector<const SlashCmd*> out;
  for (auto& c : g_cmds) {
    if (p.empty() || c.name.rfind(p, 0) == 0) out.push_back(&c);
  }
  std::sort(out.begin(), out.end(),
            [](auto* a, auto* b) { return a->name.size() > b->name.size(); });
  return out;
}

extern void shell_request_stop();

static std::string format_tools(ToolRegistry* tools) {
  if (!tools) return "(tools registry unavailable)";
  auto names = tools->names();
  std::sort(names.begin(), names.end());
  std::ostringstream o;
  o << "Tools (" << names.size() << "):\n";
  for (auto& n : names) {
    auto* spec = tools->get(n);
    o << "  " << n;
    if (spec && !spec->description.empty()) {
      std::string d = spec->description;
      if (d.size() > 90) d = d.substr(0, 87) + "...";
      o << "  - " << d;
    }
    o << "\n";
  }
  return o.str();
}

static std::string format_skills(SkillLoader* skills) {
  if (!skills) return "(skills loader unavailable)";
  auto& list = skills->skills();
  std::ostringstream o;
  o << "Skills (" << list.size() << "):\n";
  if (list.empty()) {
    o << "  (none - install via skill_install or drop files in skills dir)\n";
    return o.str();
  }
  for (auto& s : list) {
    o << "  " << s.name;
    if (!s.description.empty()) {
      std::string d = s.description;
      if (d.size() > 90) d = d.substr(0, 87) + "...";
      o << "  - " << d;
    }
    o << "\n";
  }
  return o.str();
}

SlashResult handle_slash(const std::string& line, ReplContext& ctx) {
  SlashResult r;
  if (line.empty() || line[0] != '/') return r;
  r.handled = true;

  std::istringstream is(line);
  std::string cmd;
  is >> cmd;
  std::string rest;
  std::getline(is, rest);
  if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);

  auto eq = [&](const char* n) { return cmd == n || cmd == std::string("/") + n; };

  if (eq("help") || cmd == "/?") {
    std::ostringstream o;
    o << kAppName << " " << kAppVersion << " 命令说明\n"
      << "写法约定: <必填>  [可选]  | 表示多选一\n"
      << "（斜杠命令只显示在界面，不会发给模型）\n\n";
    for (auto& c : g_cmds) {
      o << c.usage << "\n  " << c.help << "\n\n";
    }
    r.ui_message = o.str();
    return r;
  }
  if (eq("exit") || eq("quit")) {
    r.exit = true;
    r.ui_message = "bye";
    return r;
  }
  if (eq("stop")) {
    if (ctx.stop_focused) {
      ctx.stop_focused();
      r.ui_message = "stop requested — current chat + sub-agents (ask/approve cancelled)";
    } else {
      if (ctx.focused_agent) {
        if (auto* ag = ctx.focused_agent()) ag->request_stop();
      } else if (ctx.agent) {
        ctx.agent->request_stop();
      }
      shell_request_stop();
      r.ui_message = "stop requested (current chat)";
    }
    return r;
  }
  if (eq("clear")) {
    if (ctx.agent) {
      ctx.agent->set_messages({});
      ctx.agent->reset_stats();
    }
    if (ctx.chat) {
      ctx.chat->messages.clear();
      ctx.chat->plan_json.clear();
      ctx.chat->meta.prompt_tokens = 0;
      ctx.chat->meta.completion_tokens = 0;
      ctx.chat->meta.estimated_tokens = 0;
      if (ctx.store) ctx.store->save(*ctx.chat);
    }
    if (ctx.clear_transcript) ctx.clear_transcript();
    r.ui_message = "cleared conversation (chat id kept; tokens reset)";
    return r;
  }
  if (eq("save") || eq("persist")) {
    if (ctx.agent && ctx.chat && ctx.store) {
      ctx.chat->messages = ctx.agent->messages_snapshot();
      if (ctx.store->save(*ctx.chat))
        r.ui_message = "saved " + ctx.chat->meta.id + " (" +
                       std::to_string(ctx.chat->messages.size()) + " messages)";
      else
        r.ui_message = "save failed";
    } else {
      r.ui_message = "nothing to save";
    }
    return r;
  }
  if (eq("new")) {
    if (!ctx.store) {
      r.ui_message = "no store";
      return r;
    }
    if (ctx.create_and_focus) {
      auto id = ctx.create_and_focus(rest);
      r.ui_message = "created " + id + " (other chats keep running in background)";
    } else {
      if (ctx.agent && ctx.chat) {
        ctx.chat->messages = ctx.agent->messages_snapshot();
        ctx.store->save(*ctx.chat);
      }
      auto id = ctx.store->create_chat(rest);
      auto c = ctx.store->load(id);
      if (c && ctx.chat) *ctx.chat = *c;
      if (ctx.agent) ctx.agent->set_messages({});
      if (ctx.clear_transcript) ctx.clear_transcript();
      r.ui_message = "created " + id;
    }
    return r;
  }
  if (eq("chats")) {
    if (ctx.open_chats) ctx.open_chats();
    else r.ui_message = "chats overlay unavailable";
    return r;
  }
  if (eq("switch") || eq("sw")) {
    if (rest.empty()) {
      if (ctx.open_chats) ctx.open_chats();
      else r.ui_message = "chats overlay unavailable";
      return r;
    }
    if (ctx.switch_chat) {
      if (ctx.switch_chat(rest)) {
        r.ui_message = "switched to [" + rest + "]";
        if (ctx.chat) r.ui_message += " " + ctx.chat->meta.title;
      } else {
        r.ui_message = "switch failed: " + rest + " (try /chats)";
      }
    } else {
      r.ui_message = "switch unavailable";
    }
    return r;
  }
  if (eq("queue")) {
    auto* ag = ctx.focused_agent ? ctx.focused_agent() : ctx.agent;
    if (!ag) {
      r.ui_message = "no agent";
      return r;
    }
    auto q = ag->queued_snapshot();
    if (q.empty()) {
      r.ui_message = "queue empty (0 pending)";
      return r;
    }
    std::ostringstream o;
    o << "Queued tasks (" << q.size() << ") — next runs first:\n";
    for (size_t i = 0; i < q.size(); ++i) {
      std::string t = q[i];
      if (t.size() > 100) t = t.substr(0, 97) + "...";
      o << "  " << (i + 1) << ". " << t << "\n";
    }
    o << "(/pop removes the last item)";
    r.ui_message = o.str();
    return r;
  }
  if (eq("pop")) {
    auto* ag = ctx.focused_agent ? ctx.focused_agent() : ctx.agent;
    if (!ag) {
      r.ui_message = "no agent";
      return r;
    }
    std::string popped;
    if (!ag->pop_queued(&popped)) {
      r.ui_message = "queue empty — nothing to pop";
      return r;
    }
    if (popped.size() > 120) popped = popped.substr(0, 117) + "...";
    r.ui_message = "popped last task: " + popped + "\nremaining: " +
                   std::to_string(ag->queued_count());
    return r;
  }
  if (eq("settings")) {
    if (ctx.open_settings) ctx.open_settings();
    else r.ui_message = "settings unavailable";
    return r;
  }
  if (eq("compact")) {
    CompactOptions opt;
    opt.tool_rounds_to_keep = Config::instance().compact_keep_rounds;
    // /compact deep [n]  or  /compact [n]  — deep = also trim assistant text/reasoning
    std::string rest_trim = rest;
    while (!rest_trim.empty() && (rest_trim.front() == ' ' || rest_trim.front() == '\t'))
      rest_trim.erase(rest_trim.begin());
    if (rest_trim.rfind("deep", 0) == 0) {
      opt.deep = true;
      rest_trim = rest_trim.size() > 4 ? rest_trim.substr(4) : std::string{};
      while (!rest_trim.empty() && (rest_trim.front() == ' ' || rest_trim.front() == '\t'))
        rest_trim.erase(rest_trim.begin());
    }
    if (!rest_trim.empty()) {
      try {
        opt.tool_rounds_to_keep = std::stoi(rest_trim);
      } catch (...) {
      }
    }
    if (ctx.agent || ctx.focused_agent) {
      auto* ag = ctx.focused_agent ? ctx.focused_agent() : ctx.agent;
      if (!ag) ag = ctx.agent;
      if (!ag) {
        r.ui_message = "no agent";
        return r;
      }
      // Compact the live agent's own system_ + messages (not a detached REPL copy)
      CompactReport rep = ag->run_compact(opt);
      if (ctx.system_prompt && ag == ctx.agent)
        *ctx.system_prompt = ag->base_system_snapshot();
      char buf[256];
      snprintf(buf, sizeof(buf),
               "compact%s %zu→%zu | sys=%.1f%% skill=%.1f%% tool=%.1f%% user=%.1f%% asst=%.1f%%",
               opt.deep ? " deep" : "", rep.before_bytes, rep.after_bytes, rep.system_pct,
               rep.skill_pct, rep.tool_pct, rep.user_pct, rep.asst_pct);
      r.ui_message = buf;
      if (ctx.refresh_context_stats) ctx.refresh_context_stats();
      if (ctx.store && ctx.chat) {
        ctx.chat->messages = ag->messages_snapshot();
        ctx.store->save(*ctx.chat);
      }
    }
    return r;
  }
  if (eq("context")) {
    auto* ag = ctx.focused_agent ? ctx.focused_agent() : ctx.agent;
    if (!ag) {
      r.ui_message = "no agent";
      return r;
    }
    std::string sys = ag->system_prompt_snapshot();
    auto msgs = ag->messages_snapshot();
    size_t schema_b = 0;
    if (ctx.tools) {
      auto schema = ctx.tools->openai_tools_schema();
      schema_b = schema.dump().size();
    }
    auto b = measure_context(sys, msgs, schema_b);
    std::ostringstream o;
    o << format_context_breakdown(b) << "\n"
      << "(byte estimate of what the model sees; UI lines like /help are NOT included)\n"
      << "sys = base system (+ goal extra); skill = ## Skills block; "
         "tool = tool results + tool_call args; schema = tools JSON definitions";
    r.ui_message = o.str();
    return r;
  }
  if (eq("prompt")) {
    auto* ag = ctx.focused_agent ? ctx.focused_agent() : ctx.agent;
    if (!ag) {
      r.ui_message = "no agent";
      return r;
    }
    // default/last/save → last API payload; preview → current assembled state
    bool use_last = (rest != "preview");
    std::string dump = use_last ? ag->last_request_dump() : ag->preview_request_dump();
    if (dump.empty()) dump = ag->preview_request_dump();
    if (dump.empty()) {
      r.ui_message = "no prompt yet (send a message first)";
      return r;
    }
    std::string head = dump;
    if (head.size() > 3500) {
      head = head.substr(0, 3500) + "\n… truncated in UI — full dump on disk …\n";
    }
    std::ostringstream o;
    o << head;
    paths::ensure_dirs();
    std::string id = ctx.chat ? ctx.chat->meta.id : "chat";
    auto path = paths::logs_dir() / ("prompt_" + id + ".txt");
    {
      std::ofstream out(path, std::ios::binary);
      out << dump;
    }
    o << "\n[saved " << paths::to_utf8(path) << "  " << dump.size() << " bytes]\n"
      << "call_agent: system = default_system_prompt + sub-agent line; user = task.\n"
      << "/prompt [last|save] = last API call · /prompt preview = current assemble";
    r.ui_message = o.str();
    return r;
  }
  if (eq("think")) {
    if (rest == "on" || rest == "show" || rest == "1")
      ctx.think_hidden = false;
    else if (rest == "off" || rest == "hide" || rest == "0")
      ctx.think_hidden = true;
    else
      ctx.think_hidden = !ctx.think_hidden;
    Config::instance().show_thinking = !ctx.think_hidden;
    Config::instance().save();
    r.ui_message = ctx.think_hidden ? "thinking: hidden  (/think on to show)"
                                    : "thinking: visible  (/think off to hide)";
    return r;
  }
  if (eq("delete") || eq("delete_chat")) {
    if (!ctx.store) {
      r.ui_message = "no store";
      return r;
    }
    auto hours = Config::instance().delete_purge_hours;
    auto switch_away_if_needed = [&](const std::vector<std::string>& deleted_ids) {
      if (!ctx.chat) return;
      bool hit = false;
      for (auto& id : deleted_ids) {
        if (id == ctx.chat->meta.id) {
          hit = true;
          break;
        }
      }
      if (!hit) return;
      // Prefer another live chat; otherwise create fresh
      auto live = ctx.store->list(false);
      if (!live.empty()) {
        auto c = ctx.store->load(live.front().id);
        if (c) {
          *ctx.chat = *c;
          if (ctx.agent) ctx.agent->set_messages(c->messages);
          if (ctx.clear_transcript) ctx.clear_transcript();
          ctx.store->set_active(c->meta.id);
          return;
        }
      }
      auto nid = ctx.store->create_chat("chat");
      auto c = ctx.store->load(nid);
      if (c) *ctx.chat = *c;
      if (ctx.agent) ctx.agent->set_messages({});
      if (ctx.clear_transcript) ctx.clear_transcript();
    };

    auto parse_id = [](const std::string& id, char& pref, int& num) -> bool {
      if (id.size() < 2 || (id[0] != 'a' && id[0] != 'c')) return false;
      pref = id[0];
      try {
        num = std::stoi(id.substr(1));
        return num > 0;
      } catch (...) {
        return false;
      }
    };

    std::string spec = rest;
    if (spec.empty() && ctx.chat) spec = ctx.chat->meta.id;

    std::vector<std::string> targets;
    if (spec == "all") {
      for (auto& m : ctx.store->list(false)) targets.push_back(m.id);
    } else if (spec == "a~" || spec == "c~") {
      char want = spec[0];
      for (auto& m : ctx.store->list(false)) {
        if (!m.id.empty() && m.id[0] == want) targets.push_back(m.id);
      }
    } else if (spec.size() >= 2 && spec.back() == '~') {
      // a2~ / c10~ : same prefix, number >= N
      std::string base = spec.substr(0, spec.size() - 1);
      char pref = 0;
      int from = 0;
      if (!parse_id(base, pref, from)) {
        r.ui_message = "usage: /delete [id] | a2~ | a~ | c~ | all";
        return r;
      }
      for (auto& m : ctx.store->list(false)) {
        char p = 0;
        int n = 0;
        if (parse_id(m.id, p, n) && p == pref && n >= from) targets.push_back(m.id);
      }
    } else {
      targets.push_back(spec);
    }

    if (targets.empty()) {
      r.ui_message = "nothing to delete";
      return r;
    }

    // Persist current before mass-delete
    if (ctx.agent && ctx.chat) {
      ctx.chat->messages = ctx.agent->messages_snapshot();
      ctx.store->save(*ctx.chat);
    }

    int ok = 0;
    std::vector<std::string> done;
    for (auto& id : targets) {
      if (ctx.store->mark_delete(id)) {
        ++ok;
        done.push_back(id);
      }
    }

    if (spec == "all") {
      auto nid = ctx.store->create_chat("chat");
      auto c = ctx.store->load(nid);
      if (c) *ctx.chat = *c;
      if (ctx.agent) ctx.agent->set_messages({});
      if (ctx.clear_transcript) ctx.clear_transcript();
      r.ui_message = "deleted " + std::to_string(ok) + " chat(s); new chat " + nid +
                     "; restore via /restore <id> within " + std::to_string(hours) + "h";
    } else {
      switch_away_if_needed(done);
      std::ostringstream o;
      o << "marked deleted: " << ok;
      if (ok <= 5) {
        o << " [";
        for (size_t i = 0; i < done.size(); ++i) {
          if (i) o << ",";
          o << done[i];
        }
        o << "]";
      } else if (!done.empty()) {
        o << " [" << done.front() << "?" << done.back() << "]";
      }
      o << "; hidden from /chats; /restore <id> within " << hours << "h";
      if (ctx.chat) o << "; now in " << ctx.chat->meta.id;
      r.ui_message = o.str();
    }
    return r;
  }
  if (eq("restore")) {
    if (!ctx.store) {
      r.ui_message = "no store";
      return r;
    }
    if (rest.empty()) {
      auto all = ctx.store->list(true);
      std::ostringstream o;
      o << "soft-deleted chats (use /restore <id>):\n";
      int n = 0;
      for (auto& m : all) {
        if (!m.deleted) continue;
        ++n;
        o << "  " << m.id << "  " << m.title;
        if (m.deleted_at > 0) o << "  (marked)";
        o << "\n";
      }
      if (n == 0) o << "  (none)\n";
      o << "purge after " << Config::instance().delete_purge_hours << "h";
      r.ui_message = o.str();
      return r;
    }
    if (ctx.store->restore(rest))
      r.ui_message = "restored " + rest + " - open via /chats";
    else
      r.ui_message = "restore failed (unknown id or already purged)";
    return r;
  }
  if (eq("cd") || eq("workspace")) {
    if (rest.empty()) {
      r.ui_message = "workspace: " + paths::to_utf8(paths::workspace());
      return r;
    }
    std::string arg = rest;
    if (arg.size() >= 2 && ((arg.front() == '"' && arg.back() == '"') ||
                            (arg.front() == '\'' && arg.back() == '\''))) {
      arg = arg.substr(1, arg.size() - 2);
    }
    std::filesystem::path target;
    if (arg == "~" || arg.rfind("~/", 0) == 0 || arg.rfind("~\\", 0) == 0) {
      target = paths::home_dir();
      if (arg.size() > 1) target /= arg.substr(2);
    } else {
      target = paths::from_utf8(arg);
      if (!target.is_absolute()) target = paths::workspace() / target;
    }
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(target, ec);
    if (!ec) target = std::move(canon);
    else target = std::filesystem::absolute(target);
    if (!std::filesystem::is_directory(target, ec)) {
      r.ui_message = "not a directory: " + rest;
      return r;
    }
    paths::set_workspace(target);
    std::filesystem::current_path(target, ec);
    paths::ensure_dirs();
    if (ctx.skills) ctx.skills->reload();
    const std::string sys = default_system_prompt(paths::to_utf8(paths::workspace()));
    if (ctx.system_prompt) *ctx.system_prompt = sys;
    if (ctx.agent) ctx.agent->set_system_prompt(sys);
    if (ctx.focused_agent) {
      if (auto* fa = ctx.focused_agent()) fa->set_system_prompt(sys);
    }
    r.ui_message = "workspace -> " + paths::to_utf8(paths::workspace());
    return r;
  }
  if (eq("tools")) {
    r.ui_message = format_tools(ctx.tools);
    return r;
  }
  if (eq("skills")) {
    if (ctx.skills) ctx.skills->reload();
    r.ui_message = format_skills(ctx.skills);
    return r;
  }
  if (eq("inventory")) {
    if (ctx.skills) ctx.skills->reload();
    r.ui_message = format_tools(ctx.tools) + "\n" + format_skills(ctx.skills);
    return r;
  }
  if (eq("log")) {
    auto& log = Logger::instance();
    size_t n = 20;
    if (!rest.empty()) {
      try {
        n = static_cast<size_t>(std::max(1, std::stoi(rest)));
      } catch (...) {
      }
    }
    if (n > 100) n = 100;
    std::ostringstream o;
    o << "log file: " << (log.path().empty() ? "(not set)" : log.path()) << "\n";
    o << "level: ";
    switch (log.level()) {
      case LogLevel::Trace: o << "trace"; break;
      case LogLevel::Debug: o << "debug"; break;
      case LogLevel::Info: o << "info"; break;
      case LogLevel::Warn: o << "warn"; break;
      case LogLevel::Error: o << "error"; break;
    }
    o << "  (env TERMCLERK_LOG_LEVEL; LOOM_LOG_LEVEL also accepted)\n";
    o << "--- last " << n << " ---\n";
    auto lines = log.recent(n);
    if (lines.empty())
      o << "(empty - no lines buffered yet)\n";
    else
      for (auto& L : lines) o << L;
    r.ui_message = o.str();
    return r;
  }
  auto clear_goal_mode = [&]() -> std::string {
    if (!ctx.chat || !ctx.store) return "no chat";
    ctx.chat->meta.goal = false;
    ctx.chat->goal_text.clear();
    ctx.chat->goal_extra.clear();
    if (ctx.agent) ctx.agent->set_extra_system("");
    ctx.store->save(*ctx.chat);
    return "goal cleared · chat " + ctx.chat->meta.id + " is now a normal conversation";
  };

  if (eq("ungoal")) {
    r.ui_message = clear_goal_mode();
    return r;
  }
  if (eq("context_limit")) {
    auto& cfg = Config::instance();
    if (rest.empty()) {
      r.ui_message = "context_limit=" + std::to_string(cfg.context_limit) +
                     " (status-bar % denominator; also editable in /settings)";
      return r;
    }
    try {
      int n = std::stoi(rest);
      if (n < 1000) {
        r.ui_message = "context_limit too small (min 1000)";
        return r;
      }
      cfg.context_limit = n;
      cfg.save();
      r.ui_message = "context_limit=" + std::to_string(cfg.context_limit);
    } catch (...) {
      r.ui_message = "usage: /context_limit [n]";
    }
    return r;
  }
  if (eq("goal")) {
    if (!ctx.chat || !ctx.store) {
      r.ui_message = "no chat";
      return r;
    }
    if (rest.rfind("rounds ", 0) == 0) {
      try {
        Config::instance().goal_max_rounds = std::stoi(rest.substr(7));
        Config::instance().save();
        r.ui_message = "goal_max_rounds=" + std::to_string(Config::instance().goal_max_rounds) +
                       " (0 = unlimited)";
      } catch (...) {
        r.ui_message = "usage: /goal rounds <n>";
      }
      return r;
    }
    if (rest == "clear" || rest == "status") {
      if (rest == "clear") {
        r.ui_message = clear_goal_mode();
      } else {
        r.ui_message = ctx.chat->meta.goal
                           ? ("goal: " + ctx.chat->goal_text + " | max_rounds=" +
                              (Config::instance().goal_max_rounds <= 0
                                   ? "unlimited"
                                   : std::to_string(Config::instance().goal_max_rounds)))
                           : "no active goal";
      }
      return r;
    }
    bool here = false;
    std::string goal = rest;
    if (goal.rfind("--here ", 0) == 0) {
      here = true;
      goal = goal.substr(7);
    } else if (goal.rfind("here ", 0) == 0) {
      here = true;
      goal = goal.substr(5);
    } else if (goal == "here") {
      r.ui_message = "usage: /goal here <goal text>";
      return r;
    }
    if (goal.empty()) {
      r.ui_message =
          "usage: /goal <text> | /goal here <text> | status | clear | rounds <n>\n"
          "  default: new chat · here/--here: current chat · /ungoal: leave goal mode";
      return r;
    }
    if (!here) {
      if (ctx.agent) {
        ctx.chat->messages = ctx.agent->messages_snapshot();
        ctx.store->save(*ctx.chat);
      }
      auto id = ctx.store->create_chat("goal");
      auto c = ctx.store->load(id);
      if (c) *ctx.chat = *c;
      if (ctx.agent) ctx.agent->set_messages({});
      if (ctx.clear_transcript) ctx.clear_transcript();
    }
    ctx.chat->meta.goal = true;
    ctx.chat->goal_text = goal;
    ctx.chat->goal_extra.clear();
    ctx.store->save(*ctx.chat);
    if (ctx.agent) {
      int gmr = Config::instance().goal_max_rounds;
      ctx.agent->set_extra_system(goal_worker_extra(goal, /*round=*/1, gmr, ""));
    }
    r.ui_message = "goal started on " + ctx.chat->meta.id +
                   (here ? " (current chat)" : " (new chat)") + " · Reviewer loop enabled\n"
                   "Goal: " + goal +
                   "\n(Worker must end with a complete final summary for the Reviewer.)";
    return r;
  }
  if (eq("model")) {
    auto& cfg = Config::instance();
    if (rest.empty()) {
      r.ui_message = "current model=" + cfg.model + " - presets:";
      for (auto& p : cfg.presets) r.ui_message += " " + p.id;
      if (cfg.presets.empty()) r.ui_message += " (none - add in /settings)";
      return r;
    }
    if (auto* p = cfg.find_preset(rest)) {
      cfg.model = p->model;
      if (!p->api_key.empty()) cfg.api_key = p->api_key;
      if (!p->base_url.empty()) cfg.base_url = p->base_url;
      cfg.reasoning_effort = p->reasoning_effort;
      cfg.thinking_enabled = p->thinking;
      cfg.save();
      r.ui_message = "switched to preset " + rest + " -> " + cfg.model;
    } else {
      cfg.model = rest;
      cfg.save();
      r.ui_message = "model set to " + rest;
    }
    return r;
  }
  if (eq("copy")) {
    r.ui_message = "__COPY_LAST__";
    return r;
  }
  if (eq("plan")) {
    if (ctx.chat && !ctx.chat->plan_json.empty()) {
      try {
        r.ui_message = plan_render(plan_from_json(nlohmann::json::parse(ctx.chat->plan_json)));
      } catch (...) {
        r.ui_message = plan_format_result(ctx.chat->plan_json);
      }
    } else {
      r.ui_message = "(no plan yet — agent can call the plan tool)";
    }
    return r;
  }

  r.ui_message = "unknown command: " + cmd + " (try /help)";
  return r;
}

}  // namespace termclerk
