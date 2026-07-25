#include "termclerk/skills.hpp"

#include "termclerk/log.hpp"
#include "termclerk/paths.hpp"

#include <fstream>
#include <sstream>

namespace termclerk {

SkillLoader* g_skill_loader = nullptr;

void SkillLoader::reload() {
  skills_.clear();
  std::error_code ec;
  auto load_dir = [&](const std::filesystem::path& dir) {
    if (!std::filesystem::exists(dir, ec)) return;
    for (auto& e : std::filesystem::directory_iterator(dir, ec)) {
      if (!e.is_regular_file()) continue;
      if (e.path().extension() != ".md") continue;
      Skill s;
      s.name = e.path().stem().string();
      s.path = paths::to_utf8(e.path());
      std::ifstream in(e.path());
      std::stringstream ss;
      ss << in.rdbuf();
      s.body = ss.str();
      auto nl = s.body.find('\n');
      s.description = nl == std::string::npos ? s.body : s.body.substr(0, nl);
      skills_.push_back(std::move(s));
    }
  };
  load_dir(paths::skills_dir());
  load_dir(paths::workspace() / "skills");
  Logger::instance().info("loaded " + std::to_string(skills_.size()) + " skills");
}

std::string SkillLoader::system_block() const {
  if (skills_.empty()) return "";
  std::ostringstream o;
  o << "\n## Skills\n";
  for (auto& s : skills_) {
    o << "### " << s.name << "\n" << s.body << "\n\n";
  }
  return o.str();
}

bool SkillLoader::install_from_text(const std::string& name, const std::string& body) {
  paths::ensure_dirs();
  auto p = paths::skills_dir() / (name + ".md");
  std::ofstream out(p);
  if (!out) return false;
  out << body;
  return true;
}

bool SkillLoader::install_from_file(const std::string& src_path) {
  auto src = paths::resolve_path(src_path);
  std::ifstream in(src);
  if (!in) return false;
  std::stringstream ss;
  ss << in.rdbuf();
  return install_from_text(src.stem().string(), ss.str());
}

}  // namespace termclerk
