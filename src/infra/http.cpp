#include "termclerk/http.hpp"

#include "termclerk/log.hpp"
#include "termclerk/utf8.hpp"

#include <chrono>
#include <sstream>

#ifdef TERMCLERK_WINDOWS
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

namespace termclerk {

HttpClient::HttpClient() = default;
HttpClient::~HttpClient() = default;

void HttpClient::set_timeout_ms(long ms) { timeout_ms_ = ms; }
void HttpClient::set_header(const std::string& key, const std::string& value) {
  headers_[key] = value;
}
void HttpClient::clear_headers() { headers_.clear(); }

#ifdef TERMCLERK_WINDOWS

static std::wstring to_wide(const std::string& s) {
  if (s.empty()) return L"";
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  std::wstring w(static_cast<size_t>(n ? n - 1 : 0), L'\0');
  if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
  return w;
}

static bool parse_url(const std::string& url, bool& https, std::wstring& host, INTERNET_PORT& port,
                      std::wstring& path) {
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host_buf[256]{};
  wchar_t path_buf[2048]{};
  wchar_t extra_buf[2048]{};
  uc.lpszHostName = host_buf;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path_buf;
  uc.dwUrlPathLength = 2048;
  // Query/fragment live in ExtraInfo — must append or GET ?q= / ?wd= is dropped
  uc.lpszExtraInfo = extra_buf;
  uc.dwExtraInfoLength = 2048;
  auto wurl = to_wide(url);
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return false;
  https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
  host.assign(host_buf, uc.dwHostNameLength);
  path.assign(path_buf, uc.dwUrlPathLength);
  if (uc.dwExtraInfoLength > 0) path.append(extra_buf, uc.dwExtraInfoLength);
  port = uc.nPort;
  return true;
}

static std::string winhttp_err_msg(const char* where) {
  DWORD e = GetLastError();
  return std::string(where) + " failed (winhttp " + std::to_string(e) + ")";
}

static void winhttp_tune_session(HINTERNET session) {
  // Prefer modern TLS (many APIs reject TLS1.0/1.1)
  DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
  protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
  WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
}

static void winhttp_tune_request(HINTERNET req) {
#ifdef WINHTTP_DECOMPRESSION_FLAG_GZIP
  DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
  WinHttpSetOption(req, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
#endif
}

static std::wstring build_extra_headers(const std::map<std::string, std::string>& headers) {
  std::wstring out;
  for (auto& kv : headers) {
    out += to_wide(kv.first);
    out += L": ";
    out += to_wide(kv.second);
    out += L"\r\n";
  }
  return out;
}

HttpResponse HttpClient::post_json(const std::string& url, const std::string& json_body) {
  HttpResponse resp;
  bool https = true;
  std::wstring host, path;
  INTERNET_PORT port = 443;
  if (!parse_url(url, https, host, port, path)) {
    resp.error = "invalid url";
    return resp;
  }

  HINTERNET session = WinHttpOpen(L"TermClerk/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    resp.error = "WinHttpOpen failed";
    return resp;
  }
  WinHttpSetTimeouts(session, timeout_ms_, timeout_ms_, timeout_ms_, timeout_ms_);
  winhttp_tune_session(session);

  HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
  if (!conn) {
    resp.error = winhttp_err_msg("WinHttpConnect");
    WinHttpCloseHandle(session);
    return resp;
  }

  DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET req = WinHttpOpenRequest(conn, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!req) {
    resp.error = winhttp_err_msg("WinHttpOpenRequest");
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return resp;
  }
  winhttp_tune_request(req);

  auto hdrs = headers_;
  if (!hdrs.count("Content-Type")) hdrs["Content-Type"] = "application/json";
  auto extra = build_extra_headers(hdrs);
  BOOL ok = WinHttpSendRequest(req, extra.c_str(), static_cast<DWORD>(-1L),
                               (LPVOID)json_body.data(), static_cast<DWORD>(json_body.size()),
                               static_cast<DWORD>(json_body.size()), 0);
  if (!ok || !WinHttpReceiveResponse(req, nullptr)) {
    resp.error = winhttp_err_msg("HTTP POST send/receive");
    Logger::instance().error("http post_json send/receive failed err=" +
                             std::to_string(GetLastError()));
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return resp;
  }

  DWORD status = 0, sz = sizeof(status);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status,
                      &sz, nullptr);
  resp.status = static_cast<long>(status);

  std::string body;
  DWORD avail = 0;
  while (WinHttpQueryDataAvailable(req, &avail) && avail) {
    std::string buf(avail, '\0');
    DWORD read = 0;
    if (!WinHttpReadData(req, buf.data(), avail, &read)) break;
    body.append(buf.data(), read);
  }
  resp.body = std::move(body);

  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(session);
  return resp;
}

HttpResponse HttpClient::get(const std::string& url) {
  HttpResponse resp;
  bool https = true;
  std::wstring host, path;
  INTERNET_PORT port = 443;
  if (!parse_url(url, https, host, port, path)) {
    resp.error = "invalid url";
    return resp;
  }

  HINTERNET session = WinHttpOpen(L"TermClerk/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    resp.error = winhttp_err_msg("WinHttpOpen");
    return resp;
  }
  WinHttpSetTimeouts(session, timeout_ms_, timeout_ms_, timeout_ms_, timeout_ms_);
  winhttp_tune_session(session);

  HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
  if (!conn) {
    resp.error = winhttp_err_msg("WinHttpConnect");
    WinHttpCloseHandle(session);
    return resp;
  }

  DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!req) {
    resp.error = winhttp_err_msg("WinHttpOpenRequest");
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return resp;
  }
  winhttp_tune_request(req);

  auto extra = build_extra_headers(headers_);
  BOOL ok = WinHttpSendRequest(req, extra.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extra.c_str(),
                               extra.empty() ? 0 : static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA,
                               0, 0, 0);
  if (!ok || !WinHttpReceiveResponse(req, nullptr)) {
    resp.error = winhttp_err_msg("HTTP GET send/receive");
    Logger::instance().error(resp.error);
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return resp;
  }

  DWORD status = 0, sz = sizeof(status);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status,
                      &sz, nullptr);
  resp.status = static_cast<long>(status);

  std::string body;
  DWORD avail = 0;
  while (WinHttpQueryDataAvailable(req, &avail) && avail) {
    std::string buf(avail, '\0');
    DWORD read = 0;
    if (!WinHttpReadData(req, buf.data(), avail, &read)) break;
    body.append(buf.data(), read);
    if (body.size() > 512 * 1024) break;  // soft cap
  }
  resp.body = std::move(body);

  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(session);
  return resp;
}

HttpResponse HttpClient::post_sse(const std::string& url, const std::string& json_body,
                                  StreamCallback cb) {
  HttpResponse resp;
  bool https = true;
  std::wstring host, path;
  INTERNET_PORT port = 443;
  if (!parse_url(url, https, host, port, path)) {
    resp.error = "invalid url";
    return resp;
  }

  HINTERNET session = WinHttpOpen(L"TermClerk/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    resp.error = "WinHttpOpen failed";
    return resp;
  }
  WinHttpSetTimeouts(session, timeout_ms_, timeout_ms_, timeout_ms_, timeout_ms_);
  winhttp_tune_session(session);
  HINTERNET conn = WinHttpConnect(session, host.c_str(), port, 0);
  if (!conn) {
    resp.error = "connect failed";
    WinHttpCloseHandle(session);
    return resp;
  }
  DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET req = WinHttpOpenRequest(conn, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!req) {
    resp.error = "open request failed";
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return resp;
  }

  auto hdrs = headers_;
  hdrs["Content-Type"] = "application/json";
  hdrs["Accept"] = "text/event-stream";
  hdrs["Cache-Control"] = "no-cache";
  auto extra = build_extra_headers(hdrs);
  if (!WinHttpSendRequest(req, extra.c_str(), static_cast<DWORD>(-1L), (LPVOID)json_body.data(),
                          static_cast<DWORD>(json_body.size()),
                          static_cast<DWORD>(json_body.size()), 0) ||
      !WinHttpReceiveResponse(req, nullptr)) {
    resp.error = "SSE send/receive failed";
    Logger::instance().error("http post_sse send/receive failed err=" +
                             std::to_string(GetLastError()));
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return resp;
  }

  DWORD status = 0, sz = sizeof(status);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status,
                      &sz, nullptr);
  resp.status = static_cast<long>(status);
  Logger::instance().info("sse: response headers status=" + std::to_string(status));

  // True streaming: loop WinHttpReadData only (QueryDataAvailable often buffers the whole body).
  std::string carry;
  std::string all;
  char buf[8192];
  int events = 0;
  bool aborted = false;
  auto t0 = std::chrono::steady_clock::now();
  while (!aborted) {
    DWORD read = 0;
    if (!WinHttpReadData(req, buf, sizeof(buf), &read)) {
      Logger::instance().error("sse: ReadData err=" + std::to_string(GetLastError()));
      resp.error = "SSE ReadData failed";
      break;
    }
    if (read == 0) {
      auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0)
                    .count();
      Logger::instance().info("sse: EOF events=" + std::to_string(events) +
                              " bytes=" + std::to_string(all.size()) + " ms=" + std::to_string(ms));
      break;
    }
    if (events == 0 && carry.empty()) {
      auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0)
                    .count();
      Logger::instance().info("sse: first_read bytes=" + std::to_string(read) +
                              " after_ms=" + std::to_string(ms));
    }
    carry.append(buf, read);
    all.append(buf, read);

    size_t pos;
    while ((pos = carry.find('\n')) != std::string::npos) {
      std::string line = carry.substr(0, pos);
      carry.erase(0, pos + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) continue;
      if (line.rfind("data:", 0) != 0) continue;
      std::string payload = line.substr(5);
      if (!payload.empty() && payload[0] == ' ') payload.erase(0, 1);
      if (payload == "[DONE]") {
        Logger::instance().info("sse: [DONE] after events=" + std::to_string(events));
        aborted = true;
        break;
      }
      ++events;
      if (events <= 3) {
        Logger::instance().info("sse: event#" + std::to_string(events) + " payload_bytes=" +
                                std::to_string(payload.size()) + " head=" +
                                utf8::truncate_safe(payload, 120));
      } else if (events % 25 == 0) {
        Logger::instance().info("sse: event#" + std::to_string(events) +
                                " payload_bytes=" + std::to_string(payload.size()));
      }
      if (cb && !cb(payload)) {
        aborted = true;
        break;
      }
      // Yield so UI thread can paint each token (also helps when server buffered)
      Sleep(8);
    }
  }
  resp.body = std::move(all);
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(session);
  return resp;
}

#else
// POSIX + libcurl stub / simple implementation
#ifdef TERMCLERK_HAS_CURL
#include <curl/curl.h>

static size_t write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* s = static_cast<std::string*>(userdata);
  s->append(ptr, size * nmemb);
  return size * nmemb;
}

struct SseCtx {
  StreamCallback cb;
  std::string carry;
  bool abort = false;
  std::string* all;
};

static size_t sse_write(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* ctx = static_cast<SseCtx*>(userdata);
  size_t n = size * nmemb;
  ctx->all->append(ptr, n);
  ctx->carry.append(ptr, n);
  size_t pos;
  while ((pos = ctx->carry.find('\n')) != std::string::npos) {
    std::string line = ctx->carry.substr(0, pos);
    ctx->carry.erase(0, pos + 1);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("data:", 0) == 0) {
      std::string payload = line.substr(5);
      if (!payload.empty() && payload[0] == ' ') payload.erase(0, 1);
      if (payload == "[DONE]") {
        ctx->abort = true;
        return 0;
      }
      if (ctx->cb && !ctx->cb(payload)) {
        ctx->abort = true;
        return 0;
      }
    }
  }
  return n;
}

HttpResponse HttpClient::post_json(const std::string& url, const std::string& json_body) {
  HttpResponse resp;
  CURL* curl = curl_easy_init();
  if (!curl) {
    resp.error = "curl init failed";
    return resp;
  }
  struct curl_slist* hdrs = nullptr;
  for (auto& kv : headers_) {
    std::string h = kv.first + ": " + kv.second;
    hdrs = curl_slist_append(hdrs, h.c_str());
  }
  hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms_);
  CURLcode rc = curl_easy_perform(curl);
  if (rc != CURLE_OK) resp.error = curl_easy_strerror(rc);
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
  curl_slist_free_all(hdrs);
  curl_easy_cleanup(curl);
  return resp;
}

HttpResponse HttpClient::get(const std::string& url) {
  HttpResponse resp;
  CURL* curl = curl_easy_init();
  if (!curl) {
    resp.error = "curl init failed";
    return resp;
  }
  struct curl_slist* hdrs = nullptr;
  for (auto& kv : headers_) {
    hdrs = curl_slist_append(hdrs, (kv.first + ": " + kv.second).c_str());
  }
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  if (hdrs) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
  curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms_);
  CURLcode rc = curl_easy_perform(curl);
  if (rc != CURLE_OK) resp.error = curl_easy_strerror(rc);
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
  if (hdrs) curl_slist_free_all(hdrs);
  curl_easy_cleanup(curl);
  if (resp.body.size() > 512 * 1024) resp.body.resize(512 * 1024);
  return resp;
}

HttpResponse HttpClient::post_sse(const std::string& url, const std::string& json_body,
                                  StreamCallback cb) {
  HttpResponse resp;
  CURL* curl = curl_easy_init();
  if (!curl) {
    resp.error = "curl init failed";
    return resp;
  }
  SseCtx ctx{cb, {}, false, &resp.body};
  struct curl_slist* hdrs = nullptr;
  for (auto& kv : headers_) {
    hdrs = curl_slist_append(hdrs, (kv.first + ": " + kv.second).c_str());
  }
  hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
  hdrs = curl_slist_append(hdrs, "Accept: text/event-stream");
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, sse_write);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms_);
  CURLcode rc = curl_easy_perform(curl);
  if (rc != CURLE_OK && !ctx.abort) resp.error = curl_easy_strerror(rc);
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
  curl_slist_free_all(hdrs);
  curl_easy_cleanup(curl);
  return resp;
}
#else
HttpResponse HttpClient::post_json(const std::string&, const std::string&) {
  return {0, "", "HTTP not available: build with libcurl"};
}
HttpResponse HttpClient::get(const std::string&) {
  return {0, "", "HTTP not available: build with libcurl"};
}
HttpResponse HttpClient::post_sse(const std::string&, const std::string&, StreamCallback) {
  return {0, "", "HTTP not available: build with libcurl"};
}
#endif
#endif

}  // namespace termclerk
