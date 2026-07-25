#include "termclerk/config.hpp"
#include "termclerk/http.hpp"
#include "termclerk/log.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/utf8.hpp"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace termclerk {

namespace {

constexpr size_t kMaxImageBytes = 8 * 1024 * 1024;  // 8 MiB raw

std::string base64_encode(const std::vector<unsigned char>& data) {
  static const char* k =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 2 < data.size()) {
    unsigned n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
    out.push_back(k[(n >> 18) & 63]);
    out.push_back(k[(n >> 12) & 63]);
    out.push_back(k[(n >> 6) & 63]);
    out.push_back(k[n & 63]);
    i += 3;
  }
  if (i < data.size()) {
    unsigned n = data[i] << 16;
    out.push_back(k[(n >> 18) & 63]);
    if (i + 1 < data.size()) {
      n |= data[i + 1] << 8;
      out.push_back(k[(n >> 12) & 63]);
      out.push_back(k[(n >> 6) & 63]);
      out.push_back('=');
    } else {
      out.push_back(k[(n >> 12) & 63]);
      out.push_back('=');
      out.push_back('=');
    }
  }
  return out;
}

bool looks_like_url(const std::string& s) {
  auto lower = s;
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return lower.rfind("http://", 0) == 0 || lower.rfind("https://", 0) == 0 ||
         lower.rfind("data:image/", 0) == 0;
}

std::string mime_from_path(const std::string& path) {
  auto lower = path;
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  auto dot = lower.rfind('.');
  std::string ext = dot == std::string::npos ? "" : lower.substr(dot);
  if (ext == ".png") return "image/png";
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".gif") return "image/gif";
  if (ext == ".webp") return "image/webp";
  if (ext == ".bmp") return "image/bmp";
  if (ext == ".svg") return "image/svg+xml";
  return "image/png";
}

bool is_image_ext(const std::string& path) {
  auto m = mime_from_path(path);
  return m.rfind("image/", 0) == 0;
}

struct VisionEndpoint {
  std::string base_url;
  std::string api_key;
  std::string model;
  std::string note;
};

VisionEndpoint resolve_vision() {
  VisionEndpoint ep;
  auto& cfg = Config::instance();
  ep.base_url = cfg.base_url;
  ep.api_key = cfg.api_key;
  if (cfg.vision_model.empty()) {
    ep.note =
        "vision_model is empty. Set it in /settings (model id or preset id that supports "
        "images, e.g. gpt-4o / qwen-vl). Main DeepSeek chat models usually cannot see images.";
    return ep;
  }
  if (auto* p = cfg.find_preset(cfg.vision_model)) {
    if (!p->base_url.empty()) ep.base_url = p->base_url;
    if (!p->api_key.empty()) ep.api_key = p->api_key;
    ep.model = p->model.empty() ? p->id : p->model;
    ep.note = "preset:" + p->id;
  } else {
    ep.model = cfg.vision_model;
    ep.note = "model:" + ep.model;
  }
  return ep;
}

std::string trim_slash(std::string u) {
  while (!u.empty() && (u.back() == '/' || u.back() == '\\')) u.pop_back();
  return u;
}

std::string extract_assistant_text(const nlohmann::json& body) {
  if (!body.contains("choices") || !body["choices"].is_array() || body["choices"].empty()) {
    if (body.contains("error")) return "API error: " + body["error"].dump();
    return "unexpected response (no choices): " + utf8::truncate_safe(body.dump(), 800);
  }
  auto& msg = body["choices"][0]["message"];
  if (!msg.is_object()) return "unexpected response (no message)";
  auto& c = msg["content"];
  if (c.is_string()) return c.get<std::string>();
  if (c.is_array()) {
    std::ostringstream o;
    for (auto& part : c) {
      if (part.is_object() && part.value("type", "") == "text" && part.contains("text"))
        o << part["text"].get<std::string>();
      else if (part.is_string())
        o << part.get<std::string>();
    }
    return o.str();
  }
  if (msg.contains("reasoning_content") && msg["reasoning_content"].is_string())
    return msg["reasoning_content"].get<std::string>();
  return "empty vision response";
}

std::string call_vision_api(const VisionEndpoint& ep, const std::string& image_url,
                            const std::string& prompt) {
  if (ep.model.empty()) return ep.note;
  std::string key = ep.api_key.empty() ? Config::instance().api_key : ep.api_key;
  if (key.empty()) {
    if (const char* k = std::getenv("DEEPSEEK_API_KEY")) key = k;
    else if (const char* k = std::getenv("OPENAI_API_KEY")) key = k;
  }
  if (key.empty()) return "no API key for vision (set api_key or preset.api_key)";

  nlohmann::json content = nlohmann::json::array();
  content.push_back({{"type", "text"}, {"text", prompt}});
  content.push_back({{"type", "image_url"}, {"image_url", {{"url", image_url}}}});

  nlohmann::json body;
  body["model"] = ep.model;
  body["stream"] = false;
  body["messages"] = nlohmann::json::array(
      {{{"role", "user"}, {"content", content}}});
  // Vision models often reject DeepSeek-style thinking payloads �?omit them.

  HttpClient http;
  http.set_header("Authorization", "Bearer " + key);
  http.set_header("Content-Type", "application/json");
  http.set_timeout_ms(180000);
  std::string url = trim_slash(ep.base_url) + "/chat/completions";
  Logger::instance().info("describe_image �?" + ep.note + " url=" + url +
                          " model=" + ep.model);
  auto resp = http.post_json(url, body.dump());
  if (!resp.error.empty()) return "HTTP error: " + resp.error;
  if (resp.status < 200 || resp.status >= 300) {
    return "HTTP " + std::to_string(resp.status) + ": " +
           utf8::truncate_safe(resp.body, 1200);
  }
  try {
    auto j = nlohmann::json::parse(resp.body);
    auto text = extract_assistant_text(j);
    if (text.empty()) return "vision model returned empty text";
    return utf8::truncate_safe(text, Config::instance().tool_result_max_bytes);
  } catch (const std::exception& e) {
    return std::string("parse vision response failed: ") + e.what() + " | " +
           utf8::truncate_safe(resp.body, 600);
  }
}

std::string load_local_data_url(const std::filesystem::path& p) {
  std::error_code ec;
  auto sz = std::filesystem::file_size(p, ec);
  if (ec) return "";
  if (sz == 0) return "";
  if (sz > kMaxImageBytes) return "";
  std::ifstream in(p, std::ios::binary);
  if (!in) return "";
  std::vector<unsigned char> buf((size_t)sz);
  in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(sz));
  if (!in && !in.eof()) return "";
  buf.resize(static_cast<size_t>(in.gcount()));
  auto mime = mime_from_path(paths::to_utf8(p));
  return "data:" + mime + ";base64," + base64_encode(buf);
}

}  // namespace

void register_vision_tool(ToolRegistry& reg) {
  reg.add({"describe_image",
           "Describe / OCR / analyze an image with the configured vision_model. "
           "Use when the user mentions a .png/.jpg/.webp/.gif path or image URL, "
           "or when you need to understand a screenshot/diagram. "
           "Args: path (local file) OR url (http/https/data:). Optional prompt.",
           {{"type", "object"},
            {"properties",
             {{"path",
               {{"type", "string"},
                {"description", "Local image path (relative to workspace or absolute)"}}},
              {"url",
               {{"type", "string"},
                {"description", "http(s) image URL or data:image/...;base64,..."}}},
              {"prompt",
               {{"type", "string"},
                {"description",
                 "What to extract (default: describe UI/text/layout for coding tasks)"}}}}}},
           [&reg](const nlohmann::json& args) -> std::string {
             std::string path = args.value("path", "");
             std::string url = args.value("url", "");
             std::string prompt = args.value("prompt", "");
             if (prompt.empty()) {
               prompt =
                   "Describe this image for a coding agent: UI layout, visible text (OCR), "
                   "errors, diagrams, and anything relevant to implementing or debugging. "
                   "Be concise but complete.";
             }
             if (path.empty() && url.empty())
               return "provide path= or url= (image file / link)";

             auto ep = resolve_vision();
             if (ep.model.empty()) return ep.note;

             std::string image_ref;
             if (!url.empty()) {
               if (!looks_like_url(url) && path.empty()) {
                 path = url;
                 url.clear();
               } else {
                 image_ref = url;
               }
             }
             if (image_ref.empty()) {
               if (!approve_path_action(path, "read", reg.approve()))
                 return "permission denied for image path";
               auto p = paths::resolve_path(path);
               std::error_code ec;
               if (!std::filesystem::is_regular_file(p, ec))
                 return "not a file: " + paths::to_utf8(p);
               if (!is_image_ext(paths::to_utf8(p))) {
                 Logger::instance().warn("describe_image: unusual extension, still trying");
               }
               auto fsz = std::filesystem::file_size(p, ec);
               if (ec || fsz == 0) return "cannot read image size: " + paths::to_utf8(p);
               if (fsz > kMaxImageBytes) {
                 return "image too large (" + std::to_string(fsz) + " bytes); max " +
                        std::to_string(kMaxImageBytes);
               }
               image_ref = load_local_data_url(p);
               if (image_ref.empty()) return "failed to read/encode image: " + paths::to_utf8(p);
             }

             return call_vision_api(ep, image_ref, prompt);
           }});
}

}  // namespace termclerk
