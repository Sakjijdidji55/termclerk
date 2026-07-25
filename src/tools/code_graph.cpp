#include "termclerk/paths.hpp"
#include "termclerk/tools.hpp"
#include "termclerk/utf8.hpp"

#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>

namespace termclerk {

struct GraphNode {
  std::string path;
  std::vector<std::string> symbols;
  std::vector<std::string> deps;  // other paths
};

struct CodeGraph {
  std::string project_id;
  std::string root;
  std::map<std::string, GraphNode> nodes;
};

static std::map<std::string, CodeGraph> g_graphs;
static std::mutex g_graph_mu;

static std::string hash_id(const std::string& s) {
  // FNV-1a 64 → hex short
  uint64_t h = 14695981039346656037ull;
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ull;
  }
  std::ostringstream o;
  o << std::hex << h;
  return o.str().substr(0, 16);
}

static void scan_file_into(GraphNode& node, const std::filesystem::path& file,
                           const std::filesystem::path& root) {
  std::ifstream in(file);
  if (!in) return;
  std::string line;
  std::regex re_include(R"(^\s*#\s*include\s*[<\"]([^>\"]+)[>\"])");
  std::regex re_import(R"(^\s*import\s+.+from\s+['\"]([^'\"]+)['\"])");
  std::regex re_require(R"(require\(['\"]([^'\"]+)['\"]\))");
  std::regex re_class(R"(^\s*(?:export\s+)?(?:class|struct|interface)\s+(\w+))");
  std::regex re_fn(R"(^\s*(?:export\s+)?(?:async\s+)?function\s+(\w+))");
  std::regex re_cpp_fn(R"(^\s*(?:[\w:<>\*&]+\s+)+(\w+)\s*\([^;]*\)\s*\{?)");
  while (std::getline(in, line)) {
    std::smatch m;
    if (std::regex_search(line, m, re_include) || std::regex_search(line, m, re_import) ||
        std::regex_search(line, m, re_require)) {
      node.deps.push_back(m[1].str());
    }
    if (std::regex_search(line, m, re_class) || std::regex_search(line, m, re_fn)) {
      node.symbols.push_back(m[1].str());
    }
  }
  (void)root;
}

static void hot_update_file(CodeGraph& g, const std::filesystem::path& file) {
  auto rel = paths::to_utf8(std::filesystem::relative(file, g.root));
  GraphNode n;
  n.path = rel;
  scan_file_into(n, file, g.root);
  // Resolve deps to workspace-relative paths when possible
  std::vector<std::string> resolved;
  for (auto& d : n.deps) {
    auto cand = std::filesystem::path(g.root) / d;
    if (std::filesystem::exists(cand)) {
      resolved.push_back(paths::to_utf8(std::filesystem::relative(cand, g.root)));
      continue;
    }
    // basename match among known nodes
    auto base = std::filesystem::path(d).filename().string();
    for (auto& kv : g.nodes) {
      if (std::filesystem::path(kv.first).filename().string() == base) {
        resolved.push_back(kv.first);
        break;
      }
    }
  }
  n.deps = std::move(resolved);
  g.nodes[rel] = std::move(n);
}

void register_code_graph(ToolRegistry& reg) {
  reg.add({"code_tree",
           "Build or refresh a lightweight code dependency graph for a project root. "
           "Uses project_id. Hot-updates single files when path points to a file.",
           {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}, {"description", "project root or file to update"}}},
              {"max_files", {{"type", "integer"}}}}}},
           [](const nlohmann::json& args) -> std::string {
             auto path = paths::resolve_path(args.value("path", "."));
             int maxf = args.value("max_files", 2000);
             std::error_code ec;
             std::filesystem::path root = path;
             if (std::filesystem::is_regular_file(path, ec)) root = path.parent_path();
             root = std::filesystem::weakly_canonical(root, ec);
             std::string pid = hash_id(paths::to_utf8(root));

             std::lock_guard<std::mutex> lock(g_graph_mu);
             auto& g = g_graphs[pid];
             g.project_id = pid;
             g.root = paths::to_utf8(root);

             if (std::filesystem::is_regular_file(path, ec)) {
               hot_update_file(g, path);
               return "hot-updated " + paths::to_utf8(path) + " project_id=" + pid +
                      " nodes=" + std::to_string(g.nodes.size());
             }

             int n = 0;
             for (auto& e : std::filesystem::recursive_directory_iterator(
                      root, std::filesystem::directory_options::skip_permission_denied, ec)) {
               if (!e.is_regular_file()) continue;
               auto ext = e.path().extension().string();
               static const std::set<std::string> ok = {".c",    ".cc", ".cpp", ".cxx", ".h",
                                                       ".hpp",  ".hh", ".py",  ".js",  ".ts",
                                                       ".tsx",  ".jsx", ".go",  ".rs",  ".java"};
               if (!ok.count(ext)) continue;
               auto s = paths::to_utf8(e.path());
               if (s.find("node_modules") != std::string::npos || s.find(".git") != std::string::npos)
                 continue;
               hot_update_file(g, e.path());
               if (++n >= maxf) break;
             }
             // persist
             nlohmann::json j;
             j["project_id"] = pid;
             j["root"] = g.root;
             j["nodes"] = nlohmann::json::object();
             for (auto& kv : g.nodes) {
               j["nodes"][kv.first] = {{"symbols", kv.second.symbols}, {"deps", kv.second.deps}};
             }
             auto outp = paths::graphs_dir() / (pid + ".json");
             std::ofstream out(outp);
             out << j.dump(2);
             return "code graph ready: " + std::to_string(n) + " files, project_id=" + pid +
                    " (use code_lookup)";
           }});

  reg.add({"code_lookup",
           "Query a code graph by symbol or path. Optional root/project_id.",
           {{"type", "object"},
            {"properties",
             {{"query", {{"type", "string"}}},
              {"root", {{"type", "string"}}},
              {"project_id", {{"type", "string"}}}}},
            {"required", {"query"}}},
           [](const nlohmann::json& args) -> std::string {
             std::string q = args.at("query").get<std::string>();
             std::string pid = args.value("project_id", "");
             if (pid.empty() && args.contains("root")) {
               auto root = paths::resolve_path(args["root"].get<std::string>());
               pid = hash_id(paths::to_utf8(std::filesystem::absolute(root)));
             }
             std::lock_guard<std::mutex> lock(g_graph_mu);
             if (pid.empty()) {
               if (g_graphs.empty()) return "no graphs; call code_tree first";
               pid = g_graphs.begin()->first;
             }
             auto it = g_graphs.find(pid);
             if (it == g_graphs.end()) {
               // try load from disk
               auto fp = paths::graphs_dir() / (pid + ".json");
               std::ifstream in(fp);
               if (!in) return "unknown project_id: " + pid;
               return "graph on disk but not loaded; re-run code_tree";
             }
             std::ostringstream out;
             out << "project_id=" << pid << "\n";
             for (auto& kv : it->second.nodes) {
               bool hit = kv.first.find(q) != std::string::npos;
               for (auto& s : kv.second.symbols)
                 if (s.find(q) != std::string::npos) hit = true;
               if (!hit) continue;
               out << kv.first << " symbols=[";
               for (size_t i = 0; i < kv.second.symbols.size(); ++i) {
                 if (i) out << ",";
                 out << kv.second.symbols[i];
               }
               out << "] deps=[";
               for (size_t i = 0; i < kv.second.deps.size(); ++i) {
                 if (i) out << ",";
                 out << kv.second.deps[i];
               }
               out << "]\n";
             }
             auto s = out.str();
             return s.size() > 40 ? utf8::truncate_safe(s, 8000) : "no hits for " + q;
           }});
}

}  // namespace termclerk
