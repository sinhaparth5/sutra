// The file nodes (#98): fileTrigger's poll and readWriteFile, both kept inside SUTRA_FILES_ROOT.
#include <fnmatch.h>
#include <openssl/evp.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

std::string iso(fs::file_time_type t) {
  return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(
                                      std::chrono::clock_cast<std::chrono::system_clock>(t)));
}

json entry_json(const fs::path& p, const fs::directory_entry& e) {
  json j = {{"path", p.string()},
            {"name", p.filename().string()},
            {"type", e.is_directory() ? "directory" : "file"},
            {"modifiedAt", iso(e.last_write_time())}};
  if (e.is_regular_file()) j["size"] = e.file_size();
  return j;
}

}  // namespace

std::filesystem::path files_path(const std::string& path) {
  const char* env = std::getenv("SUTRA_FILES_ROOT");
  if (!env || !*env)
    throw std::runtime_error("file nodes are off: set SUTRA_FILES_ROOT to the folder they may use");
  // Symlinks are resolved first, so one inside the root that points out of it is caught too.
  // ponytail: checked, then opened; a symlink swapped in between wins. openat2 RESOLVE_BENEATH
  // closes that if the root is shared with untrusted writers.
  const auto root = fs::weakly_canonical(env);
  const auto full = fs::weakly_canonical(root / path);
  const auto rel = full.lexically_relative(root);
  if (rel.empty() || *rel.begin() == "..")
    throw std::runtime_error("\"" + path + "\" is outside SUTRA_FILES_ROOT");
  return full;
}

std::pair<Items, std::string> file_poll(const json& p, const std::string& cursor) {
  const auto dir = files_path(p.value("path", ""));
  const auto glob = p.value("glob", "");
  const auto events = p.value("events", json::array({"created", "modified", "deleted"}));
  const auto want = [&](const char* e) {
    return std::ranges::find(events, json(e)) != events.end();
  };
  const std::chrono::milliseconds stable{p.value("stableMs", 1000)};
  const auto now = fs::file_time_type::clock::now();
  const json old = cursor.empty() ? json::object() : json::parse(cursor);

  // ponytail: the cursor is every matching file's [mtime, size], rescanned each poll; fine for
  // thousands of files. inotify plus a cursor of changes only if folders get much bigger.
  json next = json::object();
  std::set<std::string> present;
  const auto visit = [&](const fs::directory_entry& e) {
    if (!e.is_regular_file()) return;
    if (!glob.empty() && fnmatch(glob.c_str(), e.path().filename().c_str(), 0) != 0) return;
    const auto rel = e.path().lexically_relative(dir).string();
    present.insert(rel);
    const auto t = e.last_write_time();
    if (now - t < stable) {  // still being written: report it once it settles
      if (old.contains(rel)) next[rel] = old[rel];
      return;
    }
    next[rel] = {t.time_since_epoch().count(), e.file_size()};
  };
  if (p.value("recursive", false))
    for (const auto& e :
         fs::recursive_directory_iterator{dir, fs::directory_options::skip_permission_denied})
      visit(e);
  else
    for (const auto& e : fs::directory_iterator{dir}) visit(e);

  Items items;
  if (cursor.empty()) return {items, next.dump()};  // the first poll only records the folder
  const auto add = [&](const char* event, const std::string& rel, const json& meta) {
    const auto full = dir / rel;
    json j = {{"event", event}, {"path", full.string()}, {"name", full.filename().string()}};
    if (!meta.is_null()) {
      j["size"] = meta[1];
      j["modifiedAt"] =
          iso(fs::file_time_type{fs::file_time_type::duration{meta[0].get<std::int64_t>()}});
    }
    items.push_back({.json = std::move(j), .binary = {}, .paired = {}});
  };
  for (const auto& [rel, meta] : next.items())
    if (!old.contains(rel)) {
      if (want("created")) add("created", rel, meta);
    } else if (old[rel] != meta && want("modified")) {
      add("modified", rel, meta);
    }
  for (const auto& [rel, meta] : old.items())
    if (!present.contains(rel) && want("deleted")) add("deleted", rel, nullptr);
  return {std::move(items), next.dump()};
}

Outputs read_write_file(NodeContext& ctx) {
  static const Items kOne{Item{}};
  const auto& in = ctx.inputs.empty() || ctx.inputs[0].empty() ? kOne : ctx.inputs[0];
  expr::Resolver r{ctx};
  Items out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    const auto op = p.value("operation", "read");
    const auto path = files_path(p.value("path", ""));
    const PairedItem paired{.item = static_cast<int>(i), .input = 0};
    if (op == "list") {
      for (const auto& e : fs::directory_iterator{path})
        out.push_back({.json = entry_json(e.path(), e), .binary = {}, .paired = paired});
      continue;
    }
    const bool b64 = p.value("encoding", "text") == "base64";
    if (op == "read") {
      // ponytail: reads the whole file into the item; SUTRA_MAX_RUN_DATA_BYTES caps what is
      // stored, not what is read. Stream to a BinaryRef once binary storage lands.
      std::ifstream f{path, std::ios::binary};
      if (!f) throw std::runtime_error("cannot read " + path.string());
      std::string data{std::istreambuf_iterator<char>{f}, {}};
      if (b64) {
        std::string s(4 * ((data.size() + 2) / 3), '\0');
        EVP_EncodeBlock(reinterpret_cast<unsigned char*>(s.data()),
                        reinterpret_cast<const unsigned char*>(data.data()),
                        static_cast<int>(data.size()));
        data = std::move(s);
      } else {
        try {
          (void)json(data).dump();
        } catch (const json::exception&) {
          throw std::runtime_error(path.string() + " is not UTF-8 text: read it as base64");
        }
      }
      json j = entry_json(path, fs::directory_entry{path});
      j["data"] = std::move(data);
      out.push_back({.json = std::move(j), .binary = {}, .paired = paired});
      continue;
    }
    if (op != "write" && op != "append")
      throw std::runtime_error("operation must be read, write, append or list");
    const json& v = p.contains("data") ? p["data"] : json("");
    const auto data = b64             ? unbase64(v.get<std::string>())
                      : v.is_string() ? v.get<std::string>()
                                      : v.dump();
    fs::create_directories(path.parent_path());
    std::ofstream f{path, std::ios::binary | (op == "append" ? std::ios::app : std::ios::trunc)};
    if (!(f << data) || !f.flush()) throw std::runtime_error("cannot write " + path.string());
    f.close();
    out.push_back(
        {.json = entry_json(path, fs::directory_entry{path}), .binary = {}, .paired = paired});
  }
  return {{"main", std::move(out)}};
}

}  // namespace sutra
