#include "termclerk/tui.hpp"

#include "termclerk/utf8.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace termclerk::tui {
namespace {

// --- Expression catalogue (face row; ears + paws shared with light motion) -
enum class Expr : int {
  Calm = 0,
  Blink,
  Happy,
  Curious,
  Sleepy,
  WinkL,
  WinkR,
  Excited,
  Love,
  Count
};

const char* kEars = R"( /\_/\ )";

const char* face_of(Expr e) {
  switch (e) {
    case Expr::Calm: return R"(( ^.^ ))";
    case Expr::Blink: return R"(( -.- ))";
    case Expr::Happy: return R"(( ^ω^ ))";
    case Expr::Curious: return R"(( o.o ))";
    case Expr::Sleepy: return R"(( - ω-))";
    case Expr::WinkL: return R"(( ^.• ))";
    case Expr::WinkR: return R"(( •.^ ))";
    case Expr::Excited: return R"((≧∇≦) )";
    case Expr::Love: return R"((♡.♡) )";
    default: return R"(( ^.^ ))";
  }
}

// Tiny paw row — cycles for a walking feel
const char* paw_of(int frame, bool running) {
  int pace = running ? 8 : 12;
  switch ((frame / pace) % 4) {
    case 0: return R"( /| |\ )";
    case 1: return R"(  |||  )";
    case 2: return R"( \| |/ )";
    default: return R"( /|||\ )";
  }
}

const Expr kIdleMoods[] = {
    Expr::Calm,    Expr::Curious, Expr::Happy, Expr::Calm,
    Expr::Sleepy,  Expr::WinkL,   Expr::Calm,  Expr::Love,
    Expr::Curious, Expr::WinkR,   Expr::Happy, Expr::Calm,
};
constexpr int kIdleMoodN = (int)(sizeof(kIdleMoods) / sizeof(kIdleMoods[0]));
constexpr int kIdleHold = 72;

const Expr kRunMoods[] = {
    Expr::Happy, Expr::Excited, Expr::Love, Expr::Happy,
    Expr::Excited, Expr::WinkL, Expr::Happy, Expr::Excited,
};
constexpr int kRunMoodN = (int)(sizeof(kRunMoods) / sizeof(kRunMoods[0]));
constexpr int kRunHold = 40;

Expr mood_at(int frame, bool running) {
  if (running) {
    int i = (frame / kRunHold) % kRunMoodN;
    if (i < 0) i = 0;
    return kRunMoods[i];
  }
  int i = (frame / kIdleHold) % kIdleMoodN;
  if (i < 0) i = 0;
  return kIdleMoods[i];
}

bool blink_now(int frame, bool running) {
  int period = running ? 36 : 52;
  int len = running ? 2 : 3;
  int phase = frame % period;
  return phase >= 0 && phase < len;
}

Expr maybe_wink_overlay(Expr base, int frame) {
  if (base != Expr::Calm && base != Expr::Curious) return base;
  int phase = frame % 90;
  if (phase >= 70 && phase < 76) return Expr::WinkL;
  if (phase >= 76 && phase < 82) return Expr::WinkR;
  return base;
}

Expr resolve_expr(int frame, bool running) {
  Expr e = mood_at(frame, running);
  if (!running) e = maybe_wink_overlay(e, frame);
  if (blink_now(frame, running)) return Expr::Blink;
  return e;
}

bool meow_now(int frame, Expr e) {
  if (e != Expr::Happy && e != Expr::Excited && e != Expr::Love) return false;
  int phase = frame % 48;
  return phase < 10;
}

const char* meow_text(int frame) {
  static const char* k[] = {"♪喵", "nya", "♪~", "喵"};
  return k[(frame / 48) % 4];
}

void put_sprite_row(Screen& scr, int row, int col, const char* line, Style style, bool mirror) {
  if (!line || row < 0 || row >= scr.rows()) return;
  std::string s = line;
  if (mirror) {
    for (char& c : s) {
      if (c == '/')
        c = '\\';
      else if (c == '\\')
        c = '/';
      else if (c == '(')
        c = ')';
      else if (c == ')')
        c = '(';
      else if (c == '<')
        c = '>';
      else if (c == '>')
        c = '<';
    }
    std::vector<std::string> cps;
    size_t i = 0;
    while (i < s.size()) {
      size_t j = utf8::next_cp(s, i);
      if (j <= i) break;
      cps.push_back(s.substr(i, j - i));
      i = j;
    }
    std::reverse(cps.begin(), cps.end());
    s.clear();
    for (auto& cp : cps) s += cp;
  }
  int c = col;
  size_t i = 0;
  while (i < s.size() && c < scr.cols()) {
    size_t j = utf8::next_cp(s, i);
    if (j <= i) break;
    std::string ch = s.substr(i, j - i);
    i = j;
    if (ch == " ") {
      ++c;
      continue;
    }
    int w = (int)utf8::display_width(ch);
    if (w < 1) w = 1;
    if (c + w > scr.cols()) break;
    scr.put(row, c, ch, style);
    c += w;
  }
}

void clear_rect(Screen& scr, int row, int col, int rows, int cols) {
  for (int r = 0; r < rows; ++r) {
    int rr = row + r;
    if (rr < 0 || rr >= scr.rows()) continue;
    for (int c = 0; c < cols; ++c) {
      int cc = col + c;
      if (cc < 0 || cc >= scr.cols()) continue;
      scr.put(rr, cc, " ", Style{});
    }
  }
}

Color pulse_color(int frame) {
  static const Color k[] = {Color::Orange, Color::SoftGray, Color::Yellow, Color::White,
                            Color::Orange, Color::BrightBlack};
  return k[(frame / 12) % 6];
}

Color idle_tint(Expr e, int frame) {
  switch (e) {
    case Expr::Happy:
    case Expr::Excited:
      return Color::Orange;
    case Expr::Love:
      return Color::Yellow;
    case Expr::Sleepy:
      return Color::BrightBlack;
    case Expr::Curious:
      return Color::White;
    default:
      return (frame / 30) % 2 ? Color::SoftGray : Color::White;
  }
}

void draw_cat(Screen& scr, int row, int col, Expr e, int frame, bool running, Style style,
              bool mirror) {
  put_sprite_row(scr, row, col, kEars, style, mirror);
  put_sprite_row(scr, row + 1, col, face_of(e), style, mirror);
  put_sprite_row(scr, row + 2, col, paw_of(frame, running), style, mirror);
}

}  // namespace

void draw_mascot_walk(Screen& scr, int row, int col, int anim_frame, Style style, bool mirror_x) {
  Expr e = resolve_expr(anim_frame, /*running=*/false);
  draw_cat(scr, row, col, e, anim_frame, false, style, mirror_x);
}

void draw_mascot_header(Screen& scr, int row, int col, int anim_frame, bool running) {
  const int cat_col = col + kMascotBubble;
  clear_rect(scr, row, col, kMascotRows, kMascotBubble + kMascotCols);

  Expr e = resolve_expr(anim_frame, running);
  Style style;
  if (running) {
    style.fg = pulse_color(anim_frame);
  } else {
    style.fg = idle_tint(e, anim_frame);
  }
  draw_cat(scr, row, cat_col, e, anim_frame, running, style, false);

  if (running && meow_now(anim_frame, e)) {
    Style bub{Color::Orange};
    if ((anim_frame % 48) >= 5) bub.fg = Color::Yellow;
    scr.put(row, col, meow_text(anim_frame), bub);
  }
}

}  // namespace termclerk::tui
