#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace termclerk {

struct HttpResponse {
  long status = 0;
  std::string body;
  std::string error;
};

using StreamCallback = std::function<bool(const std::string& chunk)>;
// Return false to abort streaming.

class HttpClient {
 public:
  HttpClient();
  ~HttpClient();

  void set_timeout_ms(long ms);
  void set_header(const std::string& key, const std::string& value);
  void clear_headers();

  HttpResponse post_json(const std::string& url, const std::string& json_body);
  /** HTTP GET (for search / downloads). Respects timeout_ms_. */
  HttpResponse get(const std::string& url);
  // SSE: invokes cb for each data payload (without "data: " prefix). Returns aggregate.
  HttpResponse post_sse(const std::string& url, const std::string& json_body,
                        StreamCallback cb);

 private:
  long timeout_ms_ = 300000;
  std::map<std::string, std::string> headers_;
};

}  // namespace termclerk
