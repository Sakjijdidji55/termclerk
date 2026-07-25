#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace termclerk::utf8 {

// Truncate to max_bytes without splitting a UTF-8 codepoint.
std::string truncate_safe(std::string_view s, size_t max_bytes);

// Validate / repair to valid UTF-8 (replace invalid with U+FFFD).
std::string ensure_valid(std::string_view s);

/** Decode legacy Windows console/ACP bytes to UTF-8, then ensure_valid.
 *  codepage 0 = CP_ACP. If input is already valid UTF-8, returned as-is. */
std::string from_codepage(std::string_view bytes, unsigned codepage = 0);

size_t display_width(std::string_view s);
/** Terminal cell width for one Unicode codepoint (1 or 2). */
int codepoint_width(uint32_t cp);
size_t char_count(std::string_view s);

// Advance byte index by one grapheme-ish (codepoint).
size_t next_cp(std::string_view s, size_t i);
size_t prev_cp(std::string_view s, size_t i);

}  // namespace termclerk::utf8
