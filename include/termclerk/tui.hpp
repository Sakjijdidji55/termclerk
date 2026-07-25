#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace termclerk::tui {

enum class Color : uint8_t {
  Default = 0,
  Black,
  Red,
  Green,
  Yellow,
  Blue,
  Magenta,
  Cyan,
  White,
  BrightBlack,
  BrightRed,
  BrightGreen,
  BrightYellow,
  BrightBlue,
  BrightMagenta,
  BrightCyan,
  BrightWhite,
  Dim,
  /** Soft peach/orange (256-color 180) — tool accents, not neon */
  Orange,
  /** Mid gray (256-color 245) — muted UI chrome */
  SoftGray,
};

struct Style {
  Color fg = Color::Default;
  Color bg = Color::Default;
  bool bold = false;
  bool dim = false;
  bool underline = false;
};

struct Cell {
  std::string ch = " ";
  Style style;
  int width = 1;  // -1 = wide-glyph continuation
};

enum class Key : uint16_t {
  None = 0,
  Char,  // utf8 in Event::text
  Enter,
  Newline,  // Ctrl+Enter / Shift+Enter — insert '\n' in input
  Esc,
  Backspace,
  Delete,
  Tab,
  Up,
  Down,
  Left,
  Right,
  Home,
  End,
  PageUp,
  PageDown,
  CtrlC,
  CtrlD,
  CopyLast,  // Ctrl+Shift+C — copy last assistant reply
};

enum class EventKind {
  None,
  Key,
  MouseWheel,
  MouseClick,  // legacy left press
  MouseDown,
  MouseDrag,
  MouseUp,
  Resize,
  Paste
};

struct Event {
  EventKind kind = EventKind::None;
  Key key = Key::None;
  std::string text;  // UTF-8 for Key::Char / Paste
  int mouse_dy = 0;
  int mouse_x = 0;
  int mouse_y = 0;
  bool mouse_down = false;
  bool mouse_double = false;
};

class Screen {
 public:
  void resize(int rows, int cols);
  int rows() const { return rows_; }
  int cols() const { return cols_; }

  void clear(Style s = {});
  void fill_row(int row, Style s = {});
  void put(int row, int col, const std::string& text, Style s = {});
  void put_cell(int row, int col, Cell c);
  /** Differential present. Optional caret is applied in the same write (less flicker). */
  void present(int caret_row = -1, int caret_col = -1, bool show_caret = false);
  void force_full_redraw();
  void mark_dirty();
  bool is_dirty() const { return dirty_ || full_; }

  /** Invert styles for an inclusive row-major text selection (for mouse select). */
  void highlight_selection(int r0, int c0, int r1, int c1);
  /** Extract UTF-8 text from inclusive selection; newlines between rows. */
  std::string selection_text(int r0, int c0, int r1, int c1) const;

  std::vector<Cell> snapshot() const;
  void restore(const std::vector<Cell>& snap, int rows, int cols);

 private:
  int rows_ = 0, cols_ = 0;
  std::vector<Cell> cur_;
  std::vector<Cell> prev_;
  bool full_ = true;
  bool dirty_ = true;
};

class Terminal {
 public:
  bool init();
  void shutdown();
  void size(int& rows, int& cols);
  // Poll one event; timeout_ms=0 non-blocking, -1 block briefly (~16ms loop)
  bool poll(Event& ev, int timeout_ms = 16);
  void write_raw(const std::string& s);
  void enable_mouse(bool on);
  void set_title(const std::string& title);
  // Place IME candidate window near caret (console cell coords, 0-based)
  void set_ime_pos(int row, int col);
  void show_cursor(bool on);
  void set_cursor_pos(int row, int col);

 private:
  bool ready_ = false;
  int cursor_shown_ = -1;  // -1 unknown, 0 hidden, 1 shown
#ifdef TERMCLERK_WINDOWS
  void* hin_ = nullptr;
  void* hout_ = nullptr;
  unsigned long old_in_mode_ = 0;
  unsigned long old_out_mode_ = 0;
  bool mouse_ = false;
#endif
};

struct MdSpan {
  Style style;
  std::string text;
};

struct MdLine {
  std::string text;  // legacy single-span
  Style style;
  std::vector<MdSpan> spans;  // if non-empty, preferred over text/style
};
std::vector<MdLine> render_markdown_chunk(const std::string& md, int width);

struct OverlayFrame {
  std::string title;
  std::string chat_id;
  std::vector<std::string> lines;
  int selected = 0;
  std::string input;
  bool input_mode = false;
  std::string footer = "Enter select · Esc close · ↑↓ move";
  int list_scroll = 0;  // first visible line index
};

void draw_box(Screen& scr, int r0, int c0, int h, int w, Style border);
// Returns true if overlay drawn. If caret_row/col non-null, fills recommended caret position.
bool draw_overlay(Screen& scr, const OverlayFrame& ov, int* caret_row = nullptr,
                  int* caret_col = nullptr);

/** Parse color name from settings (cyan, bright_cyan, …). Unknown → fallback. */
Color color_from_name(const std::string& name, Color fallback = Color::Cyan);

/** Mascot height in rows (ears + face + paws). */
inline constexpr int kMascotRows = 3;
inline constexpr int kMascotCols = 7;
/** Extra columns for meow bubble to the left of the cat. */
inline constexpr int kMascotBubble = 4;
/** Draw walking/marching chibi at (row,col). mirror_x walks leftward frames. */
void draw_mascot_walk(Screen& scr, int row, int col, int anim_frame, Style style,
                      bool mirror_x = false);
/** Header cat: always animates; when running — meow + color pulse. */
void draw_mascot_header(Screen& scr, int row, int col, int anim_frame, bool running);

// Brand chrome: activity strip + TermClerk box + meta. Returns first transcript row.
int draw_brand_header(Screen& scr, int anim_frame, bool running, const std::string& chat_id,
                      const std::string& model, const std::string& status,
                      const std::string& tool_anim);
/** Lightweight header tick (activity strip + running spinner only) — for anim-only frames. */
void draw_brand_header_anim(Screen& scr, int anim_frame, bool running, const std::string& status,
                            const std::string& tool_anim);
/** Composer separator row with live spinner (must tick on anim-only frames too). */
void draw_status_separator(Screen& scr, int sep_row, int anim_frame, bool running,
                           const std::string& status, const std::string& tool_anim);
// Full-screen adaptive splash (entrance animation + boot status).
void draw_splash_page(Screen& scr, int anim_frame, int elapsed_ms,
                      const std::string& load_status = {}, int load_pct = -1);
/** Short farewell screen after persist (elapsed_ms drives retract). */
void draw_exit_page(Screen& scr, int anim_frame, int elapsed_ms, const std::string& status = {});

// Multiline input model with UTF-8 caret
struct InputBuffer {
  std::string text;
  size_t caret = 0;  // byte index

  void insert_utf8(const std::string& s);
  void backspace();
  void del_forward();
  void move_left();
  void move_right();
  void move_home();
  void move_end();
  // Wrap into display rows for width; returns lines and caret (row,col) relative
  std::vector<std::string> wrapped(int width, int& caret_row, int& caret_col) const;
};

}  // namespace termclerk::tui
