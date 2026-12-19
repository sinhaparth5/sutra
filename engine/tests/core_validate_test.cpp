#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "core/validate.hpp"

using namespace sutra;
using Severity = Diagnostic::Severity;

namespace {
std::string fixture(const char* name) {
  std::ifstream f{std::string{SUTRA_FIXTURES_DIR} + "/" + name, std::ios::binary};
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::string node(const std::string& id, const std::string& type, const std::string& extra = "") {
  return R"({"id": ")" + id + R"(", "name": ")" + id + R"(", "type": ")" + type + "\"" + extra +
         "}";
}

std::vector<Diagnostic> check(const std::string& nodes, const std::string& edges = "[]") {
  return validate_workflow(R"({"version": 1, "name": "t", "nodes": )" + nodes + R"(, "edges": )" +
                           edges + "}");
}

// The single diagnostic at `path`, or a test failure.
Diagnostic at(const std::vector<Diagnostic>& ds, const std::string& path) {
  const auto it = std::ranges::find(ds, path, &Diagnostic::path);
  if (it == ds.end()) {
    std::string all;
    for (auto& d : ds) all += "\n  " + d.path + ": " + d.message;
    FAIL("no diagnostic at " << path << "; got:" << all);
  }
  return *it;
}

std::string edge(const std::string& s, const std::string& t, const std::string& port = "main",
                 int tp = 0) {
  return R"({"source": ")" + s + R"(", "sourcePort": ")" + port + R"(", "target": ")" + t +
         R"(", "targetPort": )" + std::to_string(tp) + "}";
}
}  // namespace

TEST_CASE("example workflows are valid") {
  CHECK(validate_workflow(fixture("if-merge.json")).empty());
  CHECK(validate_workflow(fixture("webhook-http.json")).empty());
}

TEST_CASE("cycle is reported by the nodes on it") {
  const auto ds = validate_workflow(fixture("cycle.json"));
  CHECK(has_errors(ds));
  CHECK(at(ds, "edges").message == "cycle through nodes: A, B, C");  // not Start, not D
}

TEST_CASE("unknown types, missing parameters and bad ports") {
  const auto ds = check(
      "[" + node("t", "manualTrigger") + "," + node("x", "frobnicate") + "," +
          node("h", "httpRequest") + "," +
          node("i", "if", R"(, "parameters": {"conditions": []})") + "," + node("m", "merge") + "]",
      "[" + edge("t", "h") + "," + edge("t", "i") + "," + edge("i", "m", "maybe") + "," +
          edge("h", "m", "error", 1) + "," + edge("m", "ghost") + "," + edge("i", "t", "true") +
          "," + edge("t", "h", "main", 1) + "]");
  CHECK(at(ds, "nodes[1].type").message == "unknown node type \"frobnicate\"");
  CHECK(at(ds, "nodes[2].parameters.url").message == "required parameter is missing");
  CHECK(at(ds, "edges[2].sourcePort").message == "\"i\" (if) has no output port \"maybe\"");
  CHECK(at(ds, "edges[3].sourcePort").message.contains("onError"));
  CHECK(at(ds, "edges[4].target").message == "unknown node id \"ghost\"");
  CHECK(at(ds, "edges[5].targetPort").message == "\"t\" is a trigger and takes no input");
  CHECK(at(ds, "edges[6].targetPort").message == "\"h\" has no input 1");
}

TEST_CASE("switch case ports, merge inputs and error port are accepted") {
  const auto ds = check(
      "[" + node("t", "manualTrigger") + "," + node("s", "switch") + "," + node("m", "merge") +
          "," +
          node("h", "httpRequest", R"(, "parameters": {"url": "x"}, "onError": "errorPort")") + "]",
      "[" + edge("t", "s") + "," + edge("s", "m", "case_0", 0) + "," +
          edge("s", "m", "case_12", 3) + "," + edge("s", "h", "fallback") + "," +
          edge("h", "m", "error", 1) + "]");
  CHECK(ds.empty());
}

TEST_CASE("no trigger, unreachable nodes and expression delimiters") {
  CHECK(at(check("[" + node("a", "setFields") + "]"), "nodes").message ==
        "workflow has no trigger node");

  const auto ds =
      check("[" + node("t", "manualTrigger") + "," +
            node("s", "setFields",
                 R"(, "parameters": {"fields": [{"value": "{{ $json.a "}, {"value": "a }} b"}],
                                   "ok": "{{ 1 }} and {{ 2 }}", "nested": "{{ {{ x }} }}"})") +
            "]");
  CHECK(at(ds, "nodes[1].parameters.fields[0].value").message == "unclosed '{{'");
  CHECK(at(ds, "nodes[1].parameters.nested").message.starts_with("SyntaxError"));
  for (const auto* ok : {"nodes[1].parameters.ok", "nodes[1].parameters.fields[1].value"})
    CHECK(std::ranges::none_of(ds, [&](auto& d) { return d.path == ok; }));
  const auto w = at(ds, "nodes[1]");
  CHECK(w.severity == Severity::Warning);
  CHECK(w.message == "\"s\" is not reachable from any trigger");
}

TEST_CASE("parse errors come back as a diagnostic") {
  const auto ds = check(R"([{"id": "a", "type": "x"}])");
  REQUIRE(ds.size() == 1);
  CHECK(ds[0].path == "nodes[0].name");
  CHECK(ds[0].message == "is required");
}

TEST_CASE("every workflow template in ui/src/templates validates", "[validate][templates]") {
  int count = 0;
  for (const auto& e :
       std::filesystem::directory_iterator{SUTRA_EXAMPLES_DIR "/../ui/src/templates"}) {
    std::ifstream f{e.path()};
    const auto t = nlohmann::json::parse(f);
    INFO(e.path().filename().string());
    REQUIRE(t["description"].is_string());
    REQUIRE(t["tags"].is_array());
    const auto diags = validate_workflow(t["workflow"].dump());
    for (const auto& d : diags) UNSCOPED_INFO(d.path << ": " << d.message);
    CHECK_FALSE(has_errors(diags));
    ++count;
  }
  CHECK(count >= 8);
}
