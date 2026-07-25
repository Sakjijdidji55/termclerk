#include "termclerk/llm.hpp"

#include "termclerk/http.hpp"
#include "termclerk/log.hpp"
#include "termclerk/utf8.hpp"

#include <map>
#include <sstream>

namespace termclerk {

nlohmann::json Message::to_api_json() const {
  return to_api_json(/*include_reasoning=*/true);
}

nlohmann::json Message::to_api_json(bool include_reasoning) const {
  nlohmann::json j;
  j["role"] = role;
  if (role == "tool") {
    j["tool_call_id"] = tool_call_id;
    j["content"] = utf8::ensure_valid(content);
    if (!name.empty()) j["name"] = name;
    return j;
  }
  // DeepSeek: content is always a string (may be empty when tool_calls present)
  j["content"] = utf8::ensure_valid(content);
  // Tool-call turns MUST echo reasoning_content (even empty); plain turns omit it
  if (include_reasoning && reasoning_content.has_value()) {
    j["reasoning_content"] = utf8::ensure_valid(*reasoning_content);
  }
  if (!tool_calls.empty()) {
    nlohmann::json arr = nlohmann::json::array();
    for (auto& t : tool_calls) {
      arr.push_back({{"id", t.id},
                     {"type", "function"},
                     {"function",
                      {{"name", t.name}, {"arguments", utf8::ensure_valid(t.arguments)}}}});
    }
    j["tool_calls"] = arr;
  }
  return j;
}

Message Message::from_api_json(const nlohmann::json& j) {
  Message m;
  m.role = j.value("role", "assistant");
  if (j.contains("content") && !j["content"].is_null()) {
    if (j["content"].is_string()) m.content = j["content"].get<std::string>();
  }
  if (j.contains("reasoning_content") && !j["reasoning_content"].is_null()) {
    m.reasoning_content = j["reasoning_content"].get<std::string>();
  }
  if (j.contains("tool_call_id")) m.tool_call_id = j["tool_call_id"].get<std::string>();
  if (j.contains("name")) m.name = j["name"].get<std::string>();
  if (j.contains("tool_calls") && j["tool_calls"].is_array()) {
    for (auto& t : j["tool_calls"]) {
      ToolCall tc;
      tc.id = t.value("id", "");
      if (t.contains("function")) {
        tc.name = t["function"].value("name", "");
        auto args = t["function"]["arguments"];
        tc.arguments = args.is_string() ? args.get<std::string>() : args.dump();
      }
      m.tool_calls.push_back(std::move(tc));
    }
  }
  return m;
}

LlmClient::LlmClient(std::string base_url, std::string api_key, std::string model)
    : base_url_(std::move(base_url)), api_key_(std::move(api_key)), model_(std::move(model)) {
  while (!base_url_.empty() && base_url_.back() == '/') base_url_.pop_back();
}

void LlmClient::set_api(std::string base_url, std::string api_key, std::string model) {
  base_url_ = std::move(base_url);
  while (!base_url_.empty() && base_url_.back() == '/') base_url_.pop_back();
  api_key_ = std::move(api_key);
  model_ = std::move(model);
}
void LlmClient::set_thinking(bool enabled) { thinking_ = enabled; }
void LlmClient::set_reasoning_effort(const std::string& effort) {
  // DeepSeek: low/medium → high; xhigh → max
  if (effort == "max" || effort == "xhigh")
    effort_ = "max";
  else
    effort_ = "high";  // high, low, medium, empty, unknown
}
void LlmClient::set_tools(const nlohmann::json& tools_schema) { tools_ = tools_schema; }

static std::string join_url(const std::string& base) {
  return base + "/chat/completions";
}

// Per DeepSeek thinking_mode docs:
// - assistant with tool_calls: MUST include reasoning_content on all subsequent requests
// - assistant without tool_calls: omit reasoning_content (API ignores it; saves tokens)
static nlohmann::json messages_for_api(const std::vector<Message>& messages, bool thinking_on) {
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& m : messages) {
    bool keep_reason = false;
    if (thinking_on && m.role == "assistant" && !m.tool_calls.empty()) {
      keep_reason = true;  // required or API returns 400
    }
    arr.push_back(m.to_api_json(keep_reason));
  }
  return arr;
}

ChatResult LlmClient::chat(const std::vector<Message>& messages, bool stream,
                           DeltaCallback on_delta) {
  ChatResult result;
  nlohmann::json body;
  body["model"] = model_;
  body["stream"] = stream;
  // Do NOT set temperature / top_p / penalties — ignored in thinking mode per docs
  body["messages"] = messages_for_api(messages, thinking_);
  if (thinking_) {
    body["thinking"] = {{"type", "enabled"}};
    body["reasoning_effort"] = (effort_ == "max") ? "max" : "high";
  } else {
    body["thinking"] = {{"type", "disabled"}};
  }
  if (!tools_.is_null() && tools_.is_array() && !tools_.empty()) {
    body["tools"] = tools_;
  }
  if (stream) {
    // Ask for usage in final SSE chunk when supported
    body["stream_options"] = {{"include_usage", true}};
  }

  HttpClient http;
  http.set_header("Authorization", "Bearer " + api_key_);
  http.set_header("Content-Type", "application/json");
  std::string url = join_url(base_url_);
  std::string payload = body.dump();

  if (!stream) {
    auto resp = http.post_json(url, payload);
    if (!resp.error.empty()) {
      result.error = resp.error;
      return result;
    }
    if (resp.status < 200 || resp.status >= 300) {
      result.error = "HTTP " + std::to_string(resp.status) + ": " +
                     utf8::truncate_safe(resp.body, 2000);
      Logger::instance().error(result.error);
      return result;
    }
    try {
      auto j = nlohmann::json::parse(resp.body);
      if (j.contains("error")) {
        result.error = j["error"].dump();
        return result;
      }
      auto& choice = j["choices"][0]["message"];
      result.message = Message::from_api_json(choice);
      if (!result.message.tool_calls.empty() && !result.message.reasoning_content) {
        result.message.reasoning_content = std::string{};
      }
      if (j.contains("usage") && j["usage"].is_object()) {
        result.prompt_tokens = j["usage"].value("prompt_tokens", 0);
        result.completion_tokens = j["usage"].value("completion_tokens", 0);
        if (j["usage"].contains("completion_tokens_details") &&
            j["usage"]["completion_tokens_details"].is_object()) {
          result.reasoning_tokens =
              j["usage"]["completion_tokens_details"].value("reasoning_tokens", 0);
        }
      }
    } catch (const std::exception& e) {
      result.error = std::string("JSON parse: ") + e.what();
    }
    return result;
  }

  // Streaming: accumulate tool_calls by index
  Message acc;
  acc.role = "assistant";
  std::map<int, ToolCall> tc_map;
  std::string acc_content, acc_reasoning;
  bool aborted = false;
  int delta_n = 0;
  int reason_n = 0;
  int content_n = 0;

  Logger::instance().info("llm chat stream model=" + model_ +
                          " thinking=" + std::string(thinking_ ? "on" : "off") +
                          " effort=" + effort_);

  auto resp = http.post_sse(url, payload, [&](const std::string& data) -> bool {
    if (data.empty()) return true;
    try {
      auto j = nlohmann::json::parse(data);
      if (j.contains("error")) {
        result.error = j["error"].dump();
        Logger::instance().error("sse json error: " + result.error);
        return false;
      }
      if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty()) return true;
      auto& c0 = j["choices"][0];
      if (!c0.is_object()) return true;
      StreamDelta d;
      if (c0.contains("finish_reason") && !c0["finish_reason"].is_null()) {
        d.finish_reason = c0["finish_reason"].get<std::string>();
        d.finished = true;
      }
      if (c0.contains("delta") && c0["delta"].is_object()) {
        auto& delta = c0["delta"];
        if (delta.contains("content") && delta["content"].is_string()) {
          d.content = delta["content"].get<std::string>();
          acc_content += d.content;
        }
        // DeepSeek: reasoning_content; some gateways use reasoning
        if (delta.contains("reasoning_content") && delta["reasoning_content"].is_string()) {
          d.reasoning = delta["reasoning_content"].get<std::string>();
          acc_reasoning += d.reasoning;
        } else if (delta.contains("reasoning") && delta["reasoning"].is_string()) {
          d.reasoning = delta["reasoning"].get<std::string>();
          acc_reasoning += d.reasoning;
        }
        if (delta.contains("tool_calls") && delta["tool_calls"].is_array()) {
          for (auto& t : delta["tool_calls"]) {
            if (!t.is_object()) continue;
            int idx = 0;
            if (t.contains("index") && t["index"].is_number_integer())
              idx = t["index"].get<int>();
            else if (t.contains("index") && t["index"].is_number())
              idx = static_cast<int>(t["index"].get<double>());
            auto& slot = tc_map[idx];
            if (t.contains("id") && t["id"].is_string() && !t["id"].get<std::string>().empty())
              slot.id = t["id"].get<std::string>();
            if (t.contains("type") && t["type"].is_string()) {
              // ignore type=function noise
            }
            if (t.contains("function") && t["function"].is_object()) {
              auto& fn = t["function"];
              if (fn.contains("name") && fn["name"].is_string())
                slot.name += fn["name"].get<std::string>();
              if (fn.contains("arguments") && !fn["arguments"].is_null()) {
                if (fn["arguments"].is_string())
                  slot.arguments += fn["arguments"].get<std::string>();
                else
                  // some gateways send object instead of string
                  slot.arguments = fn["arguments"].dump();
              }
            }
          }
        }
        if (delta_n == 0) {
          std::string keys;
          for (auto it = delta.begin(); it != delta.end(); ++it) {
            if (!keys.empty()) keys += ",";
            keys += it.key();
          }
          Logger::instance().info("llm first_delta keys=[" + keys + "]");
        }
      }
      // usage may be present as null — never call .value() on null
      if (j.contains("usage") && j["usage"].is_object()) {
        auto& u = j["usage"];
        if (u.contains("prompt_tokens") && u["prompt_tokens"].is_number_integer())
          d.prompt_tokens = u["prompt_tokens"].get<int>();
        if (u.contains("completion_tokens") && u["completion_tokens"].is_number_integer())
          d.completion_tokens = u["completion_tokens"].get<int>();
        result.prompt_tokens = d.prompt_tokens;
        result.completion_tokens = d.completion_tokens;
      }
      ++delta_n;
      if (!d.reasoning.empty()) ++reason_n;
      if (!d.content.empty()) ++content_n;
      if (delta_n <= 5 || delta_n % 30 == 0) {
        Logger::instance().info(
            "llm delta#" + std::to_string(delta_n) +
            " reason_chunk=" + std::to_string(d.reasoning.size()) +
            " content_chunk=" + std::to_string(d.content.size()) +
            " acc_reason=" + std::to_string(acc_reasoning.size()) +
            " acc_content=" + std::to_string(acc_content.size()));
      }
      if (on_delta) on_delta(d);
    } catch (const std::exception& e) {
      Logger::instance().warn(std::string("sse skip: ") + e.what() +
                              " data=" + utf8::truncate_safe(data, 80));
    }
    return !aborted;
  });

  Logger::instance().info("llm stream done deltas=" + std::to_string(delta_n) +
                          " with_reason=" + std::to_string(reason_n) +
                          " with_content=" + std::to_string(content_n) +
                          " final_reason=" + std::to_string(acc_reasoning.size()) +
                          " final_content=" + std::to_string(acc_content.size()));

  if (!resp.error.empty() && result.error.empty()) result.error = resp.error;
  if (resp.status && (resp.status < 200 || resp.status >= 300) && result.error.empty()) {
    result.error = "HTTP " + std::to_string(resp.status) + ": " +
                   utf8::truncate_safe(resp.body, 2000);
  }

  acc.content = acc_content;
  if (!acc_reasoning.empty()) acc.reasoning_content = acc_reasoning;
  // Preserve index order of parallel tool calls; synthesize ids if gateway omitted them
  int synth = 0;
  for (auto& kv : tc_map) {
    if (kv.second.id.empty())
      kv.second.id = "call_" + std::to_string(synth++);
    if (kv.second.name.empty()) {
      Logger::instance().warn("stream tool_call index=" + std::to_string(kv.first) +
                              " missing name; args_bytes=" +
                              std::to_string(kv.second.arguments.size()));
      continue;
    }
    Logger::instance().info("stream tool_call idx=" + std::to_string(kv.first) +
                            " name=" + kv.second.name + " id=" + kv.second.id +
                            " args_bytes=" + std::to_string(kv.second.arguments.size()));
    acc.tool_calls.push_back(kv.second);
  }
  // DeepSeek requires reasoning_content on tool-call turns — keep empty string if missing
  if (!acc.tool_calls.empty() && !acc.reasoning_content) {
    acc.reasoning_content = std::string{};
  }
  result.message = std::move(acc);
  return result;
}

}  // namespace termclerk
