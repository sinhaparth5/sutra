#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include "core/nodes.hpp"

using namespace sutra;
using namespace std::chrono_literals;
using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;

namespace {

Outputs call(json params, Items in = {Item{}}, std::stop_token stop = {}) {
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
  return execute_command(ctx, stop);
}

json first(const Outputs& out) { return out.at("main").at(0).json; }

// Runs `params`, requesting stop after `after`.
json stopped(json params, std::chrono::milliseconds after) {
  std::stop_source src;
  std::jthread t{[&] {
    std::this_thread::sleep_for(after);
    src.request_stop();
  }};
  return first(call(std::move(params), {Item{}}, src.get_token()));
}

bool alive(pid_t pid) {  // a zombie counts as gone
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (std::chrono::steady_clock::now() < deadline) {
    if (::kill(pid, 0) != 0) return false;
    // Not our child, so check /proc for state Z.
    if (auto* f = std::fopen(("/proc/" + std::to_string(pid) + "/stat").c_str(), "r")) {
      char state = 0;
      const int got = std::fscanf(f, "%*d %*s %c", &state);
      std::fclose(f);
      if (got == 1 && state == 'Z') return false;
    }
    std::this_thread::sleep_for(20ms);
  }
  return true;
}

}  // namespace

TEST_CASE("executeCommand: echo, exit codes, shell, env, cwd, stdin") {
  auto r = first(call({{"command", "echo"}, {"args", {"hi", 42}}}));
  CHECK(r["stdout"] == "hi 42\n");
  CHECK(r["stderr"] == "");
  CHECK(r["exitCode"] == 0);
  CHECK(r["signal"].is_null());
  CHECK(r["truncated"] == false);
  CHECK(r["durationMs"].is_number_integer());

  r = first(call({{"command", "sh"}, {"args", {"-c", "echo oops >&2; exit 3"}}}));
  CHECK(r["exitCode"] == 3);
  CHECK(r["stderr"] == "oops\n");

  // argv form: no shell expansion. shell: args are $1, $2, ...
  CHECK(first(call({{"command", "echo"}, {"args", {"$HOME *"}}}))["stdout"] == "$HOME *\n");
  r = first(call({{"command", "echo \"[$1]\"; exit 4"}, {"shell", true}, {"args", {"a b"}}}));
  CHECK(r["stdout"] == "[a b]\n");
  CHECK(r["exitCode"] == 4);

  r = first(call({{"command", "sh"},
                  {"args", {"-c", "echo \"$SUTRA_T|$HOME\"; pwd"}},
                  {"env", {{"SUTRA_T", "x"}, {"HOME", nullptr}}},
                  {"cwd", "/tmp"}}));
  CHECK(r["stdout"] == "x|\n/tmp\n");
  CHECK(first(call({{"command", "/usr/bin/env"},
                    {"envMode", "replace"},
                    {"env", {{"A", 1}}}}))["stdout"] == "A=1\n");

  // stdin from an item field; no stdin means /dev/null.
  Item item;
  item.json = {{"body", "line1\nline2\n"}};
  CHECK(first(call({{"command", "wc"}, {"args", {"-l"}}, {"stdin", "{{ $json.body }}"}},
                   {item}))["stdout"] == "2\n");
  CHECK(first(call({{"command", "cat"}}))["stdout"] == "");

  // One run per item, paired.
  Item a, b;
  a.json = {{"x", "1"}};
  b.json = {{"x", "2"}};
  const auto out = call({{"command", "echo"}, {"args", {"{{ $json.x }}"}}}, {a, b});
  REQUIRE(out.at("main").size() == 2);
  CHECK(out.at("main")[1].json["stdout"] == "2\n");
  CHECK(out.at("main")[1].paired->item == 1);

  CHECK_THROWS_WITH(call({{"command", "no-such-command-sutra"}}),
                    ContainsSubstring("cannot run 'no-such-command-sutra'"));
  CHECK_THROWS_WITH(call({{"command", "pwd"}, {"cwd", "/no/such/dir"}}),
                    ContainsSubstring("cannot run"));
}

TEST_CASE("executeCommand: output larger than the pipe buffer does not deadlock") {
  const std::string big(1 << 20, 'x');  // stdin and stdout both 1 MB, cat streams them together
  auto r = first(call({{"command", "cat"}, {"stdin", big}}));
  CHECK(r["stdout"] == big);
  CHECK(r["exitCode"] == 0);

  r = first(call({{"command", "sh"}, {"args", {"-c", "seq 1 200000; seq 1 200000 >&2"}}}));
  CHECK(r["stdout"].get<std::string>().size() == 1288895);
  CHECK(r["stderr"].get<std::string>().size() == 1288895);

  // Past the cap: kept to maxOutputBytes, flagged, child still runs to completion.
  r = first(call({{"command", "cat"}, {"stdin", big}, {"maxOutputBytes", 1000}}));
  CHECK(r["stdout"].get<std::string>().size() == 1000);
  CHECK(r["truncated"] == true);
  CHECK(r["exitCode"] == 0);

  // Child exits without reading stdin: EPIPE, not SIGPIPE.
  r = first(call({{"command", "true"}, {"stdin", big}}));
  CHECK(r["exitCode"] == 0);
}

TEST_CASE("executeCommand: stop terminates the process group") {
  auto start = std::chrono::steady_clock::now();
  auto r = stopped({{"command", "sleep"}, {"args", {"30"}}}, 100ms);
  CHECK(std::chrono::steady_clock::now() - start < 1s);
  CHECK(r["signal"] == SIGTERM);
  CHECK(r["exitCode"].is_null());

  // Shell and grandchild both ignore SIGTERM: SIGKILL after the 2 s grace reaches both.
  start = std::chrono::steady_clock::now();
  r = stopped({{"command", "trap '' TERM; sleep 30 & echo $!; wait"}, {"shell", true}}, 200ms);
  const auto took = std::chrono::steady_clock::now() - start;
  CHECK(took >= 2s);
  CHECK(took < 3500ms);
  CHECK(r["signal"] == SIGKILL);
  const auto grandchild = static_cast<pid_t>(std::stoi(r["stdout"].get<std::string>()));
  CHECK_FALSE(alive(grandchild));
}

TEST_CASE("executeCommand: no zombies after 1k runs") {
  for (int i = 0; i < 1000; ++i) REQUIRE(first(call({{"command", "true"}}))["exitCode"] == 0);
  CHECK(::waitpid(-1, nullptr, WNOHANG) == -1);
  CHECK(errno == ECHILD);
}

TEST_CASE("executeCommand: SUTRA_DISABLE_EXECUTE_COMMAND=1 disables it") {
  ::setenv("SUTRA_DISABLE_EXECUTE_COMMAND", "1", 1);
  CHECK_THROWS_WITH(call({{"command", "true"}}), ContainsSubstring("disabled"));
  ::unsetenv("SUTRA_DISABLE_EXECUTE_COMMAND");
  CHECK(first(call({{"command", "true"}}))["exitCode"] == 0);
}
