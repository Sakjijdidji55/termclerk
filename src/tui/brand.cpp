#include "termclerk/tui.hpp"

#include "termclerk/config.hpp"
#include "termclerk/utf8.hpp"
#include "termclerk/version.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace termclerk::tui {
namespace {

const char* braille_spin(int frame) {
  static const char* frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
  return frames[frame % 10];
}

const char* spark_spin(int frame) {
  static const char* frames[] = {".", "*", ".", "+", ".", "*"};
  return frames[frame % 6];
}

std::string pad_center(const std::string& s, int width) {
  int dw = (int)utf8::display_width(s);
  if (dw >= width) return s;
  int left = (width - dw) / 2;
  return std::string((size_t)left, ' ') + s;
}

std::string pad_inner(const std::string& s, int inner_w) {
  int dw = (int)utf8::display_width(s);
  if (dw >= inner_w) return s;
  return s + std::string((size_t)(inner_w - dw), ' ');
}

std::string hbar(int n) {
  std::string s;
  s.reserve((size_t)n * 3);
  for (int i = 0; i < n; ++i) s += "─";
  return s;
}

std::string fit_w(const std::string& s, int width) {
  if (width < 1) return {};
  if ((int)utf8::display_width(s) <= width) return s;
  std::string out = s;
  while (!out.empty() && (int)utf8::display_width(out) > width)
    out.resize(utf8::prev_cp(out, out.size()));
  return out;
}

// anim_phase: -1 = full; 0..3 progressive (top / sides / text / bottom)
int draw_loom_box(Screen& scr, int r0, int c0, int anim_phase, bool running, int frame,
                  bool compact) {
  std::string inner = std::string("> ") + kAppName;
  int pad = compact ? 1 : 2;
  int inner_w = (int)utf8::display_width(inner) + pad * 2;
  if (inner_w < (compact ? 8 : 12)) inner_w = compact ? 8 : 12;
  int box_w = inner_w + 2;

  Style border{running ? color_from_name(termclerk::Config::instance().theme_brand, Color::SoftGray)
                       : Color::SoftGray};
  border.bold = false;
  Style text{Color::BrightWhite};
  text.bold = true;

  if (anim_phase < 0 || anim_phase >= 0) {
    std::string top = "╭" + hbar(inner_w) + "╮";
    if (anim_phase == 0) {
      int show = 2 + (frame % std::max(1, box_w + 4));
      if (show > box_w) show = box_w;
      std::string partial = "╭";
      for (int i = 0; i < inner_w && (int)partial.size() < show; ++i) partial += "─";
      if (show >= box_w) partial = top;
      scr.put(r0, c0, partial, border);
    } else {
      scr.put(r0, c0, top, border);
    }
  }

  if (anim_phase < 0 || anim_phase >= 1) {
    scr.put(r0 + 1, c0, "│", border);
    scr.put(r0 + 1, c0 + box_w - 1, "│", border);
  }
  if (anim_phase < 0 || anim_phase >= 2) {
    std::string body = pad_inner(std::string(pad, ' ') + inner, inner_w);
    scr.put(r0 + 1, c0 + 1, body, text);
    (void)frame;
  }
  if (anim_phase < 0 || anim_phase >= 3) {
    scr.put(r0 + 2, c0, "╰" + hbar(inner_w) + "╯", border);
  }
  return box_w;
}

void draw_activity_strip(Screen& scr, int anim_frame, bool running, const std::string& status,
                         const std::string& tool_anim) {
  const int cols = scr.cols();
  Style act{Color::BrightBlack};
  act.dim = true;
  std::string activity;
  if (running) {
    act.fg = Color::BrightCyan;
    act.dim = false;
    act.bold = true;
    activity = std::string(braille_spin(anim_frame)) + " ";
    if (!tool_anim.empty()) {
      activity += tool_anim;
    } else {
      activity += status.empty() ? "thinking" : status;
      static const char* pulse[] = {"·····", "•····", "·•···", "··•··", "···•·", "····•"};
      activity += "  ";
      activity += pulse[anim_frame % 6];
    }
  } else {
    activity = std::string(spark_spin(anim_frame / 3)) + " idle · " + status;
  }
  activity = fit_w(activity, cols - 2);
  scr.fill_row(0, {});
  scr.put(0, 1, activity, act);
}

}  // namespace

int draw_brand_header(Screen& scr, int anim_frame, bool running, const std::string& chat_id,
                      const std::string& model, const std::string& status,
                      const std::string& tool_anim) {
  const int cols = scr.cols();
  const bool compact = cols < 56;
  const int box_h = 3;

  draw_activity_strip(scr, anim_frame, running, status, tool_anim);

  int box_w = draw_loom_box(scr, 1, 1, -1, running, anim_frame, compact);

  if (termclerk::Config::instance().mascot_anim && cols >= 48) {
    int mc = std::max(1, cols - kMascotCols - kMascotBubble - 1);
    // Keep cat clear of meta text
    if (mc > box_w + 18) draw_mascot_header(scr, 0, mc, anim_frame, running);
  }

  Style meta_hi{Color::Cyan};
  meta_hi.bold = true;
  Style meta{Color::BrightBlack};
  meta.dim = true;
  int meta_col = 1 + box_w + 2;
  if (meta_col < cols - 6) {
    std::string line1 = "[" + chat_id + "]";
    if (!model.empty()) {
      line1 += "  ";
      line1 += model;
    }
    scr.put(1, meta_col, fit_w(line1, cols - meta_col - 1), meta_hi);

    std::string line2 = "terminal coding agent";
    if (!compact) {
      line2 += "  ·  v";
      line2 += kAppVersion;
    }
    scr.put(2, meta_col, fit_w(line2, cols - meta_col - 1), meta);

    if (running) {
      Style run{Color::BrightCyan};
      run.bold = true;
      scr.put(3, meta_col, std::string(braille_spin(anim_frame)) + " running", run);
    } else {
      scr.put(3, meta_col, "ready", meta);
    }
  }

  int rule_row = 1 + box_h;
  // Stable solid rule — do not animate pattern (avoids dirtying the whole row each frame)
  Style rule{running ? Color::BrightCyan : Color::BrightBlack};
  if (!running) rule.dim = true;
  scr.put(rule_row, 0, hbar(cols), rule);
  return rule_row + 1;
}

void draw_brand_header_anim(Screen& scr, int anim_frame, bool running, const std::string& status,
                            const std::string& tool_anim) {
  // Lightweight tick: activity strip + spinner + persistent mascot.
  draw_activity_strip(scr, anim_frame, running, status, tool_anim);
  const int cols = scr.cols();
  if (running) {
    const bool compact = cols < 56;
    std::string inner = std::string("> ") + kAppName;
    int pad = compact ? 1 : 2;
    int inner_w = (int)utf8::display_width(inner) + pad * 2;
    if (inner_w < (compact ? 8 : 12)) inner_w = compact ? 8 : 12;
    int box_w = inner_w + 2;
    int meta_col = 1 + box_w + 2;
    if (meta_col < cols - 10) {
      Style run{Color::BrightCyan};
      run.bold = true;
      scr.put(3, meta_col, "            ", Style{});
      scr.put(3, meta_col, std::string(braille_spin(anim_frame)) + " running", run);
    }
  }
  if (termclerk::Config::instance().mascot_anim && cols >= 48) {
    const bool compact = cols < 56;
    std::string inner = std::string("> ") + kAppName;
    int pad = compact ? 1 : 2;
    int inner_w = (int)utf8::display_width(inner) + pad * 2;
    if (inner_w < (compact ? 8 : 12)) inner_w = compact ? 8 : 12;
    int box_w = inner_w + 2;
    int mc = std::max(1, cols - kMascotCols - kMascotBubble - 1);
    if (mc > box_w + 18) draw_mascot_header(scr, 0, mc, anim_frame, running);
  }
}

void draw_status_separator(Screen& scr, int sep_row, int anim_frame, bool running,
                           const std::string& status, const std::string& tool_anim) {
  if (sep_row < 0 || sep_row >= scr.rows()) return;
  const int cols = scr.cols();
  scr.fill_row(sep_row, {});
  static const char* kSpin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
  static const char* kPhrases[] = {
      "thinking",      "reasoning",     "reading context", "crafting reply",
      "weaving words", "almost there",  "polishing",       "working",
  };
  std::string label;
  Style lab;
  Style rule{Color::BrightBlack};
  rule.dim = true;
  if (running) {
    lab.fg = Color::BrightCyan;
    lab.bold = true;
    std::string spin = kSpin[anim_frame % 10];
    if (!tool_anim.empty()) {
      label = spin + " " + tool_anim;
    } else if (!status.empty() && status != "running" && status != "ready") {
      label = spin + " " + status;
    } else {
      label = std::string(spin) + " " + kPhrases[(anim_frame / 8) % 8];
    }
  } else {
    lab.fg = Color::BrightGreen;
    lab.dim = true;
    label = "ready";
  }
  int max_lab = std::max(4, cols - 6);
  while ((int)utf8::display_width(label) > max_lab && label.size() > 2)
    label.resize(utf8::prev_cp(label, label.size()));
  std::string mid = " " + label + " ";
  int mid_w = (int)utf8::display_width(mid);
  int left = std::max(1, (cols - mid_w) / 2);
  int right = std::max(1, cols - left - mid_w);
  std::string bar;
  for (int i = 0; i < left; ++i) bar += "─";
  scr.put(sep_row, 0, bar, rule);
  scr.put(sep_row, left, mid, lab);
  bar.clear();
  for (int i = 0; i < right; ++i) bar += "─";
  scr.put(sep_row, left + mid_w, bar, rule);
}

void draw_splash_page(Screen& scr, int anim_frame, int elapsed_ms, const std::string& load_status,
                      int load_pct) {
  const int rows = scr.rows();
  const int cols = scr.cols();
  scr.clear();

  // Richer staged entrance (~2.8s) then hold with boot status
  int phase = 0;
  if (elapsed_ms >= 200) phase = 1;    // sparks
  if (elapsed_ms >= 450) phase = 2;    // box top
  if (elapsed_ms >= 750) phase = 3;    // box sides + text
  if (elapsed_ms >= 1100) phase = 4;   // box bottom
  if (elapsed_ms >= 1500) phase = 5;   // tagline
  if (elapsed_ms >= 1900) phase = 6;   // version + boot
  if (elapsed_ms >= 2400) phase = 7;   // orbit + ready pulse

  Style dim{Color::BrightBlack};
  dim.dim = true;
  Style spark_hi{Color::BrightCyan};
  spark_hi.dim = true;

  // Twinkling field (two layers)
  int sparks = std::max(6, cols * rows / 120);
  for (int i = 0; i < sparks; ++i) {
    int r = (i * 37 + anim_frame * 2) % std::max(1, rows);
    int c = (i * 91 + anim_frame * 3) % std::max(1, cols);
    if (r <= 0 || r >= rows - 3) continue;
    if ((i + anim_frame) % 5 == 0) {
      scr.put(r, c, (i % 3 == 0) ? "✦" : "·", (i % 4 == 0) ? spark_hi : dim);
    }
  }

  bool compact = cols < 40;
  int inner_est = compact ? 10 : 14;
  int box_w_est = inner_est + 2;
  int box_h = 3;
  int r0 = std::max(1, rows / 2 - 5);
  int c0 = std::max(0, (cols - box_w_est) / 2);

  int box_phase = -1;
  if (phase < 2) box_phase = -2;  // nothing
  else if (phase == 2) box_phase = 0;
  else if (phase == 3) box_phase = 2;
  else if (phase == 4) box_phase = 3;
  else box_phase = -1;

  if (box_phase >= -1 && box_phase != -2) {
    draw_loom_box(scr, r0, c0, box_phase, phase >= 7, anim_frame, compact);
  }

  // Cat + progress bar enter together: walk left → center over the same fill window
  if (termclerk::Config::instance().mascot_anim) {
    Style ms{color_from_name(termclerk::Config::instance().theme_brand, Color::SoftGray)};
    const int start_col = 1;
    const int end_col = std::max(1, (cols - kMascotCols) / 2);
    constexpr int kWalkEndMs = 3200;  // match progress fill duration
    float t = 0.f;
    if (elapsed_ms <= 0)
      t = 0.f;
    else if (elapsed_ms >= kWalkEndMs)
      t = 1.f;
    else {
      t = (float)elapsed_ms / (float)kWalkEndMs;
      t = 1.f - (1.f - t) * (1.f - t);  // ease-out with the bar
    }
    int walk_col = start_col + (int)std::lround((end_col - start_col) * t);
    int walk_row = std::max(1, r0 - kMascotRows - 1);
    draw_mascot_walk(scr, walk_row, walk_col, anim_frame, ms, false);
  }

  // Soft orbit dots around the logo once the box is up
  if (phase >= 5) {
    int cx = c0 + box_w_est / 2;
    int cy = r0 + 1;
    for (int k = 0; k < 6; ++k) {
      double ang = (anim_frame * 0.35) + k * (3.14159265 / 3.0);
      int or_ = cy + (int)std::lround(std::sin(ang) * 2.2);
      int oc = cx + (int)std::lround(std::cos(ang) * (box_w_est / 2.0 + 3));
      if (or_ > 0 && or_ < rows - 3 && oc > 0 && oc < cols - 1) {
        Style o{k % 2 ? Color::SoftGray : Color::Orange};
        o.dim = true;
        scr.put(or_, oc, "·", o);
      }
    }
  }

  if (phase >= 5) {
    Style tag{Color::SoftGray};
    if (phase < 6) tag.dim = true;
    const char* full = "terminal coding agent";
    int n = (int)std::strlen(full);
    int show = n;
    if (phase == 5) {
      int t = elapsed_ms - 1500;
      show = std::min(n, std::max(0, t / 28));
    }
    std::string tagline(full, full + show);
    if (phase == 5 && show < n && (anim_frame % 2 == 0)) tagline += "▌";
    scr.put(r0 + box_h + 1, 0, pad_center(tagline, cols), tag);
  }

  if (phase >= 6) {
    Style ver{Color::BrightBlack};
    ver.dim = true;
    std::string hint = std::string("v") + kAppVersion;
    if (load_pct >= 100 || phase >= 7)
      hint += "  ·  press any key";
    else
      hint += "  ·  loading workspace";
    scr.put(r0 + box_h + 2, 0, pad_center(hint, cols), ver);

    if (!load_status.empty()) {
      Style ls{Color::Orange};
      ls.dim = load_pct < 100;
      std::string spin = std::string(braille_spin(anim_frame)) + " ";
      scr.put(r0 + box_h + 3, 0, pad_center(spin + load_status, cols), ls);
    }
  }

  // Progress: refined inset track with tip glow (theme-aligned)
  constexpr int kFillMs = 3200;
  int time_pct = 0;
  if (elapsed_ms <= 0)
    time_pct = 0;
  else if (elapsed_ms >= kFillMs)
    time_pct = 100;
  else
    time_pct = (int)((elapsed_ms * 100LL) / kFillMs);
  int boot = std::clamp(load_pct, 0, 100);
  int display_pct = std::max(time_pct, boot);
  if (phase < 2) display_pct = std::min(display_pct, 8);

  const int pct_row = rows - 3;
  const int bar_row = rows - 2;
  const int margin = std::max(6, cols / 6);
  const int track_w = std::max(12, cols - margin * 2);
  const int filled = std::clamp((display_pct * track_w) / 100, 0, track_w);
  const int bar_c0 = (cols - track_w) / 2;

  if (pct_row >= 0) {
    Style pct_s{Color::SoftGray};
    char buf[48];
    if (display_pct >= 100)
      std::snprintf(buf, sizeof(buf), "ready  ·  100%%");
    else
      std::snprintf(buf, sizeof(buf), "loading  ·  %d%%", display_pct);
    scr.put(pct_row, 0, pad_center(buf, cols), pct_s);
  }

  if (bar_row >= 0 && bar_c0 >= 0) {
    Style track{Color::BrightBlack};
    track.dim = true;
    Style fill{Color::Orange};
    Style tip{Color::White};
    tip.bold = true;
    // left cap
    if (bar_c0 - 1 >= 0) scr.put(bar_row, bar_c0 - 1, "‹", track);
    for (int i = 0; i < track_w; ++i) {
      Cell cell;
      cell.width = 1;
      if (i < filled) {
        // soft gradient: denser toward the tip
        if (i == filled - 1) {
          cell.ch = "●";
          cell.style = tip;
        } else if (i >= filled - 3 && filled >= 3) {
          cell.ch = "━";
          cell.style = fill;
        } else {
          cell.ch = "━";
          cell.style = fill;
          if ((i + anim_frame / 4) % 7 == 0) cell.style.fg = Color::Yellow;
        }
      } else {
        cell.ch = "─";
        cell.style = track;
      }
      scr.put_cell(bar_row, bar_c0 + i, cell);
    }
    if (bar_c0 + track_w < cols) scr.put(bar_row, bar_c0 + track_w, "›", track);
  }
}

void draw_exit_page(Screen& scr, int anim_frame, int elapsed_ms, const std::string& status) {
  const int rows = scr.rows();
  const int cols = scr.cols();
  scr.clear();

  Style dim{Color::BrightBlack};
  dim.dim = true;
  // Soft fade: fewer sparks as time passes
  int sparks = std::max(2, (cols * rows / 140) - elapsed_ms / 80);
  for (int i = 0; i < sparks; ++i) {
    int r = (i * 41 + anim_frame) % std::max(1, rows);
    int c = (i * 73 + anim_frame * 2) % std::max(1, cols);
    if (r > 0 && r < rows - 2) scr.put(r, c, "·", dim);
  }

  bool compact = cols < 40;
  int r0 = std::max(1, rows / 2 - 3);
  int inner_est = compact ? 10 : 14;
  int c0 = std::max(0, (cols - (inner_est + 2)) / 2);

  // Box retracts: full → sides → top only
  int phase = 0;
  if (elapsed_ms > 180) phase = 1;
  if (elapsed_ms > 360) phase = 2;
  if (elapsed_ms > 540) phase = 3;
  int box_phase = (phase == 0) ? -1 : (phase == 1) ? 2 : (phase == 2) ? 0 : -2;
  if (box_phase != -2) draw_loom_box(scr, r0, c0, box_phase, false, anim_frame, compact);

  // Cat walks center → right above the logo (ears not covered by status text)
  if (termclerk::Config::instance().mascot_anim) {
    Style ms{color_from_name(termclerk::Config::instance().theme_brand, Color::SoftGray)};
    const int start_col = std::max(1, (cols - kMascotCols) / 2);
    const int end_col = std::max(start_col, cols - kMascotCols - 1);
    constexpr int kWalkMs = 750;
    float t = 0.f;
    if (elapsed_ms <= 0)
      t = 0.f;
    else if (elapsed_ms >= kWalkMs)
      t = 1.f;
    else {
      t = (float)elapsed_ms / (float)kWalkMs;
      t = t * t;  // ease-in — starts slow from center
    }
    int walk_col = start_col + (int)std::lround((end_col - start_col) * t);
    int walk_row = std::max(1, r0 - kMascotRows - 1);
    if (t < 1.f || elapsed_ms < kWalkMs + 80)
      draw_mascot_walk(scr, walk_row, walk_col, anim_frame, ms, /*mirror_x=*/false);
  }

  Style msg{Color::SoftGray};
  msg.bold = true;
  std::string line = status.empty() ? "saving…" : status;
  if (elapsed_ms < 500) line = std::string(braille_spin(anim_frame)) + "  " + line;
  else line = "✓  " + line;
  scr.put(r0 + 4, 0, pad_center(line, cols), msg);

  Style bye{Color::BrightBlack};
  bye.dim = true;
  if (elapsed_ms > 400)
    scr.put(r0 + 6, 0, pad_center(std::string("goodbye · ") + kAppName, cols), bye);
}

}  // namespace termclerk::tui
