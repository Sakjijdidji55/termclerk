#include "termclerk/tui.hpp"

#include "termclerk/utf8.hpp"

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>

#ifdef TERMCLERK_WINDOWS
#include <windows.h>
#endif

namespace termclerk::tui {

namespace {

std::mutex g_console_mu;

/** Thread-safe console write. On Windows use WriteConsoleW (avoids UCRT fwrite crashes). */
void console_write_utf8(std::string_view utf8) {
  if (utf8.empty()) return;
  std::lock_guard<std::mutex> g(g_console_mu);
#ifdef TERMCLERK_WINDOWS
  HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode = 0;
  if (hout != INVALID_HANDLE_VALUE && GetConsoleMode(hout, &mode)) {
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    if (wlen > 0) {
      std::wstring w(static_cast<size_t>(wlen), L'\0');
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), w.data(), wlen);
      const wchar_t* p = w.data();
      DWORD left = static_cast<DWORD>(wlen);
      while (left > 0) {
        DWORD chunk = left > 16384u ? 16384u : left;
        DWORD written = 0;
        if (!WriteConsoleW(hout, p, chunk, &written, nullptr) || written == 0) break;
        p += written;
        left -= written;
      }
      return;
    }
  }
#endif
  fwrite(utf8.data(), 1, utf8.size(), stdout);
  fflush(stdout);
}

#ifdef TERMCLERK_WINDOWS
std::string read_clipboard_utf8() {
  std::string out;
  HWND wnd = GetConsoleWindow();
  if (!OpenClipboard(wnd ? wnd : nullptr)) return out;
  HANDLE h = GetClipboardData(CF_UNICODETEXT);
  if (h) {
    auto* w = static_cast<const wchar_t*>(GlobalLock(h));
    if (w) {
      int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
      if (n > 1) {
        out.resize(static_cast<size_t>(n - 1));
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
      }
      GlobalUnlock(h);
    }
  } else if ((h = GetClipboardData(CF_TEXT)) != nullptr) {
    auto* a = static_cast<const char*>(GlobalLock(h));
    if (a) {
      int wlen = MultiByteToWideChar(CP_ACP, 0, a, -1, nullptr, 0);
      if (wlen > 1) {
        std::wstring ws(static_cast<size_t>(wlen - 1), L'\0');
        MultiByteToWideChar(CP_ACP, 0, a, -1, ws.data(), wlen);
        int n = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
          out.resize(static_cast<size_t>(n - 1));
          WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, out.data(), n, nullptr, nullptr);
        }
      }
      GlobalUnlock(h);
    }
  }
  CloseClipboard();
  std::string norm;
  norm.reserve(out.size());
  for (size_t i = 0; i < out.size(); ++i) {
    if (out[i] == '\r') {
      if (i + 1 < out.size() && out[i + 1] == '\n') continue;
      norm.push_back('\n');
    } else {
      norm.push_back(out[i]);
    }
  }
  return norm;
}
#endif

}  // namespace

void Screen::resize(int rows, int cols) {
  if (rows < 4) rows = 4;
  if (cols < 20) cols = 20;
  rows_ = rows;
  cols_ = cols;
  cur_.assign(static_cast<size_t>(rows_ * cols_), Cell{});
  prev_.assign(static_cast<size_t>(rows_ * cols_), Cell{});
  full_ = true;
  dirty_ = true;
}

void Screen::clear(Style s) {
  Cell c;
  c.style = s;
  c.ch = " ";
  for (auto& x : cur_) x = c;
  dirty_ = true;
}

void Screen::fill_row(int row, Style s) {
  if (row < 0 || row >= rows_) return;
  for (int c = 0; c < cols_; ++c) {
    Cell cell;
    cell.style = s;
    cell.ch = " ";
    put_cell(row, c, cell);
  }
}

void Screen::put_cell(int row, int col, Cell c) {
  if (row < 0 || col < 0 || row >= rows_ || col >= cols_) return;
  cur_[static_cast<size_t>(row * cols_ + col)] = std::move(c);
  dirty_ = true;
}

void Screen::put(int row, int col, const std::string& text, Style s) {
  int x = col;
  size_t i = 0;
  while (i < text.size() && row < rows_) {
    if (text[i] == '\n') {
      // TUI: never auto-wrap into the next row (corrupts chrome). Stop at newline.
      break;
    }
    if (x >= cols_) break;  // clip — do not wrap to next row
    size_t j = utf8::next_cp(text, i);
    int width = 1;
    if (static_cast<unsigned char>(text[i]) >= 0x80) {
      uint32_t cp = 0;
      unsigned char b0 = static_cast<unsigned char>(text[i]);
      if ((b0 & 0xF0) == 0xE0 && j - i >= 3) {
        cp = ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
             (static_cast<unsigned char>(text[i + 2]) & 0x3F);
      } else if ((b0 & 0xF8) == 0xF0 && j - i >= 4) {
        cp = ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
             ((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
             (static_cast<unsigned char>(text[i + 3]) & 0x3F);
      } else if ((b0 & 0xE0) == 0xC0 && j - i >= 2) {
        cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
      }
      // MUST match utf8::codepoint_width — mismatch shifts columns and bleeds into input
      width = utf8::codepoint_width(cp);
    }
    if (x + width > cols_) break;  // clip wide glyph at edge
    Cell c;
    c.ch = text.substr(i, j - i);
    c.style = s;
    c.width = width;
    put_cell(row, x, c);
    if (width == 2 && x + 1 < cols_) {
      Cell pad;
      pad.ch = " ";
      pad.width = -1;
      pad.style = s;
      put_cell(row, x + 1, pad);
    }
    x += width;
    i = j;
  }
}

static const char* ansi_fg(Color c) {
  switch (c) {
    case Color::Black: return "\x1b[30m";
    case Color::Red: return "\x1b[31m";
    case Color::Green: return "\x1b[32m";
    case Color::Yellow: return "\x1b[33m";
    case Color::Blue: return "\x1b[34m";
    case Color::Magenta: return "\x1b[35m";
    case Color::Cyan: return "\x1b[36m";
    case Color::White: return "\x1b[37m";
    case Color::BrightBlack: return "\x1b[90m";
    case Color::BrightRed: return "\x1b[91m";
    case Color::BrightGreen: return "\x1b[92m";
    case Color::BrightYellow: return "\x1b[93m";
    case Color::BrightBlue: return "\x1b[94m";
    case Color::BrightMagenta: return "\x1b[95m";
    case Color::BrightCyan: return "\x1b[96m";
    case Color::BrightWhite: return "\x1b[97m";
    case Color::Dim: return "\x1b[2m";
    case Color::Orange: return "\x1b[38;5;180m";   // soft peach
    case Color::SoftGray: return "\x1b[38;5;245m";  // muted gray
    default: return "\x1b[39m";
  }
}

static const char* ansi_bg(Color c) {
  switch (c) {
    case Color::Black: return "\x1b[40m";
    case Color::Red: return "\x1b[41m";
    case Color::Green: return "\x1b[42m";
    case Color::Yellow: return "\x1b[43m";
    case Color::Blue: return "\x1b[44m";
    case Color::Magenta: return "\x1b[45m";
    case Color::Cyan: return "\x1b[46m";
    case Color::White: return "\x1b[47m";
    case Color::BrightBlack: return "\x1b[100m";
    case Color::BrightBlue: return "\x1b[104m";
    case Color::BrightCyan: return "\x1b[106m";
    case Color::BrightWhite: return "\x1b[107m";
    default: return "";
  }
}

static void norm_rc(int& r0, int& c0, int& r1, int& c1) {
  if (r0 > r1 || (r0 == r1 && c0 > c1)) {
    std::swap(r0, r1);
    std::swap(c0, c1);
  }
}

void Screen::highlight_selection(int r0, int c0, int r1, int c1) {
  if (rows_ <= 0 || cols_ <= 0) return;
  norm_rc(r0, c0, r1, c1);
  r0 = std::max(0, std::min(r0, rows_ - 1));
  r1 = std::max(0, std::min(r1, rows_ - 1));
  c0 = std::max(0, std::min(c0, cols_ - 1));
  c1 = std::max(0, std::min(c1, cols_ - 1));
  for (int r = r0; r <= r1; ++r) {
    int a = (r == r0) ? c0 : 0;
    int b = (r == r1) ? c1 : cols_ - 1;
    for (int c = a; c <= b; ++c) {
      size_t idx = static_cast<size_t>(r * cols_ + c);
      Cell& cell = cur_[idx];
      if (cell.width < 0) continue;
      cell.style.fg = Color::Black;
      cell.style.bg = Color::Cyan;
      cell.style.dim = false;
      cell.style.bold = false;
    }
  }
  dirty_ = true;
}

std::string Screen::selection_text(int r0, int c0, int r1, int c1) const {
  if (rows_ <= 0 || cols_ <= 0 || cur_.empty()) return {};
  norm_rc(r0, c0, r1, c1);
  r0 = std::max(0, std::min(r0, rows_ - 1));
  r1 = std::max(0, std::min(r1, rows_ - 1));
  c0 = std::max(0, std::min(c0, cols_ - 1));
  c1 = std::max(0, std::min(c1, cols_ - 1));
  std::string out;
  for (int r = r0; r <= r1; ++r) {
    if (r > r0) out.push_back('\n');
    int a = (r == r0) ? c0 : 0;
    int b = (r == r1) ? c1 : cols_ - 1;
    // trim trailing spaces on each line
    std::string line;
    for (int c = a; c <= b; ++c) {
      size_t idx = static_cast<size_t>(r * cols_ + c);
      const Cell& cell = cur_[idx];
      if (cell.width < 0) continue;
      line += cell.ch.empty() ? " " : cell.ch;
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
    out += line;
  }
  return out;
}

void Screen::force_full_redraw() { full_ = true; dirty_ = true; }

void Screen::mark_dirty() { dirty_ = true; }

void Screen::present(int caret_row, int caret_col, bool show_caret) {
  if (!dirty_ && !full_) {
    // Still allow caret-only updates without a full paint.
    if (caret_row >= 0 && caret_col >= 0) {
      char buf[48];
      if (show_caret)
        std::snprintf(buf, sizeof(buf), "\x1b[%d;%dH\x1b[?25h", caret_row + 1, caret_col + 1);
      else
        std::snprintf(buf, sizeof(buf), "\x1b[%d;%dH\x1b[?25l", caret_row + 1, caret_col + 1);
      console_write_utf8(buf);
    }
    return;
  }
  std::string out;
  out.reserve(static_cast<size_t>(rows_ * cols_ * 4));
  // Synchronized update (Windows Terminal / ConPTY): paint atomically → less flicker.
  out += "\x1b[?2026h";
  out += "\x1b[?25l";
  if (full_) {
    out += "\x1b[H\x1b[J";
  }
  for (int r = 0; r < rows_; ++r) {
    for (int c = 0; c < cols_;) {
      size_t idx = static_cast<size_t>(r * cols_ + c);
      const Cell& a = cur_[idx];
      if (a.width < 0) {
        ++c;
        continue;
      }
      int step = a.width > 0 ? a.width : 1;
      const Cell& b = prev_[idx];
      bool cell_dirty = full_ || a.ch != b.ch || a.style.fg != b.style.fg || a.style.bg != b.style.bg ||
                        a.style.bold != b.style.bold || a.style.dim != b.style.dim ||
                        a.width != b.width;
      if (cell_dirty) {
        char pos[24];
        snprintf(pos, sizeof(pos), "\x1b[%d;%dH", r + 1, c + 1);
        out += pos;
        out += "\x1b[0m";
        if (a.style.dim) out += "\x1b[2m";
        if (a.style.bold) out += "\x1b[1m";
        out += ansi_fg(a.style.fg);
        out += ansi_bg(a.style.bg);
        if (a.ch.empty()) {
          out += ' ';
        } else {
          // Reject corrupt UTF-8 in cells (heap/UI damage → UCRT AV on console write)
          out += utf8::ensure_valid(a.ch);
        }
        out += "\x1b[0m";
      }
      c += step;
    }
  }
  prev_ = cur_;
  full_ = false;
  dirty_ = false;
  if (caret_row >= 0 && caret_col >= 0) {
    char pos[48];
    std::snprintf(pos, sizeof(pos), "\x1b[%d;%dH%s", caret_row + 1, caret_col + 1,
                  show_caret ? "\x1b[?25h" : "\x1b[?25l");
    out += pos;
  }
  out += "\x1b[?2026l";
  if (!out.empty()) console_write_utf8(out);
}

std::vector<Cell> Screen::snapshot() const { return cur_; }

void Screen::restore(const std::vector<Cell>& snap, int rows, int cols) {
  rows_ = rows;
  cols_ = cols;
  cur_ = snap;
  if (cur_.size() != static_cast<size_t>(rows_ * cols_)) {
    cur_.assign(static_cast<size_t>(rows_ * cols_), Cell{});
  }
  full_ = true;
}

// ——— Terminal ———

bool Terminal::init() {
#ifdef TERMCLERK_WINDOWS
  hin_ = GetStdHandle(STD_INPUT_HANDLE);
  hout_ = GetStdHandle(STD_OUTPUT_HANDLE);
  if (hin_ == INVALID_HANDLE_VALUE || hout_ == INVALID_HANDLE_VALUE) return false;
  GetConsoleMode((HANDLE)hin_, &old_in_mode_);
  GetConsoleMode((HANDLE)hout_, &old_out_mode_);

  DWORD outm = old_out_mode_;
  outm |= ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT;
  // Critical: EOL wrap shifts the next put onto the following line → prompt appears on the right
  outm &= ~static_cast<DWORD>(ENABLE_WRAP_AT_EOL_OUTPUT);
  SetConsoleMode((HANDLE)hout_, outm);

  // Raw input: mouse + window; no QuickEdit (selection fights TUI). No PROCESSED so Ctrl+V reaches us.
  DWORD inm = ENABLE_EXTENDED_FLAGS;
  inm |= ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT;
  // intentionally NO ENABLE_LINE_INPUT / ENABLE_ECHO_INPUT / ENABLE_QUICK_EDIT_MODE / ENABLE_PROCESSED_INPUT
  SetConsoleMode((HANDLE)hin_, inm);

  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);

  // Keep screen buffer size == visible window (avoids ConPTY/Cursor size skew)
  {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo((HANDLE)hout_, &info)) {
      SHORT w = static_cast<SHORT>(info.srWindow.Right - info.srWindow.Left + 1);
      SHORT h = static_cast<SHORT>(info.srWindow.Bottom - info.srWindow.Top + 1);
      if (w > 1) --w;  // leave 1 col margin: last-column write still wraps on some hosts
      if (w < 20) w = 20;
      if (h < 5) h = 5;
      COORD buf{w, h};
      SMALL_RECT win{0, 0, static_cast<SHORT>(w - 1), static_cast<SHORT>(h - 1)};
      // Order matters on Windows: shrink window first if needed, then buffer, then window
      SetConsoleWindowInfo((HANDLE)hout_, TRUE, &win);
      SetConsoleScreenBufferSize((HANDLE)hout_, buf);
      SetConsoleWindowInfo((HANDLE)hout_, TRUE, &win);
    }
  }

  enable_mouse(true);
  write_raw("\x1b[?25l");  // hide until first frame places caret
#endif
  ready_ = true;
  return true;
}

void Terminal::shutdown() {
  if (!ready_) return;
  enable_mouse(false);
  write_raw("\x1b[0m\x1b[?25h\x1b[2J\x1b[H");
#ifdef TERMCLERK_WINDOWS
  SetConsoleMode((HANDLE)hin_, old_in_mode_);
  SetConsoleMode((HANDLE)hout_, old_out_mode_);
#endif
  ready_ = false;
}

void Terminal::size(int& rows, int& cols) {
#ifdef TERMCLERK_WINDOWS
  CONSOLE_SCREEN_BUFFER_INFO info{};
  if (GetConsoleScreenBufferInfo((HANDLE)hout_, &info)) {
    cols = info.srWindow.Right - info.srWindow.Left + 1;
    rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    // Never draw into the last column — hosts wrap there even with wrap disabled
    if (cols > 2) --cols;
    if (cols < 20) cols = 20;
    if (rows < 5) rows = 5;
    return;
  }
#endif
  rows = 24;
  cols = 80;
}

void Terminal::write_raw(const std::string& s) { console_write_utf8(s); }

void Terminal::enable_mouse(bool on) {
#ifdef TERMCLERK_WINDOWS
  mouse_ = on;
#endif
  if (on)
    write_raw("\x1b[?1000h\x1b[?1003h\x1b[?1006h");
  else
    write_raw("\x1b[?1000l\x1b[?1003l\x1b[?1006l");
}

void Terminal::set_title(const std::string& title) { write_raw("\x1b]0;" + title + "\x07"); }

void Terminal::show_cursor(bool on) {
  int v = on ? 1 : 0;
  if (cursor_shown_ == v) return;
  cursor_shown_ = v;
  write_raw(on ? "\x1b[?25h" : "\x1b[?25l");
}

void Terminal::set_cursor_pos(int row, int col) {
  char buf[32];
  snprintf(buf, sizeof(buf), "\x1b[%d;%dH", row + 1, col + 1);
  write_raw(buf);
}

void Terminal::set_ime_pos(int row, int col) {
  // Console IME generally follows the hardware cursor; keep caret in sync.
  set_cursor_pos(row, col);
}

bool Terminal::poll(Event& ev, int timeout_ms) {
  ev = Event{};
#ifdef TERMCLERK_WINDOWS
  HANDLE hin = (HANDLE)hin_;
  DWORD wait = WaitForSingleObject(hin, timeout_ms < 0 ? 16 : (DWORD)timeout_ms);
  if (wait != WAIT_OBJECT_0) return false;

  INPUT_RECORD rec{};
  DWORD n = 0;
  if (!ReadConsoleInputW(hin, &rec, 1, &n) || n == 0) return false;

  if (rec.EventType == WINDOW_BUFFER_SIZE_EVENT) {
    ev.kind = EventKind::Resize;
    return true;
  }
  if (rec.EventType == MOUSE_EVENT) {
    auto& m = rec.Event.MouseEvent;
    static bool left_down = false;
    bool left = (m.dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED) != 0;
    bool right = (m.dwButtonState & RIGHTMOST_BUTTON_PRESSED) != 0;
    bool mid = (m.dwButtonState & FROM_LEFT_2ND_BUTTON_PRESSED) != 0;

    if (m.dwEventFlags == MOUSE_WHEELED) {
      ev.kind = EventKind::MouseWheel;
      short delta = HIWORD(m.dwButtonState);
      // Windows: positive delta = wheel up → older history (increase scroll-from-bottom)
      ev.mouse_dy = delta > 0 ? 3 : -3;
      return true;
    }

    ev.mouse_x = m.dwMousePosition.X;
    ev.mouse_y = m.dwMousePosition.Y;
    ev.mouse_down = left;
    ev.mouse_double = (m.dwEventFlags == DOUBLE_CLICK);

    // Right-click / middle-click → paste (or copy-if handled by REPL when selection)
    if (m.dwEventFlags == 0 && (right || mid) && !left) {
      auto clip = read_clipboard_utf8();
      if (!clip.empty()) {
        ev.kind = EventKind::Paste;
        ev.text = std::move(clip);
        return true;
      }
      return false;
    }

    if (m.dwEventFlags == MOUSE_MOVED) {
      if (left) {
        ev.kind = EventKind::MouseDrag;
        left_down = true;
        return true;
      }
      return false;
    }

    if (m.dwEventFlags == 0 || m.dwEventFlags == DOUBLE_CLICK) {
      if (left && !left_down) {
        left_down = true;
        ev.kind = EventKind::MouseDown;
        // keep MouseClick alias for splash dismiss etc.
        return true;
      }
      if (!left && left_down) {
        left_down = false;
        ev.kind = EventKind::MouseUp;
        return true;
      }
      if (left && m.dwEventFlags == DOUBLE_CLICK) {
        ev.kind = EventKind::MouseDown;
        ev.mouse_double = true;
        left_down = true;
        return true;
      }
    }
    return false;
  }
  if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown) {
    auto& k = rec.Event.KeyEvent;
    ev.kind = EventKind::Key;
    WORD vk = k.wVirtualKeyCode;
    bool ctrl = (k.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
    bool shift = (k.dwControlKeyState & SHIFT_PRESSED) != 0;

    if (ctrl && (vk == 'C' || vk == 'c')) {
      if (shift) {
        ev.key = Key::CopyLast;
        return true;
      }
      ev.key = Key::CtrlC;
      return true;
    }
    // Ctrl+Insert → copy (Windows classic; does not conflict with stop)
    if (ctrl && vk == VK_INSERT) {
      ev.key = Key::CopyLast;
      return true;
    }
    if (ctrl && (vk == 'D' || vk == 'd')) {
      ev.key = Key::CtrlD;
      return true;
    }
    // Ctrl+V / Ctrl+Shift+V / Shift+Insert → paste
    if ((ctrl && (vk == 'V' || vk == 'v')) || (shift && vk == VK_INSERT)) {
      auto clip = read_clipboard_utf8();
      if (!clip.empty()) {
        ev.kind = EventKind::Paste;
        ev.text = std::move(clip);
        return true;
      }
      return false;
    }

    switch (vk) {
      case VK_RETURN:
        // Ctrl/Shift+Enter → soft newline in the composer; plain Enter submits
        ev.key = (ctrl || shift) ? Key::Newline : Key::Enter;
        return true;
      case VK_ESCAPE: ev.key = Key::Esc; return true;
      case VK_BACK: ev.key = Key::Backspace; return true;
      case VK_DELETE: ev.key = Key::Delete; return true;
      case VK_TAB: ev.key = Key::Tab; return true;
      case VK_UP: ev.key = Key::Up; return true;
      case VK_DOWN: ev.key = Key::Down; return true;
      case VK_LEFT: ev.key = Key::Left; return true;
      case VK_RIGHT: ev.key = Key::Right; return true;
      case VK_HOME: ev.key = Key::Home; return true;
      case VK_END: ev.key = Key::End; return true;
      case VK_PRIOR: ev.key = Key::PageUp; return true;
      case VK_NEXT: ev.key = Key::PageDown; return true;
      default: break;
    }

    wchar_t wc = k.uChar.UnicodeChar;
    if (wc == 0) return false;
    if (wc < 32 && wc != 9) return false;
    // UTF-16 → UTF-8
    char buf[8]{};
    int len = WideCharToMultiByte(CP_UTF8, 0, &wc, 1, buf, sizeof(buf), nullptr, nullptr);
    if (len <= 0) return false;
    ev.key = Key::Char;
    ev.text.assign(buf, len);
    return true;
  }
  return false;
#else
  (void)timeout_ms;
  return false;
#endif
}

// ——— InputBuffer ———

void InputBuffer::insert_utf8(const std::string& s) {
  // Normalize newlines so paste / soft-enter share one representation
  std::string norm;
  norm.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r') {
      if (i + 1 < s.size() && s[i + 1] == '\n') continue;
      norm.push_back('\n');
    } else {
      norm.push_back(s[i]);
    }
  }
  text.insert(caret, norm);
  caret += norm.size();
}

void InputBuffer::backspace() {
  if (caret == 0) return;
  size_t p = utf8::prev_cp(text, caret);
  text.erase(p, caret - p);
  caret = p;
}

void InputBuffer::del_forward() {
  if (caret >= text.size()) return;
  size_t n = utf8::next_cp(text, caret);
  text.erase(caret, n - caret);
}

void InputBuffer::move_left() {
  if (caret == 0) return;
  caret = utf8::prev_cp(text, caret);
}

void InputBuffer::move_right() {
  if (caret >= text.size()) return;
  caret = utf8::next_cp(text, caret);
}

void InputBuffer::move_home() { caret = 0; }
void InputBuffer::move_end() { caret = text.size(); }

std::vector<std::string> InputBuffer::wrapped(int width, int& caret_row, int& caret_col) const {
  if (width < 4) width = 4;
  std::vector<std::string> lines;
  std::string cur;
  int cur_w = 0;
  caret_row = 0;
  caret_col = 0;
  size_t i = 0;
  int row = 0, col = 0;
  auto flush = [&]() {
    lines.push_back(cur);
    cur.clear();
    cur_w = 0;
  };
  while (i <= text.size()) {
    if (i == caret) {
      caret_row = row;
      caret_col = col;
    }
    if (i == text.size()) break;
    if (text[i] == '\n') {
      flush();
      ++row;
      col = 0;
      ++i;
      continue;
    }
    size_t j = utf8::next_cp(text, i);
    int cw = (int)utf8::display_width(std::string_view(text.data() + i, j - i));
    if (cur_w + cw > width && !cur.empty()) {
      flush();
      ++row;
      col = 0;
    }
    cur.append(text.substr(i, j - i));
    cur_w += cw;
    col += cw;
    i = j;
  }
  if (i == caret) {
    caret_row = row;
    caret_col = col;
  }
  lines.push_back(cur);
  return lines;
}

}  // namespace termclerk::tui
