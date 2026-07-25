#include "termclerk/utf8.hpp"
namespace termclerk::tui {
size_t caret_byte_at_col(const std::string& s, size_t col) {
  size_t i = 0, c = 0;
  while (i < s.size() && c < col) {
    size_t n = termclerk::utf8::next_cp(s, i);
    c += (static_cast<unsigned char>(s[i]) < 0x80) ? 1 : 2;
    i = n;
  }
  return i;
}
}
