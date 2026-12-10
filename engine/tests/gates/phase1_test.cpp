// Phase 1 exit gate: drives the real `sutra run` binary over examples/branching-6.json.
#include <catch2/catch_test_macros.hpp>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <nlohmann/json.hpp>

#include "core/workflow.hpp"
#include "storage/codec.hpp"
#include "storage/db.hpp"

extern char** environ;

using namespace std::chrono_literals;
using json = nlohmann::json;
namespace fs = std::filesystem;
namespace asio = boost::asio;
namespace http = boost::beast::http;
using tcp = asio::ip::tcp;

namespace {

std::string slurp(const fs::path& p) {
  std::ifstream f{p};
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}

struct TempDir {
  fs::path path =
      fs::temp_directory_path() / ("sutra-gate-" + std::to_string(std::random_device{}()));
  TempDir() { fs::create_directories(path); }
  ~TempDir() { fs::remove_all(path); }
};

// Answers every request with one order. One connection at a time is plenty here.
struct MockApi {
  asio::io_context io;
  tcp::acceptor acceptor{io, {asio::ip::make_address("127.0.0.1"), 0}};
  const unsigned short port = acceptor.local_endpoint().port();
  std::jthread loop{[this](std::stop_token stop) {
    for (;;) {
      tcp::socket s{io};
      boost::system::error_code ec;
      acceptor.accept(s, ec);
      if (stop.stop_requested()) return;
      boost::beast::flat_buffer buf;
      http::request<http::string_body> req;
      http::read(s, buf, req, ec);
      if (ec) continue;
      http::response<http::string_body> res{http::status::ok, 11, R"({"id":42,"total":250})"};
      res.set(http::field::content_type, "application/json");
      res.prepare_payload();
      http::write(s, res, ec);
    }
  }};
  ~MockApi() {
    loop.request_stop();
    tcp::socket poke{io};
    boost::system::error_code ec;
    poke.connect({asio::ip::make_address("127.0.0.1"), port}, ec);  // wakes accept()
    loop.join();
  }
  std::string url() const { return "http://127.0.0.1:" + std::to_string(port) + "/order"; }
};

// The example pointed at the mock, written into dir.
fs::path workflow(const TempDir& dir, const MockApi& api) {
  const auto text = slurp(SUTRA_EXAMPLES_DIR "/branching-6.json");
  REQUIRE(sutra::serialize_workflow(sutra::parse_workflow(text)) == text);  // canonical
  auto wf = json::parse(text);
  for (auto& n : wf["nodes"])
    if (n["type"] == "httpRequest") n["parameters"]["url"] = api.url();
  const auto path = dir.path / "wf.json";
  std::ofstream{path} << wf.dump();
  return path;
}

pid_t spawn_sutra(const TempDir& dir, const fs::path& wf, const std::string& extra_env = "") {
  const std::string bin = SUTRA_BIN, data = (dir.path / "data").string(), wfs = wf.string(),
                    out = (dir.path / "out").string(), err = (dir.path / "err").string();
  std::vector<char*> argv{const_cast<char*>(bin.c_str()),  const_cast<char*>("run"),
                          const_cast<char*>(wfs.c_str()),  const_cast<char*>("--data"),
                          const_cast<char*>(data.c_str()), nullptr};
  std::vector<char*> envp;
  for (char** e = environ; *e; ++e) envp.push_back(*e);
  if (!extra_env.empty()) envp.push_back(const_cast<char*>(extra_env.c_str()));
  envp.push_back(nullptr);
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_addopen(&fa, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  posix_spawn_file_actions_addopen(&fa, 2, err.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  pid_t pid = 0;
  const int rc = posix_spawn(&pid, bin.c_str(), &fa, nullptr, argv.data(), envp.data());
  posix_spawn_file_actions_destroy(&fa);
  REQUIRE(rc == 0);
  return pid;
}

// Exit status, or nullopt if pid is still running after `limit` (it is then killed).
std::optional<int> wait_exit(pid_t pid, std::chrono::milliseconds limit) {
  const auto end = std::chrono::steady_clock::now() + limit;
  int st = 0;
  while (waitpid(pid, &st, WNOHANG) == 0) {
    if (std::chrono::steady_clock::now() > end) {
      kill(pid, SIGKILL);
      waitpid(pid, &st, 0);
      return std::nullopt;
    }
    std::this_thread::sleep_for(10ms);
  }
  return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

// First child of `parent` per /proc, or 0.
pid_t child_of(pid_t parent) {
  for (const auto& e : fs::directory_iterator{"/proc"}) {
    const auto stat = slurp(e.path() / "stat");  // "pid (comm) state ppid ..."
    const auto close = stat.rfind(')');
    if (close == std::string::npos) continue;
    char state = 0;
    int ppid = 0;
    std::istringstream{stat.substr(close + 1)} >> state >> ppid;
    if (ppid == parent) return std::stoi(e.path().filename().string());
  }
  return 0;
}

struct Db {
  std::string execution;                    // status
  std::map<std::string, std::string> runs;  // node name -> status
};

// Reads the one execution and its node_runs; every blob must decompress to a JSON array.
Db read_db(const TempDir& dir, const fs::path& wf) {
  const auto w = sutra::parse_workflow(slurp(wf));
  sutra::storage::Connection c{dir.path / "data" / "sutra.db",
                               sutra::storage::Connection::Mode::ReadOnly};
  Db db;
  auto e = c.query("SELECT status FROM executions");
  REQUIRE(e.step());
  db.execution = e.text(0);
  REQUIRE_FALSE(e.step());
  auto q = c.query("SELECT node_id, status, input_zst, output_zst FROM node_runs");
  while (q.step()) {
    const auto* node = w.node(q.text(0));
    REQUIRE(node);
    for (const int col : {2, 3}) {
      const auto j = json::parse(sutra::storage::decompress(q.blob(col)), nullptr, false);
      CHECK(j.is_array());
    }
    CHECK(db.runs.emplace(node->name, q.text(1)).second);
  }
  return db;
}

}  // namespace

TEST_CASE("phase 1 gate: branching workflow completes and is recorded") {
  TempDir dir;
  MockApi api;
  const auto wf = workflow(dir, api);
  const auto pid = spawn_sutra(dir, wf);
  REQUIRE(wait_exit(pid, 30s) == 0);
  CHECK(json::parse(slurp(dir.path / "out"))[0]["stdout"] == "processed\n");

  const auto db = read_db(dir, wf);
  CHECK(db.execution == "SUCCESS");
  CHECK(db.runs == std::map<std::string, std::string>{{"Start", "SUCCESS"},
                                                      {"Fetch order", "SUCCESS"},
                                                      {"Big order?", "SUCCESS"},
                                                      {"Process", "SUCCESS"},
                                                      {"Tag normal", "SKIPPED"},
                                                      {"Merge", "SUCCESS"}});
}

TEST_CASE("phase 1 gate: SIGINT mid-flight cancels within 2 s and leaves no processes") {
  TempDir dir;
  MockApi api;
  const auto wf = workflow(dir, api);
  const auto pid = spawn_sutra(dir, wf, "SUTRA_EXAMPLE_SLEEP=30");

  // Wait for Process's shell: it leads its own process group.
  pid_t group = 0;
  for (int i = 0; i < 1500 && !(group = child_of(pid)); ++i) std::this_thread::sleep_for(10ms);
  INFO(slurp(dir.path / "err"));
  REQUIRE(group != 0);

  kill(pid, SIGINT);
  CHECK(wait_exit(pid, 2s) == 130);
  CHECK((kill(-group, 0) == -1 && errno == ESRCH));

  const auto db = read_db(dir, wf);
  CHECK(db.execution == "CANCELED");
  CHECK(db.runs.at("Process") == "CANCELED");
  CHECK(db.runs.at("Tag normal") == "SKIPPED");
  CHECK(db.runs.at("Merge") == "CANCELED");
}
