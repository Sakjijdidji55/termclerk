#include "termclerk/utf8.hpp"

#include <cstdint>

#ifdef TERMCLERK_WINDOWS
#include <windows.h>
#endif

namespace termclerk::utf8 {

static int cp_len(unsigned char c) {
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  if ((c & 0xF8) == 0xF0) return 4;
  return -1;  // invalid starter (incl. continuation 0x80-0xBF)
}

size_t next_cp(std::string_view s, size_t i) {
  if (i >= s.size()) return s.size();
  int n = cp_len(static_cast<unsigned char>(s[i]));
  if (n < 1) return i + 1;
  size_t j = i + static_cast<size_t>(n);
  return j > s.size() ? s.size() : j;
}

size_t prev_cp(std::string_view s, size_t i) {
  if (i == 0) return 0;
  size_t j = i;
  do {
    --j;
  } while (j > 0 && (static_cast<unsigned char>(s[j]) & 0xC0) == 0x80);
  return j;
}

std::string truncate_safe(std::string_view s, size_t max_bytes) {
  if (s.size() <= max_bytes) return std::string(s);
  size_t cut = 0;
  while (true) {
    size_t n = next_cp(s, cut);
    if (n > max_bytes || n == cut) break;
    cut = n;
  }
  std::string out(s.substr(0, cut));
  out += "\n…[truncated, use line range to read more]";
  return out;
}

static bool valid_seq(std::string_view s, size_t i, int n) {
  if (n < 1) return false;
  if (i + static_cast<size_t>(n) > s.size()) return false;
  unsigned char c0 = static_cast<unsigned char>(s[i]);
  // Reject overlong / illegal starters
  if (n == 1) return c0 < 0x80;
  if (n == 2 && c0 < 0xC2) return false;  // overlong
  if (n == 4 && c0 > 0xF4) return false;
  for (int k = 1; k < n; ++k) {
    if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
  }
  // Reject surrogates in 3-byte form U+D800..U+DFFF
  if (n == 3) {
    uint32_t cp = ((c0 & 0x0Fu) << 12) |
                  ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                  (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
    if (cp >= 0xD800 && cp <= 0xDFFF) return false;
  }
  return true;
}

std::string ensure_valid(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    int n = cp_len(c);
    if (valid_seq(s, i, n)) {
      out.append(s.substr(i, static_cast<size_t>(n)));
      i += static_cast<size_t>(n);
    } else {
      out += "\xEF\xBF\xBD";  // U+FFFD
      ++i;
    }
  }
  return out;
}

std::string from_codepage(std::string_view bytes, unsigned codepage) {
#ifdef TERMCLERK_WINDOWS
  if (bytes.empty()) return {};
  if (codepage == 0) codepage = CP_ACP;
  // Already valid UTF-8? keep (shell sometimes emits UTF-8)
  {
    bool all_ascii_or_utf8 = true;
    size_t i = 0;
    while (i < bytes.size()) {
      unsigned char c = static_cast<unsigned char>(bytes[i]);
      int n = cp_len(c);
      if (!valid_seq(bytes, i, n)) {
        all_ascii_or_utf8 = false;
        break;
      }
      i += static_cast<size_t>(n > 0 ? n : 1);
    }
    if (all_ascii_or_utf8) return std::string(bytes);
  }
  int wlen = MultiByteToWideChar(codepage, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
  if (wlen <= 0) return ensure_valid(bytes);
  std::wstring wide(static_cast<size_t>(wlen), L'\0');
  MultiByteToWideChar(codepage, 0, bytes.data(), (int)bytes.size(), wide.data(), wlen);
  int u8 = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, nullptr, 0, nullptr, nullptr);
  if (u8 <= 0) return ensure_valid(bytes);
  std::string out(static_cast<size_t>(u8), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, out.data(), u8, nullptr, nullptr);
  return ensure_valid(out);
#else
  (void)codepage;
  return ensure_valid(bytes);
#endif
}

size_t char_count(std::string_view s) {
  size_t n = 0, i = 0;
  while (i < s.size()) {
    i = next_cp(s, i);
    ++n;
  }
  return n;
}

static uint32_t decode_cp(std::string_view s, size_t i, size_t j) {
  unsigned char b0 = static_cast<unsigned char>(s[i]);
  if (b0 < 0x80) return b0;
  if ((b0 & 0xE0) == 0xC0 && j - i >= 2)
    return ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
  if ((b0 & 0xF0) == 0xE0 && j - i >= 3)
    return ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
           (static_cast<unsigned char>(s[i + 2]) & 0x3F);
  if ((b0 & 0xF8) == 0xF0 && j - i >= 4)
    return ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
           ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
           (static_cast<unsigned char>(s[i + 3]) & 0x3F);
  return 0;
}

int codepoint_width(uint32_t cp) {
  // Box drawing / block elements / braille = 1 cell in terminals
  if (cp >= 0x2500 && cp <= 0x259F) return 1;
  if (cp >= 0x2800 && cp <= 0x28FF) return 1;  // braille
  // Emoji & misc symbols often 2 cells (⚙ ✦ etc.) — must match Screen::put
  if (cp >= 0x1F300 && cp <= 0x1FAFF) return 2;
  if (cp >= 0x2600 && cp <= 0x27BF) return 2;
  if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
      (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
      (cp >= 0xFE10 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
      (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x2FFFD))
    return 2;
  return 1;
}

size_t display_width(std::string_view s) {
  size_t w = 0, i = 0;
  while (i < s.size()) {
    size_t j = next_cp(s, i);
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      w += (c == '\t') ? 4 : 1;
    } else {
      uint32_t cp = decode_cp(s, i, j);
      w += static_cast<size_t>(codepoint_width(cp));
    }
    i = j;
  }
  return w;
}

}  // namespace termclerk::utf8
