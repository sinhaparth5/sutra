
#include <termios.h>
#include <unistd.h>
#include <csignal>
#include <ctime>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include <nlohmann/json.hpp>

#include "core/data_tables.hpp"
#include "core/executor.hpp"
#include "core/log.hpp"
#include "core/manifest.hpp"
#include "core/node_types.hpp"
#include "core/nodes.hpp"
#include "core/queue.hpp"
#include "core/validate.hpp"
#include "security/backup.hpp"
#include "security/master_key.hpp"
#include "security/oauth2.hpp"
#include "server/api.hpp"
#include "server/auth.hpp"
#include "server/http_server.hpp"
#include "server/telemetry.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace {

constexpr int kExitUsage = 64;  // EX_USAGE

struct Command {
  std::string_view name, help;
};

constexpr Command kCommands[] = {
    {"serve", "Start the HTTP server, scheduler and editor UI"},
    {"run", "Run a workflow file once and print the result"},
    {"validate", "Check a workflow (or --manifest node manifest) file for errors"},
    {"keygen", "Generate a master key for the credential vault"},
    {"node-types", "Print every node type's ports and parameter schema as JSON"},
    {"token", "Create, list or revoke API tokens"},
    {"user", "reset-password: set the admin password (reads it from stdin)"},
    {"export", "Back up workflows (and optionally credentials) to a JSON file"},
    {"import", "Restore workflows and credentials from an export"},
};

void usage(std::FILE* out) {
  std::fprintf(out, "Usage: sutra <command> [options]\n\nCommands:\n");
  for (const auto& c : kCommands)
    std::fprintf(out, "  %-10.*s %.*s\n", static_cast<int>(c.name.size()), c.name.data(),
                 static_cast<int>(c.help.size()), c.help.data());
  std::fprintf(
      out,
      "\nserve options:\n"
      "  --host <addr>   bind address (default 127.0.0.1)\n"
      "  --port <n>      port (default 8080)\n"
      "  --data <dir>    data directory (default ./sutra-data)\n"
      "  --shutdown-timeout <s>  on SIGINT/SIGTERM, wait this long for running\n"
      "                  executions before canceling them (default 30)\n"
      "  --log-format <f>  pretty (default) | json\n"
      "  --log-level <l>   debug | info (default) | warn | error\n"
      "  --trust-proxy-auth <header>  skip the login when a trusted proxy sets this header\n"
      "  --trusted-proxy <cidr>       proxy address(es) to trust (repeatable)\n"
      "  env SUTRA_ADMIN_PASSWORD: creates the admin account, or resets its password.\n"
      "      Without it, the first start logs a setup code for the /setup page.\n"
      "  env SUTRA_ENCRYPTION_KEY: master key (sutra keygen), else <data>/encryption.key\n"
      "      (created 0600 on first start). Back it up: credentials need it.\n"
      "  env SUTRA_EXECUTIONS_MAX_AGE_DAYS (14), SUTRA_EXECUTIONS_MAX_COUNT (10000):\n"
      "      finished executions past either limit are deleted hourly\n"
      "  env SUTRA_PUBLIC_URL: the address GitHub and Telegram post webhooks to\n"
      "      (githubTrigger, telegramTrigger), e.g. https://sutra.example.com\n"
      "\nrun <file> [options]\n"
      "  --data <dir>       data directory (default ./sutra-data)\n"
      "  --no-persist       do not record the execution\n"
      "  --input <file>     trigger items: a JSON object or array of objects\n"
      "  --output <fmt>     json | pretty (default) | none\n"
      "  --node <name>      print this node's items (default: the last node to finish)\n"
      "  --timeout <s>      cancel the execution after s seconds\n"
      "  --ca-file <file>   CA bundle for httpRequest\n"
      "  exit 0 success, 1 failed, 2 invalid workflow, 64 usage, 130/143 interrupted\n"
      "  custom nodes: <data>/custom-nodes/*.json, loaded at start (serve and run)\n"
      "\nvalidate <file> [--json]\n"
      "validate --manifest <file> [--json]   check a node manifest\n"
      "  exit 0 valid, 1 invalid, 64 usage\n"
      "\nexport (--all | --workflow <id>) [-o <file>] [--data <dir>]\n"
      "  --include-credentials --passphrase-file <f>  add credentials, encrypted with\n"
      "                     scrypt(passphrase) + AES-256-GCM (default: stripped)\n"
      "import <file> [--data <dir>] [--overwrite | --skip-existing] [--passphrase-file <f>]\n"
      "  existing ids fail the whole import unless --overwrite or --skip-existing;\n"
      "  restart serve to pick up imported active triggers\n"
      "\nuser reset-password [--data <dir>]   new admin password from stdin\n"
      "\ntoken create [--name <n>] | list | revoke <id>   [--data <dir>]\n"
      "  API tokens for scripts: send Authorization: Bearer <token>\n"
      "\n  --version       print version\n  --help          show this help\n");
}

// SUTRA_ADMIN_PASSWORD creates the account (as "admin") or resets a forgotten password. With no
// account, the browser's /setup page creates it, with the one-time code logged here.
void bootstrap_auth(sutra::server::Auth& auth, const std::string& host, std::uint16_t port) {
  if (const char* pw = std::getenv("SUTRA_ADMIN_PASSWORD"); pw && *pw) auth.set_password(pw);
  if (const auto code = auth.setup_code(); !code.empty())
    sutra::log::warn("no admin account yet: open http://{}:{}/setup and enter setup code {}",
                     host == "0.0.0.0" || host == "::" ? "localhost" : host, port, code);
}

int token(std::span<char*> args) {
  std::string data_dir = "./sutra-data", name, sub, id;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view a = args[i];
    if ((a == "--data" || a == "--name") && i + 1 < args.size()) {
      (a == "--data" ? data_dir : name) = args[++i];
    } else if (sub.empty()) {
      sub = a;
    } else if (sub == "revoke" && id.empty()) {
      id = a;
    } else {
      sub = "?";
    }
  }
  if (sub != "create" && sub != "list" && !(sub == "revoke" && !id.empty())) {
    std::fprintf(stderr,
                 "Usage: sutra token create [--name <n>] | list | revoke <id>  [--data <dir>]\n");
    return kExitUsage;
  }
  try {
    sutra::storage::Database db{data_dir, 1};
    auto& c = db.writer();
    if (sub == "create") {
      const auto [tid, tok] = sutra::server::Auth::create_token(c, name.empty() ? "cli" : name);
      std::fprintf(stderr, "token %s created; it is shown only once:\n", tid.c_str());
      std::printf("%s\n", tok.c_str());
    } else if (sub == "list") {
      for (const auto& line : sutra::server::Auth::list_tokens(c))
        std::printf("%s\n", line.c_str());
    } else if (!sutra::server::Auth::revoke_token(c, id)) {
      std::fprintf(stderr, "sutra token: no token %s\n", id.c_str());
      return 1;
    }
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra token: %s\n", e.what());
    return 1;
  }
}

// The fallback when email is not set up (#71): `sutra user reset-password [--data <dir>]`.
// Reads one line from stdin (not echoed on a terminal), so it also takes a pipe.
int user(std::span<char*> args) {
  std::string data_dir = "./sutra-data";
  bool ok = !args.empty() && std::string_view{args[0]} == "reset-password";
  for (std::size_t i = 1; ok && i < args.size(); ++i)
    ok = std::string_view{args[i]} == "--data" && i + 1 < args.size() &&
         (data_dir = args[++i], true);
  if (!ok) {
    std::fprintf(stderr, "Usage: sutra user reset-password [--data <dir>]\n");
    return kExitUsage;
  }
  termios t{};
  const bool tty = isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &t) == 0;
  if (tty) {
    std::fprintf(stderr, "New admin password: ");
    auto quiet = t;
    quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
  }
  std::string pw;
  std::getline(std::cin, pw);
  if (tty) {
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    std::fprintf(stderr, "\n");
  }
  try {
    sutra::storage::Database db{data_dir, 1};
    sutra::storage::Writer writer{db.writer()};
    sutra::server::Auth{db, writer}.set_password(pw);
    std::fprintf(stderr, "password set; every session is logged out\n");
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra user: %s\n", e.what());
    return 1;
  }
}

int serve(std::span<char*> args) {
  sutra::server::ServerOptions opts;
  sutra::server::Auth::Options auth_opts;
  std::string data_dir = "./sutra-data", log_format = "pretty", log_level = "info";
  int grace_s = 30;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view flag = args[i];
    if (i + 1 >= args.size()) {
      std::fprintf(stderr, "sutra: missing value for %s\n", args[i]);
      return kExitUsage;
    }
    const std::string_view value = args[++i];
    if (flag == "--host") {
      opts.host = value;
    } else if (flag == "--data") {
      data_dir = value;
    } else if (flag == "--log-format") {
      log_format = value;
    } else if (flag == "--log-level") {
      log_level = value;
    } else if (flag == "--trust-proxy-auth") {
      auth_opts.proxy_header = value;
    } else if (flag == "--trusted-proxy") {
      auth_opts.trusted_proxies.emplace_back(value);
    } else if (flag == "--shutdown-timeout") {
      const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), grace_s);
      if (ec != std::errc{} || end != value.data() + value.size() || grace_s < 0) {
        std::fprintf(stderr, "sutra: invalid shutdown timeout '%s'\n", args[i]);
        return kExitUsage;
      }
    } else if (flag == "--port") {
      const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), opts.port);
      if (ec != std::errc{} || end != value.data() + value.size() || opts.port == 0) {
        std::fprintf(stderr, "sutra: invalid port '%s'\n", args[i]);
        return kExitUsage;
      }
    } else {
      std::fprintf(stderr, "sutra: unknown option %s\n", args[i - 1]);
      return kExitUsage;
    }
  }
  if (!sutra::log::configure(log_format, log_level)) {
    std::fprintf(stderr, "sutra: invalid --log-format or --log-level\n");
    return kExitUsage;
  }
  // Startup: data dir + migrations, writer, node registry + executor, queue, recovery, triggers,
  // retention, HTTP. Shutdown runs back up that list; destructors finish it (writer drains and
  // checkpoints the WAL last).
  try {
    sutra::load_custom_nodes(std::filesystem::path{data_dir} / "custom-nodes");
    sutra::storage::Database db{data_dir};
    const auto key = sutra::security::load_master_key(data_dir);
    sutra::security::check_key(db.writer(), *key);
    sutra::storage::Writer writer{db.writer()};
    sutra::WorkerPool pool;
    sutra::server::Telemetry telemetry;
    sutra::Executor executor{pool, sutra::builtin_registry(), &writer,
                             [&](const sutra::Event& e) { telemetry.publish(e); }};
    sutra::security::OAuth2 oauth{db, writer, *key};
    sutra::DataTables tables{db, writer};
    executor.tables = &tables;
    executor.credentials = [&oauth](const std::string& id, std::string_view rejected) {
      return oauth.credential(id, rejected);
    };
    executor.load_workflow = [&db](const std::string& id) {
      auto r = db.read();
      auto s = r->query("SELECT definition_json FROM workflows WHERE id = ?");
      s.bind(id);
      if (!s.step()) throw std::runtime_error("workflow " + id + " not found");
      return sutra::parse_workflow(s.text(0));
    };
    sutra::server::Alerts alerts{db, &oauth};  // before queue: its runners call it
    sutra::ExecutionQueue queue{executor, &writer, {}};
    queue.on_finish = [&alerts](const sutra::Workflow& w, const sutra::ExecutionInfo& i,
                                const sutra::ExecutionResult& r) { alerts.finished(w, i, r); };
    executor.submit = [&queue](sutra::Workflow w, sutra::ExecutionRequest& r) {
      return queue.submit(std::move(w), r);
    };
    if (!auth_opts.proxy_header.empty() && auth_opts.trusted_proxies.empty())
      throw std::runtime_error("--trust-proxy-auth needs at least one --trusted-proxy");
    sutra::server::Auth auth{db, writer, auth_opts};
    bootstrap_auth(auth, opts.host, opts.port);
    std::optional<sutra::server::Api> api;
    api.emplace(db, writer, queue, &auth, key.get(), &oauth, &alerts);
    if (const auto n = api->recover())
      sutra::log::warn("{} execution(s) interrupted by the last shutdown", n);
    api->load_triggers();

    // Retention: at boot, then hourly.
    const auto env_num = [](const char* name, std::int64_t def) {
      const char* v = std::getenv(name);
      std::int64_t n = 0;
      const std::string_view sv = v ? v : "";
      const auto [end, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), n);
      return ec == std::errc{} && end == sv.data() + sv.size() && n > 0 ? n : def;
    };
    const std::chrono::days max_age{env_num("SUTRA_EXECUTIONS_MAX_AGE_DAYS", 14)};
    const auto max_count = env_num("SUTRA_EXECUTIONS_MAX_COUNT", 10000);
    std::jthread pruner{[&](std::stop_token stop) {
      std::mutex mu;
      std::condition_variable_any cv;
      std::unique_lock lock{mu};
      do {
        try {
          const auto now =
              std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
          if (const auto n = api->prune(now, max_age, max_count))
            sutra::log::info("pruned {} execution(s)", n);
        } catch (const std::exception& e) {
          sutra::log::error("pruning failed: {}", e.what());
        }
      } while (!cv.wait_for(lock, stop, std::chrono::hours{1}, [] { return false; }) &&
               !stop.stop_requested());
    }};
    opts.api = &*api;
    opts.queue = &queue;
    opts.writer = &writer;
    opts.db = &db;
    opts.telemetry = &telemetry;
    const int code = sutra::server::run_server(opts);  // HTTP stopped
    pruner = {};                                       // request_stop + join
    api.reset();                                       // scheduler and webhook routes gone
    if (const auto n = queue.drain(std::chrono::seconds{grace_s}))
      sutra::log::warn("canceling {} execution(s) still running after {} s", n, grace_s);
    return code;  // ~queue cancels them, ~writer drains and checkpoints
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra: %s\n", e.what());
    return 1;
  }
}

int validate(std::span<char*> args) {
  const char* file = nullptr;
  bool json = false, manifest = false;
  for (const std::string_view a : args) {
    if (a == "--json") {
      json = true;
    } else if (a == "--manifest") {
      manifest = true;
    } else if (!file && !a.starts_with("-")) {
      file = a.data();
    } else {
      std::fprintf(stderr, "sutra validate: unexpected argument %s\n", a.data());
      return kExitUsage;
    }
  }
  if (!file) {
    std::fprintf(stderr, "Usage: sutra validate [--manifest] <file.json> [--json]\n");
    return kExitUsage;
  }
  std::ifstream in{file, std::ios::binary};
  if (!in) {
    std::fprintf(stderr, "sutra validate: cannot read %s\n", file);
    return 1;
  }
  const std::string text{std::istreambuf_iterator<char>{in}, {}};
  std::vector<sutra::Diagnostic> diags;
  if (!manifest) {
    diags = sutra::validate_workflow(text);
  } else {
    try {
      (void)sutra::manifest_spec(nlohmann::json::parse(text));
    } catch (const std::exception& e) {  // parse_error or invalid_argument
      diags.push_back({sutra::Diagnostic::Severity::Error, "", e.what()});
    }
  }
  const bool ok = !sutra::has_errors(diags);

  if (json) {
    const nlohmann::json out = {{"valid", ok}, {"diagnostics", sutra::diagnostics_json(diags)}};
    std::printf("%s\n", out.dump(2).c_str());
  } else {
    for (const auto& d : diags)
      std::printf("%s: %s: %s%s%s\n", file,
                  d.severity == sutra::Diagnostic::Severity::Error ? "error" : "warning",
                  d.path.c_str(), d.path.empty() ? "" : ": ", d.message.c_str());
    if (ok) std::printf("%s: ok\n", file);
  }
  return ok ? 0 : 1;
}

std::optional<std::string> read_file(const std::string& path) {
  std::ifstream in{path, std::ios::binary};
  if (!in) return std::nullopt;
  return std::string{std::istreambuf_iterator<char>{in}, {}};
}

// One port: its items' JSON. Several: {port: items}.
nlohmann::json outputs_json(const sutra::Outputs& out) {
  const auto list = [](const sutra::Items& items) {
    auto a = nlohmann::json::array();
    for (const auto& i : items) a.push_back(i.json);
    return a;
  };
  if (out.size() == 1) return list(out.begin()->second);
  auto o = nlohmann::json::object();
  for (const auto& [port, items] : out) o[port] = list(items);
  return o;
}

int run(std::span<char*> args) {
  constexpr int kExitFailed = 1, kExitInvalid = 2;
  std::string file, data_dir = "./sutra-data", output = "pretty", input_file, node_name;
  bool persist = true;
  int timeout_s = 0;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view a = args[i];
    if (a == "--no-persist") {
      persist = false;
      continue;
    }
    if (!a.starts_with("-") && file.empty()) {
      file = a;
      continue;
    }
    if (!a.starts_with("--") || i + 1 >= args.size()) {
      std::fprintf(stderr, "sutra run: unexpected argument %s\n", args[i]);
      return kExitUsage;
    }
    const std::string_view v = args[++i];
    if (a == "--data") {
      data_dir = v;
    } else if (a == "--input") {
      input_file = v;
    } else if (a == "--node") {
      node_name = v;
    } else if (a == "--ca-file") {
      sutra::set_http_ca_file(std::string{v});
    } else if (a == "--output" && (v == "json" || v == "pretty" || v == "none")) {
      output = v;
    } else if (a == "--timeout") {
      const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), timeout_s);
      if (ec != std::errc{} || end != v.data() + v.size() || timeout_s <= 0) {
        std::fprintf(stderr, "sutra run: invalid timeout '%s'\n", args[i]);
        return kExitUsage;
      }
    } else {
      std::fprintf(stderr, "sutra run: bad option %s %s\n", args[i - 1], args[i]);
      return kExitUsage;
    }
  }
  if (file.empty()) {
    std::fprintf(stderr, "Usage: sutra run <workflow.json> [options]\n");
    return kExitUsage;
  }

  const auto text = read_file(file);
  if (!text) {
    std::fprintf(stderr, "sutra run: cannot read %s\n", file.c_str());
    return kExitInvalid;
  }
  sutra::Workflow wf;
  try {
    wf = sutra::parse_workflow(*text);
  } catch (const sutra::WorkflowError& e) {
    std::fprintf(stderr, "%s: error: %s\n", file.c_str(), e.what());
    return kExitInvalid;
  }
  try {
    sutra::load_custom_nodes(std::filesystem::path{data_dir} / "custom-nodes");
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra run: %s\n", e.what());
    return kExitInvalid;
  }
  const auto diags = sutra::validate(wf);
  for (const auto& d : diags)
    std::fprintf(stderr, "%s: %s: %s%s%s\n", file.c_str(),
                 d.severity == sutra::Diagnostic::Severity::Error ? "error" : "warning",
                 d.path.c_str(), d.path.empty() ? "" : ": ", d.message.c_str());
  if (sutra::has_errors(diags)) return kExitInvalid;
  if (!node_name.empty() && !wf.node_by_name(node_name)) {
    std::fprintf(stderr, "sutra run: no node named \"%s\"\n", node_name.c_str());
    return kExitUsage;
  }
  // ponytail: runs from the first trigger; a --trigger flag when workflows have several.
  const auto trigger = std::ranges::find_if(wf.nodes, [](const sutra::Node& n) {
    const auto* t = sutra::builtin_node_type(n.type);
    return t && t->trigger;
  });

  // The trigger emits --input's items, or one empty item.
  sutra::Items items{sutra::Item{}};
  if (!input_file.empty()) {
    const auto in = read_file(input_file);
    auto j = nlohmann::json::parse(in.value_or(""), nullptr, false);
    if (j.is_object()) j = nlohmann::json::array({std::move(j)});
    if (!j.is_array() || !std::ranges::all_of(j, &nlohmann::json::is_object)) {
      std::fprintf(stderr, "sutra run: %s: want a JSON object or array of objects\n",
                   input_file.c_str());
      return kExitInvalid;
    }
    items.clear();
    for (auto& o : j) {
      items.emplace_back();
      items.back().json = std::move(o);
    }
  }

  // Blocked before any thread starts, so only the watcher below sees them. Default disposition
  // first: an ignored signal (sh starts background jobs with SIGINT ignored) is never queued.
  std::signal(SIGINT, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  sigset_t sigs;
  sigemptyset(&sigs);
  sigaddset(&sigs, SIGINT);
  sigaddset(&sigs, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &sigs, nullptr);

  try {
    std::optional<sutra::storage::Database> db;
    std::optional<sutra::storage::Writer> writer;
    if (persist) {
      db.emplace(data_dir);
      writer.emplace(db->writer());
    }
    sutra::WorkerPool pool;
    sutra::Executor executor{
        pool, sutra::builtin_registry(), writer ? &*writer : nullptr, [&](const sutra::Event& e) {
          const auto* n = wf.node(e.node_id);
          if (!n) return;
          if (e.type == "NODE_FAILED")
            std::fprintf(stderr, "x %s: %s\n", n->name.c_str(), e.data.value("error", "").c_str());
          else if (e.type == "NODE_COMPLETED")
            std::fprintf(stderr, "%s %s (%s, %d items)\n",
                         e.data["status"] == "SUCCESS" ? "+" : "-", n->name.c_str(),
                         e.data.value("status", "").c_str(), e.data.value("items", 0));
        }};
    std::optional<sutra::DataTables> tables;
    if (persist) executor.tables = &tables.emplace(*db, *writer);
    // No stored workflows here: executeWorkflow's workflowId is a file next to this one.
    executor.load_workflow =
        [dir = std::filesystem::path{file}.parent_path()](const std::string& id) {
          const auto sub = read_file((dir / id).string());
          if (!sub) throw std::runtime_error("workflow file " + (dir / id).string() + " not found");
          return sutra::parse_workflow(*sub);
        };

    // First SIGINT/SIGTERM (or --timeout) cancels; a second signal exits at once.
    std::stop_source cancel;
    std::atomic<int> signalled = 0;
    std::atomic<bool> timed_out = false;
    std::jthread watcher{[&](std::stop_token done) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{timeout_s};
      const timespec tick{0, 100'000'000};
      while (!done.stop_requested()) {
        if (const int s = sigtimedwait(&sigs, nullptr, &tick); s > 0) {
          if (signalled) std::_Exit(128 + s);
          signalled = s;
          std::fprintf(stderr, "sutra run: %s, stopping\n",
                       s == SIGINT ? "interrupted" : "terminated");
          cancel.request_stop();
        }
        if (timeout_s > 0 && !timed_out && std::chrono::steady_clock::now() >= deadline) {
          timed_out = true;
          cancel.request_stop();
        }
      }
    }};

    const auto result =
        executor.run(wf,
                     {.info = {.id = "", .workflow_id = "", .mode = "cli", .workflow_name = ""},
                      .start = trigger->id,
                      .trigger_items = std::move(items),
                      .pinned = {},
                      .respond = {}},
                     cancel.get_token());
    watcher.request_stop();
    watcher.join();

    if (signalled) return 128 + signalled;
    if (timed_out) {
      std::fprintf(stderr, "sutra run: timed out after %d s\n", timeout_s);
      return kExitFailed;
    }
    if (result.status != "SUCCESS") {
      std::fprintf(stderr, "sutra run: %s: %s\n", result.status.c_str(), result.error.c_str());
      return kExitFailed;
    }
    const sutra::NodeRun* shown = nullptr;
    if (!node_name.empty()) {
      const auto it = result.nodes.find(wf.node_by_name(node_name)->id);
      if (it != result.nodes.end()) shown = &it->second;
    } else {
      for (const auto& [id, nr] : result.nodes)
        if (nr.status == "SUCCESS" && (!shown || nr.finished >= shown->finished)) shown = &nr;
    }
    if (output != "none") {
      const auto j = shown ? outputs_json(shown->outputs) : nlohmann::json::array();
      std::printf("%s\n", j.dump(output == "pretty" ? 2 : -1).c_str());
    }
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra run: %s\n", e.what());
    return kExitFailed;
  }
}

// export and import. ponytail: one parser for both; flags only valid for the other are ignored.
int backup(std::string_view cmd, std::span<char*> args) {
  std::string data_dir = "./sutra-data", out_file, workflow, pass_file, file;
  bool all = false, creds = false;
  auto conflict = sutra::security::OnConflict::Fail;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view a = args[i];
    std::string* value = a == "--data"              ? &data_dir
                         : a == "-o"                ? &out_file
                         : a == "--workflow"        ? &workflow
                         : a == "--passphrase-file" ? &pass_file
                                                    : nullptr;
    if (value && i + 1 < args.size()) {
      *value = args[++i];
    } else if (a == "--all") {
      all = true;
    } else if (a == "--include-credentials") {
      creds = true;
    } else if (a == "--overwrite") {
      conflict = sutra::security::OnConflict::Overwrite;
    } else if (a == "--skip-existing") {
      conflict = sutra::security::OnConflict::Skip;
    } else if (cmd == "import" && file.empty() && !a.starts_with("-")) {
      file = a;
    } else {
      std::fprintf(stderr, "sutra %.*s: unexpected argument %s\n", static_cast<int>(cmd.size()),
                   cmd.data(), args[i]);
      return kExitUsage;
    }
  }
  if (cmd == "export" ? all == !workflow.empty() || creds == pass_file.empty() : file.empty()) {
    std::fprintf(stderr, cmd == "export"
                             ? "Usage: sutra export (--all | --workflow <id>) [-o <file>] "
                               "[--include-credentials --passphrase-file <f>]\n"
                             : "Usage: sutra import <file> [--overwrite | --skip-existing] "
                               "[--passphrase-file <f>]\n");
    return kExitUsage;
  }
  try {
    std::string pass;
    if (!pass_file.empty()) {
      pass = read_file(pass_file).value_or("");
      while (!pass.empty() && (pass.back() == '\n' || pass.back() == '\r')) pass.pop_back();
      if (pass.empty()) throw std::runtime_error("empty or unreadable " + pass_file);
    }
    sutra::storage::Database db{data_dir, 1};
    if (cmd == "export") {
      std::unique_ptr<sutra::security::MasterKey> key;
      if (creds) {
        key = sutra::security::load_master_key(data_dir);
        sutra::security::check_key(db.writer(), *key);
      }
      const auto j = sutra::security::export_backup(db.writer(), key.get(), pass, workflow);
      const auto text = j.dump(2) + "\n";
      if (out_file.empty()) {
        std::fwrite(text.data(), 1, text.size(), stdout);
      } else if (!(std::ofstream{out_file, std::ios::binary} << text)) {
        throw std::runtime_error("cannot write " + out_file);
      }
      std::fprintf(stderr, "exported %zu workflow(s)%s\n", j["workflows"].size(),
                   creds ? " and credentials" : ", credentials stripped");
      return 0;
    }
    const auto text = read_file(file);
    if (!text) throw std::runtime_error("cannot read " + file);
    const auto key = sutra::security::load_master_key(data_dir);
    sutra::security::check_key(db.writer(), *key);
    const auto st = sutra::security::import_backup(db.writer(), *key, nlohmann::json::parse(*text),
                                                   pass, conflict);
    std::fprintf(stderr, "imported %d workflow(s), %d credential(s); skipped %d\n", st.workflows,
                 st.credentials, st.skipped);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra %.*s: %s\n", static_cast<int>(cmd.size()), cmd.data(), e.what());
    return 1;
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::span<char*> args{argv + 1, static_cast<std::size_t>(argc - 1)};
  if (args.empty()) {
    usage(stderr);
    return kExitUsage;
  }
  const std::string_view cmd = args[0];
  if (cmd == "--help" || cmd == "-h" || cmd == "help") {
    usage(stdout);
    return 0;
  }
  if (cmd == "--version") {
    std::printf("sutra %s (%s)\n", SUTRA_VERSION, SUTRA_GIT_SHA);
    return 0;
  }
  if (cmd == "serve") return serve(args.subspan(1));
  if (cmd == "validate") return validate(args.subspan(1));
  if (cmd == "run") return run(args.subspan(1));
  if (cmd == "export" || cmd == "import") return backup(cmd, args.subspan(1));
  if (cmd == "token") return token(args.subspan(1));
  if (cmd == "user") return user(args.subspan(1));
  if (cmd == "node-types") {
    std::printf("%s\n", sutra::builtin_registry().schemas().dump(2).c_str());
    return 0;
  }
  if (cmd == "keygen") {
    std::printf("%s\n", sutra::security::keygen().c_str());
    return 0;
  }
  std::fprintf(stderr, "sutra: unknown command '%s'\n\n", args[0]);
  usage(stderr);
  return kExitUsage;
}
