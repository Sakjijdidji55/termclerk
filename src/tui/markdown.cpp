#include "termclerk/tui.hpp"

#include "termclerk/config.hpp"
#include "termclerk/utf8.hpp"

#include <cctype>
#include <sstream>
#include <vector>

namespace termclerk::tui {
namespace {

struct Span {
  Style style;
  std::string text;
};

Color cfg_color(const std::string& name, Color fallback) {
  return color_from_name(name, fallback);
}

/** Parse inline markdown into styled spans (markers stripped). */
std::vector<Span> parse_inline(const std::string& in, Style base) {
  std::vector<Span> out;
  auto& cfg = termclerk::Config::instance();
  auto push = [&](Style s, const std::string& t) {
    if (t.empty()) return;
    if (!out.empty() && out.back().style.fg == s.fg && out.back().style.bold == s.bold &&
        out.back().style.dim == s.dim) {
      out.back().text += t;
    } else {
      out.push_back({s, t});
    }
  };

  size_t i = 0;
  std::string plain;
  auto flush_plain = [&]() {
    if (!plain.empty()) {
      push(base, plain);
      plain.clear();
    }
  };

  while (i < in.size()) {
    // `code`
    if (in[i] == '`') {
      size_t j = in.find('`', i + 1);
      if (j != std::string::npos) {
        flush_plain();
        Style cs = base;
        cs.fg = cfg_color(cfg.md_code, Color::SoftGray);
        cs.bold = false;
        push(cs, in.substr(i + 1, j - i - 1));
        i = j + 1;
        continue;
      }
    }
    // **bold** or __bold__
    if ((in[i] == '*' && i + 1 < in.size() && in[i + 1] == '*') ||
        (in[i] == '_' && i + 1 < in.size() && in[i + 1] == '_')) {
      char m = in[i];
      size_t j = in.find(std::string(2, m), i + 2);
      if (j != std::string::npos) {
        flush_plain();
        Style bs = base;
        bs.bold = true;
        // Keep body palette — emphasize with weight, not a loud color
        bs.fg = cfg_color(cfg.md_text, Color::White);
        push(bs, in.substr(i + 2, j - i - 2));
        i = j + 2;
        continue;
      }
    }
    // *italic* only when tightly closed (no space after open)
    if (in[i] == '*' && i + 1 < in.size() && in[i + 1] != '*' && in[i + 1] != ' ') {
      size_t j = in.find('*', i + 1);
      if (j != std::string::npos && j > i + 1 && in[j - 1] != ' ') {
        flush_plain();
        Style is = base;
        is.fg = Color::SoftGray;
        push(is, in.substr(i + 1, j - i - 1));
        i = j + 1;
        continue;
      }
    }
    // [label](url) → label
    if (in[i] == '[') {
      size_t mid = in.find("](", i + 1);
      if (mid != std::string::npos) {
        size_t end = in.find(')', mid + 2);
        if (end != std::string::npos) {
          flush_plain();
          Style ls = base;
          ls.fg = cfg_color(cfg.link_color, Color::SoftGray);
          push(ls, in.substr(i + 1, mid - i - 1));
          i = end + 1;
          continue;
        }
      }
    }
    plain.push_back(in[i]);
    ++i;
  }
  flush_plain();
  if (out.empty()) out.push_back({base, ""});
  return out;
}

/** Wrap spans into display rows of at most `width` columns. */
std::vector<MdLine> wrap_spans(const std::vector<Span>& spans, int width) {
  std::vector<MdLine> rows;
  MdLine cur;
  int cur_w = 0;
  auto flush = [&]() {
    if (cur.spans.empty() && cur.text.empty()) {
      // allow empty row
    }
    rows.push_back(std::move(cur));
    cur = {};
    cur_w = 0;
  };

  for (auto& sp : spans) {
    size_t i = 0;
    while (i < sp.text.size()) {
      size_t n = utf8::next_cp(sp.text, i);
      int cw = (int)utf8::display_width(std::string_view(sp.text.data() + i, n - i));
      if (cur_w + cw > width && cur_w > 0) flush();
      std::string cp = sp.text.substr(i, n - i);
      if (!cur.spans.empty() && cur.spans.back().style.fg == sp.style.fg &&
          cur.spans.back().style.bold == sp.style.bold &&
          cur.spans.back().style.dim == sp.style.dim) {
        cur.spans.back().text += cp;
      } else {
        cur.spans.push_back({sp.style, cp});
      }
      cur_w += cw;
      i = n;
    }
  }
  if (!cur.spans.empty() || rows.empty()) flush();
  return rows;
}

bool is_hr(const std::string& t) {
  if (t.size() < 3) return false;
  char c = t[0];
  if (c != '-' && c != '*' && c != '_') return false;
  for (char ch : t) {
    if (ch != c && ch != ' ') return false;
  }
  int count = 0;
  for (char ch : t)
    if (ch == c) ++count;
  return count >= 3;
}

}  // namespace

std::vector<MdLine> render_markdown_chunk(const std::string& md, int width) {
  if (width <= 0) width = 80;
  std::vector<MdLine> lines;
  std::istringstream is(md);
  std::string line;
  bool in_code = false;
  auto& cfg = termclerk::Config::instance();

  while (std::getline(is, line)) {
    // strip CR
    if (!line.empty() && line.back() == '\r') line.pop_back();

    if (line.rfind("```", 0) == 0) {
      in_code = !in_code;
      Style s;
      s.fg = Color::BrightBlack;
      s.dim = true;
      MdLine ml;
      ml.spans.push_back({s, in_code ? "┌── code" : "└──────"});
      lines.push_back(std::move(ml));
      continue;
    }

    if (in_code) {
      Style s;
      s.fg = cfg_color(cfg.md_code, Color::SoftGray);
      // wrap code as plain
      size_t i = 0;
      if (line.empty()) {
        MdLine ml;
        ml.spans.push_back({s, ""});
        lines.push_back(std::move(ml));
        continue;
      }
      while (i < line.size()) {
        size_t take = 0, w = 0, j = i;
        while (j < line.size()) {
          size_t n = utf8::next_cp(line, j);
          size_t cw = utf8::display_width(std::string_view(line.data() + j, n - j));
          if (w + cw > (size_t)width) break;
          w += cw;
          take = n - i;
          j = n;
        }
        if (take == 0) take = utf8::next_cp(line, i) - i;
        MdLine ml;
        ml.spans.push_back({s, line.substr(i, take)});
        lines.push_back(std::move(ml));
        i += take;
      }
      continue;
    }

    if (is_hr(line)) {
      Style s;
      s.fg = Color::BrightBlack;
      s.dim = true;
      MdLine ml;
      std::string bar;
      int n = std::min(width, 40);
      for (int i = 0; i < n; ++i) bar += "─";
      ml.spans.push_back({s, bar});
      lines.push_back(std::move(ml));
      continue;
    }

    Style base;
    base.fg = cfg_color(cfg.md_text, Color::White);
    std::string t = line;
    std::string prefix;

    // ATX headers # … ###### — same sober hue; hierarchy via weight / slight dim
    size_t hashes = 0;
    while (hashes < t.size() && t[hashes] == '#') ++hashes;
    if (hashes >= 1 && hashes <= 6 && hashes < t.size() && t[hashes] == ' ') {
      t = t.substr(hashes + 1);
      base.bold = true;
      base.fg = cfg_color(cfg.md_heading, Color::White);
      if (hashes >= 3) base.dim = true;
    } else if (t.rfind("- ", 0) == 0 || t.rfind("* ", 0) == 0) {
      t = t.substr(2);
      prefix = "• ";
      base.fg = cfg_color(cfg.md_text, Color::White);
    } else if (t.size() >= 3 && std::isdigit(static_cast<unsigned char>(t[0]))) {
      size_t k = 0;
      while (k < t.size() && std::isdigit(static_cast<unsigned char>(t[k]))) ++k;
      if (k < t.size() && t[k] == '.' && k + 1 < t.size() && t[k + 1] == ' ') {
        prefix = t.substr(0, k + 1) + " ";
        t = t.substr(k + 2);
        base.fg = cfg_color(cfg.md_text, Color::White);
      }
    } else if (t.rfind("> ", 0) == 0) {
      t = t.substr(2);
      prefix = "│ ";
      base.fg = cfg_color(cfg.md_quote, Color::BrightBlack);
      base.dim = true;
    }

    auto spans = parse_inline(t, base);
    if (!prefix.empty()) {
      Style ps = base;
      ps.fg = cfg_color(cfg.md_list, Color::SoftGray);
      ps.dim = false;
      spans.insert(spans.begin(), {ps, prefix});
    }

    int avail = width;
    auto wrapped = wrap_spans(spans, avail);
    for (auto& row : wrapped) lines.push_back(std::move(row));
  }

  // No trailing newline in source → istringstream may still have read all; if md non-empty but
  // no lines (edge: empty md), OK.
  if (lines.empty() && !md.empty() && md.find('\n') == std::string::npos) {
    // single line without newline already handled by getline; if somehow empty, fallback
  }
  return lines;
}

}  // namespace termclerk::tui
