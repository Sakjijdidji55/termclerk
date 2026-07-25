#include "termclerk/tui.hpp"

#include "termclerk/utf8.hpp"
#include "termclerk/version.hpp"

#include <algorithm>

namespace termclerk::tui {

void draw_box(Screen& scr, int r0, int c0, int h, int w, Style border) {
  if (h < 3 || w < 4) return;
  std::string top = "╭";
  std::string bot = "╰";
  for (int c = 0; c < w - 2; ++c) {
    top += "─";
    bot += "─";
  }
  top += "╮";
  bot += "╯";
  scr.put(r0, c0, top, border);
  scr.put(r0 + h - 1, c0, bot, border);
  for (int r = 1; r < h - 1; ++r) {
    scr.put(r0 + r, c0, "│", border);
    for (int c = 1; c < w - 1; ++c) {
      Cell e;
      e.ch = " ";
      scr.put_cell(r0 + r, c0 + c, e);
    }
    scr.put(r0 + r, c0 + w - 1, "│", border);
  }
}

bool draw_overlay(Screen& scr, const OverlayFrame& ov, int* caret_row, int* caret_col) {
  int rows = scr.rows();
  int cols = scr.cols();
  int h = std::min(rows - 2, std::max(12, std::min(rows - 2, 18)));
  int w = std::min(cols - 2, std::max(48, cols * 3 / 4));
  int r0 = (rows - h) / 2;
  int c0 = (cols - w) / 2;

  Style border{Color::BrightCyan};
  Style title_s{Color::BrightWhite};
  title_s.bold = true;
  Style dim{Color::BrightBlack};
  dim.dim = true;

  draw_box(scr, r0, c0, h, w, border);

  std::string head = std::string("> ") + kAppName + " · [" + ov.chat_id + "] · " + ov.title;
  while ((int)head.size() > w - 4 && head.size() > 8) head.pop_back();
  scr.put(r0, c0 + 2, head, title_s);

  int list_top = r0 + 2;
  int list_h = h - 5;
  if (ov.input_mode) list_h -= 1;
  if (list_h < 1) list_h = 1;

  int scroll = ov.list_scroll;
  if (ov.selected < scroll) scroll = ov.selected;
  if (ov.selected >= scroll + list_h) scroll = ov.selected - list_h + 1;
  if (scroll < 0) scroll = 0;

  for (int i = 0; i < list_h; ++i) {
    int li = scroll + i;
    if (li >= (int)ov.lines.size()) break;
    Style s{Color::White};
    const bool focused = !ov.input_mode && ov.selected >= 0 && li == ov.selected;
    if (focused) {
      s.fg = Color::Black;
      s.bg = Color::BrightCyan;
      s.bold = true;
      for (int c = 1; c < w - 1; ++c) {
        Cell cell;
        cell.ch = " ";
        cell.style = s;
        scr.put_cell(list_top + i, c0 + c, cell);
      }
    }
    std::string raw = ov.lines[(size_t)li];
    std::string line = focused ? (std::string("▸ ") + raw) : (std::string("  ") + raw);
    int maxw = w - 4;
    while ((int)utf8::display_width(line) > maxw && line.size() > 2)
      line.resize(utf8::prev_cp(line, line.size()));
    scr.put(list_top + i, c0 + 2, line, s);
  }

  int input_row = r0 + h - 3;
  if (ov.input_mode) {
    std::string shown = "> " + ov.input;
    if ((int)shown.size() > w - 4) shown = shown.substr(0, (size_t)w - 4);
    scr.put(input_row, c0 + 2, shown, Style{Color::BrightYellow});
    if (caret_row && caret_col) {
      *caret_row = input_row;
      *caret_col = c0 + 2 + 2 + (int)ov.input.size();
      if (*caret_col >= c0 + w - 1) *caret_col = c0 + w - 2;
    }
  } else if (caret_row && caret_col) {
    int sel_vis = ov.selected - scroll;
    if (sel_vis < 0) sel_vis = 0;
    if (sel_vis >= list_h) sel_vis = list_h - 1;
    *caret_row = list_top + sel_vis;
    *caret_col = c0 + 2;
  }

  std::string foot = ov.footer;
  if ((int)ov.lines.size() > list_h)
    foot += "  [" + std::to_string(ov.selected + 1) + "/" + std::to_string(ov.lines.size()) + "]";
  if ((int)foot.size() > w - 4) foot = foot.substr(0, (size_t)w - 4);
  scr.put(r0 + h - 2, c0 + 2, foot, dim);
  return true;
}

}  // namespace termclerk::tui
