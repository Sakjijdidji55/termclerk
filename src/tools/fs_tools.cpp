#include "termclerk/config.hpp"
#include "termclerk/paths.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>

namespace termclerk {

namespace {

std::string write_too_large_msg(size_t got, int maxb) {
  return "ERROR: content is " + std::to_string(got) + " bytes; max per write is " +
         std::to_string(maxb) +
         ". Split into multiple write calls: first call overwrites (append=false), "
         "then call write again with append=true for each next chunk. "
         "Never put an entire large file in one write.";
}

std::string do_write_one(ToolRegistry& reg, const std::string& path, const std::string& content,
                         bool append) {
  int maxb = Config::instance().write_max_bytes;
  if (maxb < 1024) maxb = 1024;
  if ((int)content.size() > maxb) return write_too_large_msg(content.size(), maxb);
  if (!approve_path_action(path, "write", reg.approve())) return "permission denied";
  auto p = paths::resolve_path(path);
  std::error_code ec;
  std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream out(p, append ? std::ios::app | std::ios::binary : std::ios::binary);
  if (!out) return "cannot write: " + paths::to_utf8(p);
  out << content;
  if (!out.good()) return "write failed (disk/IO): " + paths::to_utf8(p);
  out.close();
  std::string mode = append ? "appended" : "wrote";
  return mode + " " + std::to_string(content.size()) + " bytes → " + paths::to_utf8(p) +
         (append ? " (append)" : " (overwrite)") +
         ". If more content remains, call write again with append=true.";
}

/** Parse "10-50", "10 - 50", "10–50", or a single "12". Returns false if invalid. */
bool parse_line_range_str(std::string range, int& start, int& end) {
  // Normalize dashes / spaces
  for (char& c : range) {
    if (c == '\t') c = ' ';
    // en/em dash often appear as UTF-8; handle ASCII hyphen and unicode later via find
  }
  // Strip spaces
  std::string s;
  s.reserve(range.size());
  for (unsigned char c : range) {
    if (!std::isspace(c)) s.push_back(static_cast<char>(c));
  }
  if (s.empty()) return false;

  // Replace common unicode dashes (UTF-8) with '-'
  auto replace_utf8 = [](std::string& str, const char* from) {
    size_t pos = 0;
    size_t fl = std::char_traits<char>::length(from);
    while ((pos = str.find(from, pos)) != std::string::npos) {
      str.replace(pos, fl, "-");
      pos += 1;
    }
  };
  replace_utf8(s, "\xE2\x80\x93");  // –
  replace_utf8(s, "\xE2\x80\x94");  // —
  replace_utf8(s, "\xEF\xBC\x8D");  // －

  auto dash = s.find('-');
  try {
    if (dash == std::string::npos) {
      start = end = std::stoi(s);
    } else {
      start = std::stoi(s.substr(0, dash));
      end = std::stoi(s.substr(dash + 1));
    }
  } catch (...) {
    return false;
  }
  if (start < 1) start = 1;
  if (end < start) std::swap(start, end);
  return true;
}

/** Extract 1-based inclusive line range from tool args. */
bool extract_line_range(const nlohmann::json& args, int& start, int& end) {
  start = 1;
  end = 100000000;
  if (args.contains("lines")) {
    auto& L = args["lines"];
    if (L.is_string()) {
      if (!parse_line_range_str(L.get<std::string>(), start, end)) return false;
      return true;
    }
    if (L.is_number_integer()) {
      start = end = L.get<int>();
      if (start < 1) start = 1;
      return true;
    }
  }
  // Alternatives: start/end or start_line/end_line
  auto get_int = [&](const char* k, int def) -> int {
    if (!args.contains(k)) return def;
    auto& v = args[k];
    if (v.is_number_integer()) return v.get<int>();
    if (v.is_string()) {
      try {
        return std::stoi(v.get<std::string>());
      } catch (...) {
      }
    }
    return def;
  };
  if (args.contains("start") || args.contains("end") || args.contains("start_line") ||
      args.contains("end_line")) {
    start = get_int("start", get_int("start_line", 1));
    end = get_int("end", get_int("end_line", 100000000));
    if (start < 1) start = 1;
    if (end < start) std::swap(start, end);
    return true;
  }
  return false;  // no range requested
}

std::string number_lines_slice(const std::string& content, int start, int end, bool truncate_all) {
  std::istringstream is(content);
  std::string line, out;
  int n = 0;
  while (std::getline(is, line)) {
    ++n;
    if (n < start) continue;
    if (n > end) break;
    out += std::to_string(n) + "|" + line + "\n";
  }
  if (out.empty()) return "(empty range)";
  if (truncate_all)
    return utf8::truncate_safe(out, Config::instance().tool_result_max_bytes);
  return out;
}

std::string read_file_numbered(ToolRegistry& reg, const std::string& path,
                               const nlohmann::json& range_args) {
  if (!approve_path_action(path, "read", reg.approve())) return "permission denied";
  auto p = paths::resolve_path(path);
  std::ifstream in(p, std::ios::binary);
  if (!in) return "cannot open: " + paths::to_utf8(p);
  std::stringstream ss;
  ss << in.rdbuf();
  std::string content = utf8::ensure_valid(ss.str());
  int start = 1, end = 100000000;
  bool has = extract_line_range(range_args, start, end);
  if (has) return number_lines_slice(content, start, end, /*truncate_all=*/true);
  return number_lines_slice(content, 1, 100000000, /*truncate_all=*/true);
}

}  // namespace

void register_fs_tools(ToolRegistry& reg) {
  reg.add({"read",
           "Read a text file with numbered lines (N|text). "
           "Prefer lines='START-END' (1-based inclusive), e.g. lines=\"10-50\". "
           "Also accepts a single line number, or start/end / start_line/end_line integers.",
           {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}}},
              {"lines",
               {{"description",
                 "Line range: \"10-50\" or \"10 - 50\" or a single line number"},
                {"oneOf",
                 nlohmann::json::array({{{"type", "string"}}, {{"type", "integer"}}})}}},
              {"start", {{"type", "integer"}, {"description", "alias start line"}}},
              {"end", {{"type", "integer"}, {"description", "alias end line"}}},
              {"start_line", {{"type", "integer"}}},
              {"end_line", {{"type", "integer"}}}}},
            {"required", {"path"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             try {
               std::string path = args.at("path").get<std::string>();
               return read_file_numbered(reg, path, args);
             } catch (const std::exception& e) {
               return std::string("read error: ") + e.what();
             }
           }});

  const int wmax = Config::instance().write_max_bytes;
  reg.add({"write",
           "Write text to a file. Long content MUST be split: first call overwrites, "
           "later calls use append=true. Soft max ~" +
               std::to_string(wmax > 0 ? wmax : 8000) +
               " bytes per call — oversized content is rejected so you stream chunks. "
               "Paths outside the workspace require user approval.",
           {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}}},
              {"content",
               {{"type", "string"},
                {"description", "Chunk of file text; keep under write_max_bytes"}}},
              {"append",
               {{"type", "boolean"},
                {"description", "false=overwrite (default); true=append next chunk"}}}}},
            {"required", {"path", "content"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             try {
               std::string path = args.at("path").get<std::string>();
               std::string content = args.at("content").get<std::string>();
               bool append = args.value("append", false);
               return do_write_one(reg, path, content, append);
             } catch (const std::exception& e) {
               return std::string("write error: ") + e.what();
             } catch (...) {
               return "write error: unknown";
             }
           }});

  reg.add({"edit",
           "Replace exact old_string with new_string in a file (once). "
           "Paths outside the workspace require user approval.",
           {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}}},
              {"old_string", {{"type", "string"}}},
              {"new_string", {{"type", "string"}}}}},
            {"required", {"path", "old_string", "new_string"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             try {
               std::string path = args.at("path").get<std::string>();
               if (!approve_path_action(path, "edit", reg.approve())) return "permission denied";
               auto p = paths::resolve_path(path);
               std::ifstream in(p, std::ios::binary);
               if (!in) return "cannot open";
               std::stringstream ss;
               ss << in.rdbuf();
               std::string content = ss.str();
               std::string old_s = args.at("old_string").get<std::string>();
               std::string new_s = args.at("new_string").get<std::string>();
               auto pos = content.find(old_s);
               if (pos == std::string::npos) return "old_string not found";
               content.replace(pos, old_s.size(), new_s);
               std::ofstream out(p, std::ios::binary);
               if (!out) return "cannot write after edit";
               out << content;
               return "edited " + paths::to_utf8(p);
             } catch (const std::exception& e) {
               return std::string("edit error: ") + e.what();
             }
           }});

  reg.add({"read_many",
           "Read multiple files. Each item: {path, lines?} with lines as \"START-END\".",
           {{"type", "object"},
            {"properties",
             {{"files",
               {{"type", "array"},
                {"items",
                 {{"type", "object"},
                  {"properties",
                   {{"path", {{"type", "string"}}},
                    {"lines",
                     {{"description", "e.g. \"10-50\""},
                      {"oneOf",
                       nlohmann::json::array(
                           {{{"type", "string"}}, {{"type", "integer"}}})}}},
                    {"start", {{"type", "integer"}}},
                    {"end", {{"type", "integer"}}}}},
                  {"required", {"path"}}}}}}}},
            {"required", {"files"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             std::string out;
             try {
               for (auto& f : args.at("files")) {
                 std::string path = f.at("path").get<std::string>();
                 out += "=== " + path + " ===\n";
                 out += read_file_numbered(reg, path, f);
                 out += "\n";
               }
             } catch (const std::exception& e) {
               out += std::string("read_many error: ") + e.what();
             }
             return out;
           }});

  reg.add({"write_many",
           "Write multiple small files. Each content still limited by write_max_bytes; "
           "for one large file prefer repeated write+append instead. "
           "Paths outside the workspace require user approval.",
           {{"type", "object"},
            {"properties",
             {{"files",
               {{"type", "array"},
                {"items",
                 {{"type", "object"},
                  {"properties",
                   {{"path", {{"type", "string"}}}, {"content", {{"type", "string"}}}}},
                  {"required", {"path", "content"}}}}}}}},
            {"required", {"files"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             std::string out;
             try {
               for (auto& f : args.at("files")) {
                 std::string path = f.at("path").get<std::string>();
                 std::string content = f.at("content").get<std::string>();
                 out += path + ": " + do_write_one(reg, path, content, /*append=*/false) + "\n";
               }
             } catch (const std::exception& e) {
               out += std::string("write_many error: ") + e.what();
             }
             return out;
           }});
}

}  // namespace termclerk
