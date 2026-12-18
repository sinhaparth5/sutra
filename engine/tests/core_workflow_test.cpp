#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "core/workflow.hpp"

using namespace sutra;
using Catch::Matchers::ContainsSubstring;

namespace {
std::string read(const std::filesystem::path& p) {
  std::ifstream f{p, std::ios::binary};
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// Asserts parse_workflow(json) throws with exactly this path.
void rejects(const std::string& json, const std::string& path, const std::string& msg) {
  try {
    parse_workflow(json);
    FAIL("expected WorkflowError at " << path);
  } catch (const WorkflowError& e) {
    CHECK(e.path() == path);
    CHECK_THAT(e.what(), ContainsSubstring(msg));
  }
}

std::string wf(const std::string& nodes, const std::string& edges = "[]") {
  return R"({"version": 1, "name": "t", "nodes": )" + nodes + R"(, "edges": )" + edges + "}";
}
}  // namespace

TEST_CASE("fixtures round-trip byte-for-byte") {
  int seen = 0;
  for (const auto& entry : std::filesystem::directory_iterator{SUTRA_FIXTURES_DIR}) {
    if (entry.path().extension() != ".json") continue;
    INFO(entry.path().filename().string());
    const std::string text = read(entry.path());
    CHECK(serialize_workflow(parse_workflow(text)) == text);
    ++seen;
  }
  CHECK(seen >= 2);
}

TEST_CASE("parsed model and name lookup") {
  const Workflow w = parse_workflow(read(SUTRA_FIXTURES_DIR "/webhook-http.json"));
  REQUIRE(w.nodes.size() == 4);
  const Node* http = w.node_by_name("Lookup company");
  REQUIRE(http);
  CHECK(http->type == "httpRequest");
  CHECK(http->retry_on_fail);
  CHECK(http->max_tries == 5);
  CHECK(http->on_error == OnError::ErrorPort);
  CHECK(http->notes.starts_with("Clearbit"));
  CHECK(http->parameters["headers"]["Accept"] == "application/json");
  CHECK(w.node(http->id) == http);
  CHECK(w.node_by_name("nope") == nullptr);
  CHECK(w.edges[2].source_port == "error");
}

TEST_CASE("minimal nodes get defaults") {
  const Workflow w = parse_workflow(wf(R"([{"id": "a", "name": "A", "type": "manualTrigger"}])",
                                       R"([{"source": "a", "target": "a"}])"));
  const Node& n = w.nodes[0];
  CHECK(n.type_version == 1);
  CHECK(n.parameters.is_object());
  CHECK(n.max_tries == 3);
  CHECK(n.on_error == OnError::Stop);
  CHECK(w.edges[0].source_port == "main");
  CHECK(w.edges[0].target_port == 0);
}

TEST_CASE("errors carry a JSON path") {
  const std::string a = R"({"id": "a", "name": "A", "type": "x"})";
  const std::string b = R"({"id": "b", "name": "B", "type": "x"})";
  rejects(wf("[" + a + "," + b + "," + b + "," + R"({"id": "c", "name": "A", "type": "x"})" + "]"),
          "nodes[2].id", "duplicate node id \"b\" (also nodes[1])");
  rejects(wf("[" + a + "," + b + "," + R"({"id": "c", "name": "C", "type": "x"})" + "," +
             R"({"id": "d", "name": "A", "type": "x"})" + "]"),
          "nodes[3].name", "duplicate node name \"A\" (also nodes[0])");
  rejects(wf("[" + a + R"(, {"id": "b", "type": "x"}])"), "nodes[1].name", "is required");
  rejects(wf(R"([{"id": "a", "name": "A", "type": "x", "onError": "explode"}])"),
          "nodes[0].onError", "expected one of");
  rejects(wf(R"([{"id": "a", "name": "A", "type": "x", "position": {"x": 1.5, "y": 0}}])"),
          "nodes[0].position.x", "expected an integer");
  rejects(wf(R"([{"id": "a", "name": "A", "type": "x", "colour": "red"}])"), "nodes[0].colour",
          "unknown field");
  rejects(wf("[" + a + "]", R"([{"source": "a", "target": "a", "targetPort": -1}])"),
          "edges[0].targetPort", "must be >= 0");
  rejects(R"({"version": 2, "name": "t", "nodes": [], "edges": []})", "version",
          "unsupported format version 2");
  rejects("{not json", "", "invalid JSON");
}

TEST_CASE("notes are stored, defaulted and checked") {
  const std::string a = R"([{"id": "a", "name": "A", "type": "x"}])";
  const auto with = [&](const std::string& notes) {
    return R"({"version": 1, "name": "t", "nodes": )" + a + R"(, "edges": [], "notes": )" + notes +
           "}";
  };
  const Workflow w = parse_workflow(with(R"([{"id": "n", "position": {"x": 1, "y": 2}}])"));
  REQUIRE(w.notes.size() == 1);
  CHECK(w.notes[0].text.empty());
  CHECK(w.notes[0].width == 240);
  CHECK(w.notes[0].color == "yellow");
  CHECK(parse_workflow(wf(a)).notes.empty());
  CHECK_THAT(serialize_workflow(parse_workflow(with("[]"))), !ContainsSubstring("notes"));
  rejects(with(R"([{"id": "a", "position": {"x": 0, "y": 0}}])"), "notes[0].id", "duplicate id");
  rejects(with(R"([{"id": "n", "position": {"x": 0, "y": 0}, "color": "red"}])"), "notes[0].color",
          "expected one of");
  rejects(with(R"([{"id": "n", "position": {"x": 0, "y": 0}, "size": {"width": 0, "height": 1}}])"),
          "notes[0].size.width", "must be >= 1");
  rejects(with(R"([{"id": "n"}])"), "notes[0].position", "is required");
}
