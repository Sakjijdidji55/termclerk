#pragma once
#include <string>
#include <vector>

namespace termclerk {

struct Skill {
  std::string name;
  std::string description;
  std::string body;  // markdown / instructions
  std::string path;
};

class SkillLoader {
 public:
  void reload();
  const std::vector<Skill>& skills() const { return skills_; }
  std::string system_block() const;  // text injected into system prompt
  bool install_from_text(const std::string& name, const std::string& body);
  bool install_from_file(const std::string& src_path);

 private:
  std::vector<Skill> skills_;
};

}  // namespace termclerk
