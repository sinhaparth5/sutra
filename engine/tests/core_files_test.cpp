#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "core/nodes.hpp"

using namespace sutra;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {

// A fresh SUTRA_FILES_ROOT for one test, removed after it.
struct Root {
  fs::path dir =
      fs::temp_directory_path() / ("sutra-files-" + std::to_string(std::random_device{}()));
  Root() {
    fs::create_directories(dir / "in");
    ::setenv("SUTRA_FILES_ROOT", dir.c_str(), 1);
  }
  ~Root() {
    ::unsetenv("SUTRA_FILES_ROOT");
    fs::remove_all(dir);
  }
  // Writes `text` to in/<name>, dated `age` ago so it counts as settled (or not).
  void put(const std::string& name, const std::string& text,
           std::chrono::milliseconds age = std::chrono::seconds{10}) const {
    std::ofstream{dir / "in" / name} << text;
    fs::last_write_time(dir / "in" / name, fs::file_time_type::clock::now() - age);
  }
};

json events(const Items& items) {
  json out = json::array();
  for (const auto& i : items) out.push_back({i.json["event"], i.json["name"]});
  return out;
}

Outputs file_node(json params, Items in = {Item{}}) {
  Node node;
  NodeContext ctx{.node = node,
                  .inputs = {std::move(in)},
                  .parameters = std::move(params),
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = {},
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  return read_write_file(ctx);
}

}  // namespace

TEST_CASE("fileTrigger: created, modified and deleted files, once each", "[files]") {
  Root root;
  root.put("old.txt", "a");
  const json p = {{"path", "in"}};
  auto [items, cursor] = file_poll(p, "");
  CHECK(items.empty());  // the first poll only records what is there

  root.put("new.txt", "b");
  std::tie(items, cursor) = file_poll(p, cursor);
  CHECK(events(items) == json::parse(R"([["created", "new.txt"]])"));
  CHECK(items[0].json["path"] == fs::canonical(root.dir / "in/new.txt").string());
  CHECK(items[0].json["size"] == 1);

  std::tie(items, cursor) = file_poll(p, cursor);
  CHECK(items.empty());  // nothing changed

  root.put("old.txt", "aaa");
  fs::remove(root.dir / "in/new.txt");
  std::tie(items, cursor) = file_poll(p, cursor);
  CHECK(events(items) == json::parse(R"([["modified", "old.txt"], ["deleted", "new.txt"]])"));

  root.put("x.csv", "1");
  root.put("old.txt", "aaaa");
  std::tie(items, cursor) =
      file_poll({{"path", "in"}, {"glob", "*.csv"}, {"events", {"created"}}}, cursor);
  CHECK(events(items) == json::parse(R"([["created", "x.csv"]])"));
}

TEST_CASE("fileTrigger: a file still being written waits until it is stable", "[files]") {
  Root root;
  const json p = {{"path", "in"}, {"stableMs", 60000}};
  auto [items, cursor] = file_poll(p, "");
  root.put("scan.pdf", "half", std::chrono::milliseconds{0});
  std::tie(items, cursor) = file_poll(p, cursor);
  CHECK(items.empty());
  root.put("scan.pdf", "whole", std::chrono::minutes{2});
  std::tie(items, cursor) = file_poll(p, cursor);
  CHECK(events(items) == json::parse(R"([["created", "scan.pdf"]])"));
}

TEST_CASE("fileTrigger: recursive watches subfolders", "[files]") {
  Root root;
  fs::create_directories(root.dir / "in/sub");
  const json p = {{"path", "in"}, {"recursive", true}};
  auto [items, cursor] = file_poll(p, "");
  root.put("sub/deep.txt", "x");
  std::tie(items, cursor) = file_poll(p, cursor);
  CHECK(events(items) == json::parse(R"([["created", "deep.txt"]])"));
  CHECK(file_poll({{"path", "in"}}, cursor).first.size() == 1);  // not recursive: deep.txt is gone
}

TEST_CASE("files: paths outside SUTRA_FILES_ROOT are refused", "[files]") {
  {
    Root root;
    fs::create_directory_symlink("/etc", root.dir / "in/etc");
    for (const auto* bad : {"/etc", "../x", "in/../../x", "in/etc/hostname"})
      CHECK_THROWS_WITH(files_path(bad), ContainsSubstring("outside SUTRA_FILES_ROOT"));
    CHECK(files_path("in/a/../b.txt") == fs::canonical(root.dir) / "in/b.txt");
    CHECK(files_path((root.dir / "in").string()) == fs::canonical(root.dir / "in"));
    CHECK_THROWS(file_poll({{"path", "/etc"}}, ""));
    CHECK_THROWS(file_node({{"operation", "read"}, {"path", "in/etc/hostname"}}));
  }
  CHECK_THROWS_WITH(files_path("x"), ContainsSubstring("set SUTRA_FILES_ROOT"));
}

TEST_CASE("readWriteFile: write, append, read and list", "[files]") {
  Root root;
  auto out = file_node({{"operation", "write"}, {"path", "out/notes.txt"}, {"data", "hello"}});
  CHECK(out["main"][0].json["size"] == 5);
  file_node({{"operation", "append"}, {"path", "out/notes.txt"}, {"data", " world"}});
  out = file_node({{"operation", "read"}, {"path", "out/notes.txt"}});
  CHECK(out["main"][0].json["data"] == "hello world");

  file_node(
      {{"operation", "write"}, {"path", "out/b.bin"}, {"encoding", "base64"}, {"data", "/wA="}});
  CHECK_THROWS_WITH(file_node({{"operation", "read"}, {"path", "out/b.bin"}}),
                    ContainsSubstring("read it as base64"));
  out = file_node({{"operation", "read"}, {"path", "out/b.bin"}, {"encoding", "base64"}});
  CHECK(out["main"][0].json["data"] == "/wA=");

  // One read per input item, with expressions.
  out = file_node({{"operation", "read"}, {"path", "{{ $json.f }}"}, {"encoding", "base64"}},
                  {Item{.json = {{"f", "out/notes.txt"}}, .binary = {}, .paired = {}},
                   Item{.json = {{"f", "out/b.bin"}}, .binary = {}, .paired = {}}});
  REQUIRE(out["main"].size() == 2);
  CHECK(out["main"][1].json["data"] == "/wA=");
  CHECK(out["main"][1].paired->item == 1);

  out = file_node({{"operation", "list"}, {"path", "out"}});
  REQUIRE(out["main"].size() == 2);
  CHECK(out["main"][0].json["type"] == "file");
}
