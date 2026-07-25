#pragma once
#include <filesystem>
#include <string>

namespace termclerk::paths {

std::filesystem::path home_dir();
/** Global app data (config.json, presets). Windows: %APPDATA%/termclerk */
std::filesystem::path config_dir();
/** Project-local data root: <workspace>/.TermClerk */
std::filesystem::path project_dir();
/** Chats / logs / skills / graphs — project-local under .TermClerk */
std::filesystem::path chats_dir();
std::filesystem::path logs_dir();
std::filesystem::path skills_dir();
std::filesystem::path graphs_dir();
std::filesystem::path workspace();  // cwd at startup
void set_workspace(const std::filesystem::path& p);
void ensure_dirs();

std::string to_utf8(const std::filesystem::path& p);
std::filesystem::path from_utf8(const std::string& s);

// Normalize and check if path is under workspace.
bool is_under_workspace(const std::filesystem::path& p);
std::filesystem::path resolve_path(const std::string& user_path);

}  // namespace termclerk::paths
