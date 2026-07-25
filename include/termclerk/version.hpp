#pragma once
// TermClerk — terminal coding agent (DeepSeek / OpenAI compatible)

#include <cstdint>
#include <string>

namespace termclerk {

inline constexpr const char* kAppName = "TermClerk";
inline constexpr const char* kAppVersion = "1.0.4";
inline constexpr const char* kDefaultBaseUrl = "https://api.deepseek.com";
inline constexpr const char* kDefaultModel = "deepseek-v4-pro";
inline constexpr const char* kDefaultEffort = "max";

}  // namespace termclerk
