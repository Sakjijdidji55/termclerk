#include "termclerk/agent.hpp"
#include "termclerk/config.hpp"
#include "termclerk/http.hpp"
#include "termclerk/log.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace termclerk {
namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kMaxResultChars = 10000;
constexpr size_t kMaxPageExtract = 1800;

struct SerpHit {
  std::string title;
  std::string url;
  std::string snippet;
};

struct Attempt {
  std::string name;
  std::string result;
  std::string error;
};

struct SearchCtx {
  Clock::time_point deadline;
  int per_ms = 8000;
};

bool stopped_or_expired(const SearchCtx& ctx) {
  if (Clock::now() >= ctx.deadline) return true;
  if (auto* ag = AgentLoop::current_tool_agent()) {
    if (ag->stopping()) return true;
  }
  return false;
}

int remaining_ms(const SearchCtx& ctx) {
  auto left = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.deadline - Clock::now()).count();
  if (left < 1) return 0;
  return static_cast<int>(std::min<long long>(left, ctx.per_ms));
}

std::string url_encode(const std::string& q) {
  std::string enc;
  enc.reserve(q.size() * 3);
  for (unsigned char c : q) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      enc += static_cast<char>(c);
    } else if (c == ' ') {
      enc += '+';
    } else {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "%%%02X", c);
      enc += buf;
    }
  }
  return enc;
}

HttpClient make_http(const SearchCtx& ctx) {
  HttpClient http;
  int ms = remaining_ms(ctx);
  if (ms < 500) ms = 500;
  http.set_timeout_ms(ms);
  http.set_header("User-Agent",
                  "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                  "(KHTML, like Gecko) Chrome/122.0.0.0 Safari/537.36");
  http.set_header("Accept", "application/json, text/html,application/xhtml+xml,*/*;q=0.8");
  http.set_header("Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8");
  return http;
}

bool http_ok(const HttpResponse& resp) {
  return resp.error.empty() && resp.status >= 200 && resp.status < 400 && !resp.body.empty();
}

std::string html_unescape(std::string s) {
  auto repl = [&](const char* from, const char* to) {
    for (;;) {
      auto p = s.find(from);
      if (p == std::string::npos) break;
      s.replace(p, std::strlen(from), to);
    }
  };
  repl("&amp;", "&");
  repl("&quot;", "\"");
  repl("&#39;", "'");
  repl("&lt;", "<");
  repl("&gt;", ">");
  repl("&nbsp;", " ");
  return s;
}

std::string trim_ws(std::string s) {
  while (!s.empty() && (unsigned char)s.front() <= ' ') s.erase(s.begin());
  while (!s.empty() && (unsigned char)s.back() <= ' ') s.pop_back();
  return s;
}

std::string strip_html_approx(const std::string& html) {
  std::string s = html;
  auto drop_block = [&](const std::string& open, const std::string& close) {
    for (;;) {
      auto a = s.find(open);
      if (a == std::string::npos) break;
      auto b = s.find(close, a);
      if (b == std::string::npos) {
        s.erase(a);
        break;
      }
      s.erase(a, b + close.size() - a);
    }
  };
  drop_block("<script", "</script>");
  drop_block("<style", "</style>");
  drop_block("<noscript", "</noscript>");

  std::string out;
  out.reserve(s.size());
  bool in_tag = false;
  for (char c : s) {
    if (c == '<') {
      in_tag = true;
      continue;
    }
    if (c == '>') {
      in_tag = false;
      out.push_back(' ');
      continue;
    }
    if (!in_tag) out.push_back(c);
  }
  std::string compact;
  bool sp = false;
  for (char c : out) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    if (c == ' ') {
      if (sp) continue;
      sp = true;
      compact.push_back(' ');
    } else {
      sp = false;
      compact.push_back(c);
    }
  }
  return html_unescape(compact);
}

bool looks_like_block_page(const std::string& text_or_html) {
  auto lower = text_or_html;
  for (char& c : lower) c = (char)std::tolower((unsigned char)c);
  static const char* bad[] = {"验证码", "安全验证", "captcha", "access denied", "cf-browser-verification",
                              "just a moment", "请开启javascript", "enable javascript",
                              "robot check", "unusual traffic"};
  for (auto* p : bad) {
    if (lower.find(p) != std::string::npos) return true;
  }
  return false;
}

/** Quality gate: reject skeleton / captcha / empty noise. */
bool content_useful(const std::string& text) {
  if (text.size() < 60) return false;
  if (looks_like_block_page(text)) return false;
  // Count alphanumeric / CJK-ish bytes as signal
  int letters = 0;
  for (unsigned char c : text) {
    if (std::isalnum(c) || c >= 0x80) ++letters;
  }
  if (letters < 40) return false;
  // Skeleton SERP often repeats nav chrome
  int hits = 0;
  static const char* chrome[] = {"百度一下", "登录", "设置", "更多", "Privacy", "Terms of use"};
  for (auto* p : chrome) {
    if (text.find(p) != std::string::npos) ++hits;
  }
  if (hits >= 3 && text.size() < 400) return false;
  return true;
}

std::string html_title(const std::string& html) {
  auto a = html.find("<title");
  if (a == std::string::npos) a = html.find("<TITLE");
  if (a == std::string::npos) return {};
  a = html.find('>', a);
  if (a == std::string::npos) return {};
  auto b = html.find("</title>", a);
  if (b == std::string::npos) b = html.find("</TITLE>", a);
  if (b == std::string::npos) return {};
  return trim_ws(strip_html_approx(html.substr(a + 1, b - a - 1)));
}

std::string meta_content(const std::string& html, const std::string& key_name) {
  std::string lower = html;
  for (char& c : lower) c = (char)std::tolower((unsigned char)c);
  std::string needle = "name=\"" + key_name + "\"";
  for (char& c : needle) c = (char)std::tolower((unsigned char)c);
  auto pos = lower.find(needle);
  if (pos == std::string::npos) {
    needle = "property=\"" + key_name + "\"";
    for (char& c : needle) c = (char)std::tolower((unsigned char)c);
    pos = lower.find(needle);
  }
  if (pos == std::string::npos) return {};
  auto tag = lower.rfind("<meta", pos);
  if (tag == std::string::npos) return {};
  auto end = lower.find('>', tag);
  if (end == std::string::npos) return {};
  std::string tag_raw = html.substr(tag, end - tag);
  auto cpos = tag_raw.find("content=");
  if (cpos == std::string::npos) {
    std::string tl = tag_raw;
    for (char& c : tl) c = (char)std::tolower((unsigned char)c);
    cpos = tl.find("content=");
    if (cpos == std::string::npos) return {};
  }
  size_t v = cpos + 8;
  if (v >= tag_raw.size()) return {};
  char q = tag_raw[v];
  if (q != '"' && q != '\'') return {};
  auto e = tag_raw.find(q, v + 1);
  if (e == std::string::npos) return {};
  return trim_ws(html_unescape(tag_raw.substr(v + 1, e - v - 1)));
}

std::string extract_page_text(const std::string& html) {
  std::ostringstream out;
  auto title = html_title(html);
  auto desc = meta_content(html, "description");
  if (desc.empty()) desc = meta_content(html, "og:description");
  if (!title.empty()) out << title << "\n";
  if (!desc.empty()) out << desc << "\n";
  auto slice = [&](const char* open_tag) -> std::string {
    auto a = html.find(open_tag);
    if (a == std::string::npos) return {};
    auto gt = html.find('>', a);
    if (gt == std::string::npos) return {};
    std::string name;
    for (const char* p = open_tag + 1; *p && *p != ' ' && *p != '>'; ++p) name.push_back(*p);
    std::string close = "</" + name + ">";
    auto b = html.find(close, gt);
    if (b == std::string::npos || b <= gt) return {};
    if (b - gt > 120000) b = gt + 120000;
    return strip_html_approx(html.substr(gt + 1, b - gt - 1));
  };
  std::string body = slice("<article");
  if (body.size() < 80) body = slice("<main");
  if (body.size() < 80) body = strip_html_approx(html);
  if (body.size() > kMaxPageExtract) body = utf8::truncate_safe(body, kMaxPageExtract);
  if (body.size() > 40) out << body;
  return trim_ws(out.str());
}

bool is_noise_url(const std::string& u) {
  if (u.size() < 12) return true;
  auto lower = u;
  for (char& c : lower) c = (char)std::tolower((unsigned char)c);
  if (lower.rfind("javascript:", 0) == 0 || lower.rfind("mailto:", 0) == 0) return true;
  static const char* skip[] = {"/static/", ".css", ".js", ".png", ".jpg", ".gif", ".ico", ".svg",
                               ".woff", "passport.", "login.", "accounts.google", "bing.com/search?",
                               "baidu.com/s?", "sogou.com/web?", "so.com/s?"};
  for (auto* p : skip) {
    if (lower.find(p) != std::string::npos) return true;
  }
  return false;
}

std::string normalize_href(std::string href, const std::string& base_host) {
  href = trim_ws(html_unescape(href));
  if (href.empty() || href[0] == '#') return {};
  if (href.rfind("//", 0) == 0) href = "https:" + href;
  if (href.rfind("/", 0) == 0 && !base_host.empty()) href = "https://" + base_host + href;
  if (href.rfind("http://", 0) != 0 && href.rfind("https://", 0) != 0) return {};
  auto hash = href.find('#');
  if (hash != std::string::npos) href.resize(hash);
  return href;
}

void add_hit(std::vector<SerpHit>& hits, std::unordered_set<std::string>& seen, SerpHit h) {
  h.url = trim_ws(h.url);
  h.title = trim_ws(h.title);
  h.snippet = trim_ws(h.snippet);
  if (h.url.empty() || is_noise_url(h.url)) return;
  if (seen.count(h.url)) return;
  seen.insert(h.url);
  hits.push_back(std::move(h));
}

std::vector<SerpHit> extract_serp_hits(const std::string& html, const std::string& base_host) {
  std::vector<SerpHit> hits;
  std::unordered_set<std::string> seen;

  size_t pos = 0;
  while (hits.size() < 12 && (pos = html.find("mu=\"", pos)) != std::string::npos) {
    pos += 4;
    auto e = html.find('"', pos);
    if (e == std::string::npos) break;
    std::string u = normalize_href(html.substr(pos, e - pos), base_host);
    if (!u.empty() && u.find("baidu.com") == std::string::npos) {
      SerpHit h;
      h.url = u;
      add_hit(hits, seen, std::move(h));
    }
    pos = e + 1;
  }

  pos = 0;
  while (hits.size() < 12) {
    auto a = html.find("href=\"", pos);
    auto b = html.find("href='", pos);
    size_t href_pos = std::string::npos;
    char quote = '"';
    if (a != std::string::npos && (b == std::string::npos || a < b)) {
      href_pos = a + 6;
      quote = '"';
    } else if (b != std::string::npos) {
      href_pos = b + 6;
      quote = '\'';
    }
    if (href_pos == std::string::npos) break;
    auto e = html.find(quote, href_pos);
    if (e == std::string::npos) break;
    std::string u = normalize_href(html.substr(href_pos, e - href_pos), base_host);
    pos = e + 1;
    if (u.empty()) continue;
    bool baidu_redir = u.find("baidu.com/link?url=") != std::string::npos;
    if (is_noise_url(u) && !baidu_redir) continue;
    SerpHit h;
    h.url = u;
    auto close = html.find("</a>", pos);
    if (close != std::string::npos && close - pos < 500)
      h.title = trim_ws(strip_html_approx(html.substr(pos, close - pos)));
    if (h.title.size() < 2) continue;
    add_hit(hits, seen, std::move(h));
  }
  return hits;
}

std::string fetch_page_extract(SearchCtx& ctx, const std::string& url, const std::string& referer) {
  if (stopped_or_expired(ctx)) return {};
  auto http = make_http(ctx);
  http.set_header("Accept", "text/html,application/xhtml+xml,*/*");
  if (!referer.empty()) http.set_header("Referer", referer);
  auto resp = http.get(url);
  if (!http_ok(resp) || resp.body.size() < 200) return {};
  if (looks_like_block_page(resp.body)) return {};
  return extract_page_text(resp.body);
}

std::string follow_hits(SearchCtx& ctx, const std::vector<SerpHit>& hits, const std::string& referer,
                        const std::string& source_label) {
  if (!Config::instance().search.follow_links) return {};
  int max_follow = Config::instance().search.max_follow;
  if (max_follow <= 0) return {};

  std::ostringstream out;
  int fetched = 0;
  for (size_t i = 0; i < hits.size() && fetched < max_follow; ++i) {
    if (stopped_or_expired(ctx)) break;
    const auto& h = hits[i];
    report_tool_progress(std::string("抓取子页面 ") + std::to_string(fetched + 1) + "/" +
                         std::to_string(std::min((int)hits.size(), max_follow)) + " · " +
                         utf8::truncate_safe(h.url, 56));
    std::string body = fetch_page_extract(ctx, h.url, referer);
    if (!content_useful(body)) {
      report_tool_progress("子页面不可用，跳过");
      continue;
    }
    ++fetched;
    out << "### " << (h.title.empty() ? h.url : h.title) << "\n";
    out << "URL: " << h.url << "\n";
    if (!h.snippet.empty()) out << "SERP: " << h.snippet << "\n";
    out << body << "\n\n";
  }
  if (fetched == 0) return {};
  report_tool_progress(source_label + " 已抓取 " + std::to_string(fetched) + " 个子页面");
  return out.str();
}

std::string format_hits_list(const std::vector<SerpHit>& hits) {
  std::ostringstream out;
  int n = 0;
  for (const auto& h : hits) {
    if (n >= 8) break;
    out << "- " << (h.title.empty() ? h.url : h.title) << "\n";
    if (!h.url.empty()) out << "  " << h.url << "\n";
    if (!h.snippet.empty()) out << "  " << h.snippet << "\n";
    ++n;
  }
  return out.str();
}

// ---------- API providers (preferred) ----------

Attempt search_tavily(SearchCtx& ctx, const std::string& q) {
  Attempt a{"tavily", "", ""};
  auto key = Config::instance().search.tavily_api_key;
  if (key.empty()) {
    a.error = "search.tavily_api_key not set";
    return a;
  }
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  auto http = make_http(ctx);
  http.set_header("Content-Type", "application/json");
  nlohmann::json body = {{"api_key", key},
                         {"query", q},
                         {"search_depth", "basic"},
                         {"max_results", 5},
                         {"include_answer", true}};
  auto resp = http.post_json("https://api.tavily.com/search", body.dump());
  if (!http_ok(resp)) {
    a.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
    return a;
  }
  auto j = nlohmann::json::parse(resp.body, nullptr, false);
  if (j.is_discarded()) {
    a.error = "invalid JSON";
    return a;
  }
  std::ostringstream out;
  if (j.contains("answer") && j["answer"].is_string() && !j["answer"].get<std::string>().empty())
    out << j["answer"].get<std::string>() << "\n\n";
  std::vector<SerpHit> hits;
  std::unordered_set<std::string> seen;
  if (j.contains("results") && j["results"].is_array()) {
    for (auto& r : j["results"]) {
      if (!r.is_object()) continue;
      SerpHit h;
      h.title = r.value("title", "");
      h.url = r.value("url", "");
      h.snippet = r.value("content", "");
      out << "### " << (h.title.empty() ? h.url : h.title) << "\n";
      if (!h.url.empty()) out << "URL: " << h.url << "\n";
      if (!h.snippet.empty()) out << h.snippet << "\n\n";
      add_hit(hits, seen, h);
    }
  }
  std::string text = out.str();
  if (!content_useful(text)) {
    a.error = "no useful Tavily results";
    return a;
  }
  auto followed = follow_hits(ctx, hits, "https://api.tavily.com/", "tavily");
  if (!followed.empty()) text += "\n" + followed;
  a.result = utf8::truncate_safe(text, kMaxResultChars);
  return a;
}

Attempt search_bing_api(SearchCtx& ctx, const std::string& q) {
  Attempt a{"bing_api", "", ""};
  auto key = Config::instance().search.bing_api_key;
  if (key.empty()) {
    a.error = "search.bing_api_key not set";
    return a;
  }
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  auto http = make_http(ctx);
  http.set_header("Ocp-Apim-Subscription-Key", key);
  std::string url = "https://api.bing.microsoft.com/v7.0/search?q=" + url_encode(q) +
                    "&count=8&mkt=zh-CN&responseFilter=Webpages";
  auto resp = http.get(url);
  if (!http_ok(resp)) {
    a.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
    return a;
  }
  auto j = nlohmann::json::parse(resp.body, nullptr, false);
  if (j.is_discarded()) {
    a.error = "invalid JSON";
    return a;
  }
  std::ostringstream out;
  std::vector<SerpHit> hits;
  std::unordered_set<std::string> seen;
  if (j.contains("webPages") && j["webPages"].contains("value") && j["webPages"]["value"].is_array()) {
    for (auto& r : j["webPages"]["value"]) {
      SerpHit h;
      h.title = r.value("name", "");
      h.url = r.value("url", "");
      h.snippet = r.value("snippet", "");
      out << "### " << (h.title.empty() ? h.url : h.title) << "\n";
      if (!h.url.empty()) out << "URL: " << h.url << "\n";
      if (!h.snippet.empty()) out << h.snippet << "\n\n";
      add_hit(hits, seen, h);
    }
  }
  std::string text = out.str();
  if (!content_useful(text)) {
    a.error = "no useful Bing API results";
    return a;
  }
  auto followed = follow_hits(ctx, hits, "https://www.bing.com/", "bing_api");
  if (!followed.empty()) text += "\n" + followed;
  a.result = utf8::truncate_safe(text, kMaxResultChars);
  return a;
}

Attempt search_brave_api(SearchCtx& ctx, const std::string& q) {
  Attempt a{"brave", "", ""};
  auto key = Config::instance().search.brave_api_key;
  if (key.empty()) {
    a.error = "search.brave_api_key not set";
    return a;
  }
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  auto http = make_http(ctx);
  http.set_header("X-Subscription-Token", key);
  http.set_header("Accept", "application/json");
  std::string url = "https://api.search.brave.com/res/v1/web/search?q=" + url_encode(q) + "&count=8";
  auto resp = http.get(url);
  if (!http_ok(resp)) {
    a.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
    return a;
  }
  auto j = nlohmann::json::parse(resp.body, nullptr, false);
  if (j.is_discarded()) {
    a.error = "invalid JSON";
    return a;
  }
  std::ostringstream out;
  std::vector<SerpHit> hits;
  std::unordered_set<std::string> seen;
  if (j.contains("web") && j["web"].contains("results") && j["web"]["results"].is_array()) {
    for (auto& r : j["web"]["results"]) {
      SerpHit h;
      h.title = r.value("title", "");
      h.url = r.value("url", "");
      h.snippet = r.value("description", "");
      out << "### " << (h.title.empty() ? h.url : h.title) << "\n";
      if (!h.url.empty()) out << "URL: " << h.url << "\n";
      if (!h.snippet.empty()) out << h.snippet << "\n\n";
      add_hit(hits, seen, h);
    }
  }
  std::string text = out.str();
  if (!content_useful(text)) {
    a.error = "no useful Brave results";
    return a;
  }
  auto followed = follow_hits(ctx, hits, "https://search.brave.com/", "brave");
  if (!followed.empty()) text += "\n" + followed;
  a.result = utf8::truncate_safe(text, kMaxResultChars);
  return a;
}

Attempt search_searx(SearchCtx& ctx, const std::string& q) {
  Attempt a{"searx", "", ""};
  auto base = Config::instance().search.searx_url;
  if (base.empty()) {
    a.error = "search.searx_url not set";
    return a;
  }
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  std::string url = base;
  if (url.find('?') == std::string::npos) url += "?q=" + url_encode(q) + "&format=json";
  else url += "&q=" + url_encode(q) + "&format=json";

  auto http = make_http(ctx);
  auto resp = http.get(url);
  if (!http_ok(resp)) {
    a.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
    return a;
  }
  auto j = nlohmann::json::parse(resp.body, nullptr, false);
  if (j.is_discarded() || !j.contains("results")) {
    a.error = "invalid SearX JSON";
    return a;
  }
  std::ostringstream out;
  std::vector<SerpHit> hits;
  std::unordered_set<std::string> seen;
  for (auto& r : j["results"]) {
    if (!r.is_object()) continue;
    SerpHit h;
    h.title = r.value("title", "");
    h.url = r.value("url", "");
    h.snippet = r.value("content", "");
    out << "### " << (h.title.empty() ? h.url : h.title) << "\n";
    if (!h.url.empty()) out << "URL: " << h.url << "\n";
    if (!h.snippet.empty()) out << h.snippet << "\n\n";
    add_hit(hits, seen, h);
    if (hits.size() >= 8) break;
  }
  std::string text = out.str();
  if (!content_useful(text)) {
    a.error = "no useful SearX results";
    return a;
  }
  auto followed = follow_hits(ctx, hits, base, "searx");
  if (!followed.empty()) text += "\n" + followed;
  a.result = utf8::truncate_safe(text, kMaxResultChars);
  return a;
}

Attempt search_custom(SearchCtx& ctx, const std::string& q) {
  Attempt a{"custom", "", ""};
  auto& cfg = Config::instance().search;
  if (cfg.api_url.empty()) {
    a.error = "search.api_url not configured";
    return a;
  }
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  auto http = make_http(ctx);
  if (!cfg.api_key.empty()) http.set_header("Authorization", "Bearer " + cfg.api_key);
  std::string url = cfg.api_url;
  auto pos = url.find("{q}");
  HttpResponse resp;
  if (pos != std::string::npos) {
    url.replace(pos, 3, url_encode(q));
    resp = http.get(url);
  } else {
    resp = http.post_json(url, nlohmann::json({{"query", q}}).dump());
  }
  if (!resp.error.empty()) {
    a.error = resp.error;
    return a;
  }
  if (resp.status < 200 || resp.status >= 400 || resp.body.size() < 8) {
    a.error = "HTTP " + std::to_string(resp.status);
    return a;
  }
  // JSON with results?
  auto j = nlohmann::json::parse(resp.body, nullptr, false);
  if (!j.is_discarded()) {
    std::ostringstream out;
    if (j.contains("answer") && j["answer"].is_string()) out << j["answer"].get<std::string>() << "\n";
    if (j.contains("results") && j["results"].is_array()) {
      for (auto& r : j["results"]) {
        if (!r.is_object()) continue;
        out << "- " << r.value("title", r.value("name", "")) << "\n";
        if (r.contains("url")) out << "  " << r["url"].get<std::string>() << "\n";
        if (r.contains("snippet")) out << "  " << r["snippet"].get<std::string>() << "\n";
        if (r.contains("content")) out << "  " << r["content"].get<std::string>() << "\n";
      }
    }
    std::string text = out.str();
    if (content_useful(text)) {
      a.result = utf8::truncate_safe(text, kMaxResultChars);
      return a;
    }
  }
  if (content_useful(resp.body)) {
    a.result = utf8::truncate_safe(resp.body, kMaxResultChars);
    return a;
  }
  a.error = "custom response not useful";
  return a;
}

// ---------- HTML / free providers ----------

Attempt search_html_engine(SearchCtx& ctx, const std::string& name, const std::string& serp_url,
                           const std::string& base_host) {
  Attempt a{name, "", ""};
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  auto http = make_http(ctx);
  http.set_header("Accept", "text/html,application/xhtml+xml,*/*");
  auto resp = http.get(serp_url);
  if (!http_ok(resp)) {
    a.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
    return a;
  }
  if (resp.body.size() < 500 || looks_like_block_page(resp.body)) {
    a.error = "SERP blocked/skeleton (raw " + std::to_string(resp.body.size()) + "B)";
    return a;
  }
  auto hits = extract_serp_hits(resp.body, base_host);
  report_tool_progress(name + " 解析到 " + std::to_string(hits.size()) + " 条链接");
  auto followed = follow_hits(ctx, hits, serp_url, name);
  if (content_useful(followed)) {
    a.result = utf8::truncate_safe(followed, kMaxResultChars);
    return a;
  }
  std::string list = format_hits_list(hits);
  if (content_useful(list)) {
    a.result = utf8::truncate_safe(std::string("[links]\n") + list, kMaxResultChars);
    return a;
  }
  a.error = "no useful content (hits=" + std::to_string(hits.size()) + ")";
  return a;
}

Attempt search_bing_html(SearchCtx& ctx, const std::string& q) {
  // cn.bing.com often more reachable in CN than www
  auto a = search_html_engine(ctx, "bing",
                              "https://cn.bing.com/search?q=" + url_encode(q) + "&setlang=zh-Hans",
                              "cn.bing.com");
  if (!a.result.empty()) return a;
  auto b = search_html_engine(ctx, "bing",
                              "https://www.bing.com/search?q=" + url_encode(q) + "&setlang=zh-Hans",
                              "www.bing.com");
  if (!b.result.empty()) return b;
  return a.error.empty() ? b : a;
}

Attempt search_baidu(SearchCtx& ctx, const std::string& q) {
  auto a =
      search_html_engine(ctx, "baidu", "https://m.baidu.com/s?word=" + url_encode(q), "m.baidu.com");
  if (!a.result.empty()) return a;
  auto b = search_html_engine(ctx, "baidu",
                              "https://www.baidu.com/s?wd=" + url_encode(q) + "&rn=10&ie=utf-8",
                              "www.baidu.com");
  if (!b.result.empty()) return b;
  return a.error.empty() ? b : a;
}

Attempt search_sogou(SearchCtx& ctx, const std::string& q) {
  return search_html_engine(ctx, "sogou", "https://www.sogou.com/web?query=" + url_encode(q),
                            "www.sogou.com");
}

Attempt search_so360(SearchCtx& ctx, const std::string& q) {
  return search_html_engine(ctx, "so360", "https://www.so.com/s?q=" + url_encode(q), "www.so.com");
}

Attempt search_duckduckgo(SearchCtx& ctx, const std::string& q) {
  Attempt a{"duckduckgo", "", ""};
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  auto http = make_http(ctx);
  std::string url =
      "https://api.duckduckgo.com/?q=" + url_encode(q) + "&format=json&no_html=1&skip_disambig=1";
  auto resp = http.get(url);
  if (!http_ok(resp)) {
    a.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
    return a;
  }
  auto j = nlohmann::json::parse(resp.body, nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    a.error = "invalid JSON";
    return a;
  }
  std::ostringstream out;
  if (!j.value("Heading", "").empty()) out << j["Heading"].get<std::string>() << "\n";
  if (!j.value("Answer", "").empty()) out << j["Answer"].get<std::string>() << "\n";
  std::string abs = j.value("AbstractText", j.value("Abstract", ""));
  if (!abs.empty()) out << abs << "\n";
  if (!j.value("AbstractURL", "").empty()) out << "Source: " << j["AbstractURL"].get<std::string>() << "\n";

  std::vector<SerpHit> hits;
  std::unordered_set<std::string> seen;
  if (!j.value("AbstractURL", "").empty()) {
    SerpHit h;
    h.url = j["AbstractURL"].get<std::string>();
    h.title = j.value("Heading", h.url);
    h.snippet = abs;
    add_hit(hits, seen, std::move(h));
  }
  if (j.contains("RelatedTopics") && j["RelatedTopics"].is_array()) {
    for (auto& t : j["RelatedTopics"]) {
      if (!t.is_object()) continue;
      if (t.contains("Text")) out << "- " << t["Text"].get<std::string>() << "\n";
      if (t.contains("FirstURL") && t.contains("Text")) {
        SerpHit h;
        h.url = t["FirstURL"].get<std::string>();
        h.title = t["Text"].get<std::string>();
        add_hit(hits, seen, std::move(h));
      }
    }
  }
  std::string text = out.str();
  auto followed = follow_hits(ctx, hits, url, "duckduckgo");
  if (!followed.empty()) text += "\n" + followed;
  if (!content_useful(text)) {
    a.error = "no useful Instant Answer";
    return a;
  }
  a.result = utf8::truncate_safe(text, kMaxResultChars);
  return a;
}

Attempt search_wikipedia(SearchCtx& ctx, const std::string& q) {
  Attempt a{"wikipedia", "", ""};
  if (stopped_or_expired(ctx)) {
    a.error = "budget exhausted";
    return a;
  }
  auto http = make_http(ctx);
  std::ostringstream out;
  int hits = 0;
  for (const char* lang : {"zh", "en"}) {
    if (stopped_or_expired(ctx)) break;
    std::string url = std::string("https://") + lang +
                      ".wikipedia.org/w/api.php?action=opensearch&search=" + url_encode(q) +
                      "&limit=5&format=json";
    auto resp = http.get(url);
    if (!http_ok(resp)) continue;
    auto j = nlohmann::json::parse(resp.body, nullptr, false);
    if (!j.is_array() || j.size() < 4 || !j[1].is_array()) continue;
    for (size_t i = 0; i < j[1].size() && hits < 5; ++i) {
      if (stopped_or_expired(ctx)) break;
      std::string title = j[1][i].is_string() ? j[1][i].get<std::string>() : "";
      std::string desc =
          (j[2].is_array() && i < j[2].size() && j[2][i].is_string()) ? j[2][i].get<std::string>()
                                                                       : "";
      std::string link =
          (j[3].is_array() && i < j[3].size() && j[3][i].is_string()) ? j[3][i].get<std::string>()
                                                                       : "";
      if (title.empty()) continue;
      report_tool_progress(std::string("Wikipedia 摘要 · ") + title);
      std::string ex_url = std::string("https://") + lang +
                           ".wikipedia.org/w/api.php?action=query&prop=extracts&exintro=1&"
                           "explaintext=1&redirects=1&format=json&titles=" +
                           url_encode(title);
      auto ex = make_http(ctx).get(ex_url);
      std::string extract;
      if (http_ok(ex)) {
        auto ej = nlohmann::json::parse(ex.body, nullptr, false);
        if (ej.is_object() && ej.contains("query") && ej["query"].contains("pages")) {
          for (auto it = ej["query"]["pages"].begin(); it != ej["query"]["pages"].end(); ++it) {
            if (it.value().contains("extract")) {
              extract = it.value()["extract"].get<std::string>();
              break;
            }
          }
        }
      }
      out << "### [" << lang << "] " << title << "\n";
      if (!link.empty()) out << "URL: " << link << "\n";
      if (!desc.empty()) out << desc << "\n";
      if (!extract.empty()) out << utf8::truncate_safe(extract, 1200) << "\n\n";
      ++hits;
    }
    if (hits >= 2) break;
  }
  std::string text = out.str();
  if (!content_useful(text)) {
    a.error = "no OpenSearch hits";
    return a;
  }
  a.result = utf8::truncate_safe(text, kMaxResultChars);
  return a;
}

std::vector<std::string> provider_chain() {
  const auto& cfg = Config::instance().search;
  const std::string& pref = cfg.provider;

  // API-first default order; Bing HTML before Baidu (user request)
  std::vector<std::string> base = {"tavily",  "bing_api", "brave", "custom", "searx",
                                   "bing",    "wikipedia", "sogou", "so360", "baidu",
                                   "duckduckgo"};

  auto available = [&](const std::string& n) -> bool {
    if (n == "tavily") return !cfg.tavily_api_key.empty();
    if (n == "bing_api") return !cfg.bing_api_key.empty();
    if (n == "brave") return !cfg.brave_api_key.empty();
    if (n == "custom") return !cfg.api_url.empty();
    if (n == "searx") return !cfg.searx_url.empty();
    return true;
  };

  std::vector<std::string> chain;
  auto push = [&](const std::string& n) {
    if (!available(n)) return;
    if (std::find(chain.begin(), chain.end(), n) == chain.end()) chain.push_back(n);
  };

  // Map preference aliases
  std::string first = pref;
  if (first == "auto" || first.empty() || first == "duckduckgo") first.clear();
  if (first == "bing") {
    push("bing_api");
    push("bing");
  } else if (!first.empty()) {
    push(first);
  }

  for (auto& n : base) push(n);
  return chain;
}

Attempt run_provider(SearchCtx& ctx, const std::string& name, const std::string& q) {
  if (name == "tavily") return search_tavily(ctx, q);
  if (name == "bing_api") return search_bing_api(ctx, q);
  if (name == "brave") return search_brave_api(ctx, q);
  if (name == "searx") return search_searx(ctx, q);
  if (name == "custom") return search_custom(ctx, q);
  if (name == "bing") return search_bing_html(ctx, q);
  if (name == "baidu") return search_baidu(ctx, q);
  if (name == "sogou") return search_sogou(ctx, q);
  if (name == "so360") return search_so360(ctx, q);
  if (name == "wikipedia") return search_wikipedia(ctx, q);
  if (name == "duckduckgo") return search_duckduckgo(ctx, q);
  return Attempt{name, "", "unknown provider"};
}

const char* provider_label(const std::string& name) {
  if (name == "tavily") return "Tavily API";
  if (name == "bing_api") return "Bing API";
  if (name == "brave") return "Brave API";
  if (name == "searx") return "SearXNG";
  if (name == "custom") return "自定义 API";
  if (name == "bing") return "Bing";
  if (name == "baidu") return "百度";
  if (name == "sogou") return "搜狗";
  if (name == "so360") return "360搜索";
  if (name == "wikipedia") return "Wikipedia";
  if (name == "duckduckgo") return "DuckDuckGo";
  return name.c_str();
}

std::vector<std::string> remaining_labels(const std::vector<std::string>& chain, size_t from) {
  std::vector<std::string> labels;
  for (size_t i = from; i < chain.size(); ++i) labels.push_back(provider_label(chain[i]));
  return labels;
}

}  // namespace

void register_web_search(ToolRegistry& reg) {
  reg.add(
      {"web_search",
       "Web search with API-first fail-soft chain (Tavily/Bing API/Brave/custom/SearX → Bing HTML "
       "→ Wikipedia → Sogou/360/Baidu → DDG). Follows top result links when enabled. Configure "
       "search.* keys in Settings for reliable results.",
       {{"type", "object"},
        {"properties", {{"query", {{"type", "string"}}}}},
        {"required", {"query"}}},
       [](const nlohmann::json& args) -> std::string {
         std::string q = args.at("query").get<std::string>();
         if (q.empty()) return "web_search: empty query";

         auto& sc = Config::instance().search;
         SearchCtx ctx;
         ctx.per_ms = sc.timeout_ms;
         ctx.deadline = Clock::now() + std::chrono::milliseconds(sc.total_timeout_ms);

         auto chain = provider_chain();
         if (chain.empty()) {
           return "web_search: no providers available — set search.bing_api_key / "
                  "search.tavily_api_key or search.api_url in Settings";
         }

         report_tool_progress(std::string("搜索预算 ") + std::to_string(sc.total_timeout_ms) +
                              "ms · " + std::to_string(chain.size()) + " 个源");

         std::vector<std::string> errors;
         for (size_t i = 0; i < chain.size(); ++i) {
           if (stopped_or_expired(ctx)) {
             report_tool_progress("总超时或已停止，结束搜索");
             break;
           }
           const auto& name = chain[i];
           const char* label = provider_label(name);
           report_tool_progress(std::string("正在尝试 ") + label + "…");

           Attempt a;
           try {
             a = run_provider(ctx, name, q);
           } catch (const std::exception& e) {
             a.name = name;
             a.error = e.what();
           }

           if (!a.result.empty() && content_useful(a.result)) {
             report_tool_progress(std::string(label) + " 成功");
             Logger::instance().info("web_search ok via " + a.name);
             return std::string("[") + a.name + "]\n" + a.result;
           }
           if (!a.result.empty() && !content_useful(a.result)) {
             a.error = a.error.empty() ? "quality gate rejected" : a.error + " (quality gate)";
             a.result.clear();
           }

           std::string err = a.error.empty() ? "无结果" : a.error;
           errors.push_back(std::string(label) + ": " + err);
           Logger::instance().warn("web_search " + name + " failed: " + err);

           auto next = remaining_labels(chain, i + 1);
           if (!next.empty() && !stopped_or_expired(ctx)) {
             std::ostringstream msg;
             msg << label << " 失败（" << err << "），改试 " << next.front();
             if (next.size() > 1) {
               msg << "（其后还有";
               for (size_t k = 1; k < next.size() && k < 4; ++k) {
                 if (k > 1) msg << "/";
                 msg << next[k];
               }
               if (next.size() > 4) msg << "…";
               msg << "）";
             }
             msg << "…";
             report_tool_progress(msg.str());
           }
         }

         std::ostringstream oss;
         oss << "web_search failed (all providers). Tip: set search.tavily_api_key or "
                "search.bing_api_key in Settings for reliable results.";
         for (const auto& e : errors) oss << " | " << e;
         return oss.str();
       }});
}

}  // namespace termclerk
