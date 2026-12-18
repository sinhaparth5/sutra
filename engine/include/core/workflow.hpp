#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace sutra {

// Output port names: "main", "true", "false", "case_<n>", "fallback", "error".
// Inputs are addressed by index (targetPort).
using Port = std::string;

enum class OnError { Stop, Continue, ErrorPort };

struct Position {
  std::int64_t x = 0, y = 0;
};

struct Node {
  std::string id;
  std::string name;  // unique within the workflow; what $node["Name"] refers to
  std::string type;
  std::int64_t type_version = 1;
  nlohmann::json parameters = nlohmann::json::object();
  Position position;
  bool disabled = false;
  bool retry_on_fail = false;
  std::int64_t max_tries = 3;
  std::int64_t timeout_ms = 0;  // 0 = no per-node timeout
  OnError on_error = OnError::Stop;
  std::string notes;  // free text for people; the engine ignores it
};

struct Edge {
  std::string source;  // node id
  Port source_port = "main";
  std::string target;  // node id
  std::int64_t target_port = 0;
};

// A sticky note on the editor canvas: stored and round-tripped, never executed.
struct Note {
  std::string id;    // shares the node id space (the editor keeps both on one canvas)
  std::string text;  // markdown
  Position position;
  std::int64_t width = 240, height = 160;
  std::string color = "yellow";  // yellow, blue, green, pink or purple
};

struct Workflow {
  static constexpr int kFormatVersion = 1;

  std::string name;
  std::vector<Node> nodes;
  std::vector<Edge> edges;
  std::vector<Note> notes;
  std::int64_t max_concurrency = 0;  // runs of this workflow at once in the daemon; 0 = unlimited
  bool retry_on_crash = false;       // re-run executions the process died during (Api::recover)
  // saveSuccessfulExecutions, for cron and webhook runs: "all" keeps them, "errorsOnly" deletes
  // SUCCESS executions when they finish, "none" deletes every finished one.
  std::string save_executions = "all";
  // Id of the workflow started (at its errorTrigger) when a cron or webhook run of this one fails.
  std::string error_workflow;
  bool alerts = true;  // false: failures of this workflow send no failure alert (server/alerts)

  // ponytail: linear scans; workflows are tens of nodes. Index them if profiles say so.
  const Node* node(std::string_view id) const;
  const Node* node_by_name(std::string_view name) const;
};

// Thrown by parse_workflow. path() is a JSON path like "nodes[3].name".
struct WorkflowError : std::runtime_error {
  WorkflowError(std::string path, const std::string& msg)
      : std::runtime_error(path.empty() ? msg : path + ": " + msg), path_(std::move(path)) {}
  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

// Parses the workflow file format (docs/workflow-format.md). Rejects unknown keys, wrong types,
// unsupported versions and duplicate node ids/names. Graph checks (cycles, dangling edges) are
// the validator's job.
Workflow parse_workflow(std::string_view json);

// Canonical form: every field present, keys sorted, 2-space indent, trailing newline.
// serialize_workflow(parse_workflow(s)) == s for any canonical s.
std::string serialize_workflow(const Workflow& wf);

}  // namespace sutra
