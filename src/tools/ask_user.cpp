#include "termclerk/tools.hpp"

#include <cstdio>
#include <iostream>
#include <string>

namespace termclerk {

void register_ask_user(ToolRegistry& reg) {
  reg.add({"ask_user",
           "Ask the user a question via overlay UI. Spec: {prompt, options?: string[]}. "
           "If options provided, user picks one; else free-text.",
           {{"type", "object"},
            {"properties",
             {{"prompt", {{"type", "string"}}},
              {"options", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
            {"required", {"prompt"}}},
           [&reg](const nlohmann::json& args) -> std::string {
             if (!reg.ask_user()) {
               // fallback stdin
               std::string prompt = args.at("prompt").get<std::string>();
               std::fprintf(stderr, "\n[ask_user] %s\n> ", prompt.c_str());
               std::string line;
               std::getline(std::cin, line);
               return line.empty() ? "(no answer)" : line;
             }
             return reg.ask_user()(args);
           }});
}

}  // namespace termclerk
