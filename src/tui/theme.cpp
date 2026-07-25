#include "termclerk/tui.hpp"

#include <cctype>
#include <string>

namespace termclerk::tui {

Color color_from_name(const std::string& name, Color fallback) {
  std::string n;
  n.reserve(name.size());
  for (char c : name) {
    if (c == '-' || c == ' ')
      n.push_back('_');
    else
      n.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  if (n == "black") return Color::Black;
  if (n == "red") return Color::Red;
  if (n == "green") return Color::Green;
  if (n == "yellow") return Color::Yellow;
  if (n == "blue") return Color::Blue;
  if (n == "magenta") return Color::Magenta;
  if (n == "cyan") return Color::Cyan;
  if (n == "white") return Color::White;
  if (n == "bright_black" || n == "gray" || n == "grey") return Color::BrightBlack;
  if (n == "bright_red") return Color::BrightRed;
  if (n == "bright_green") return Color::BrightGreen;
  if (n == "bright_yellow") return Color::BrightYellow;
  if (n == "bright_blue") return Color::BrightBlue;
  if (n == "bright_magenta") return Color::BrightMagenta;
  if (n == "bright_cyan") return Color::BrightCyan;
  if (n == "bright_white") return Color::BrightWhite;
  if (n == "orange" || n == "soft_orange" || n == "peach") return Color::Orange;
  if (n == "soft_gray" || n == "soft_grey") return Color::SoftGray;
  if (n == "dim") return Color::Dim;
  if (n == "default") return Color::Default;
  return fallback;
}

}  // namespace termclerk::tui
