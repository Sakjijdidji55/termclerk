#pragma once
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace termclerk {

struct ToolCall {
  std::string id;
  std::string name;
  std::string arguments;  // raw JSON string
};

struct Message {
  std::string role;  // system|user|assistant|tool
  std::string content;
  std::optional<std::string> reasoning_content;
  std::vector<ToolCall> tool_calls;
  std::string tool_call_id;
  std::string name;  // tool name when role=tool

  nlohmann::json to_api_json() const;
  // include_reasoning: for tool-call assistants must be true when talking to DeepSeek
  nlohmann::json to_api_json(bool include_reasoning) const;
  static Message from_api_json(const nlohmann::json& j);
};

struct StreamDelta {
  std::string content;
  std::string reasoning;
  std::vector<ToolCall> tool_calls;  // partial accumulative handled by client
  bool finished = false;
  std::string finish_reason;
  int prompt_tokens = 0;
  int completion_tokens = 0;
  int reasoning_tokens = 0;
};

struct ChatResult {
  Message message;
  std::string error;
  int prompt_tokens = 0;
  int completion_tokens = 0;
  int reasoning_tokens = 0;
  bool ok() const { return error.empty(); }
};

using DeltaCallback = std::function<void(const StreamDelta&)>;

class LlmClient {
 public:
  explicit LlmClient(std::string base_url, std::string api_key, std::string model);

  void set_api(std::string base_url, std::string api_key, std::string model);
  void set_thinking(bool enabled);
  void set_reasoning_effort(const std::string& effort);
  void set_tools(const nlohmann::json& tools_schema);

  ChatResult chat(const std::vector<Message>& messages, bool stream,
                  DeltaCallback on_delta = {});

 private:
  std::string base_url_;
  std::string api_key_;
  std::string model_;
  bool thinking_ = true;
  std::string effort_ = "max";
  nlohmann::json tools_;
};

}  // namespace termclerk
