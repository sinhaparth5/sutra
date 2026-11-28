#include <charconv>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "core/validate.hpp"
#include "server/http_server.hpp"
#include "storage/db.hpp"

namespace {

constexpr int kExitUsage = 64;  // EX_USAGE
constexpr int kExitNotImplemented = 2;

struct Command {
  std::string_view name, help;
};

constexpr Command kCommands[] = {
    {"serve", "Start the HTTP server, scheduler and editor UI"},
    {"run", "Run a workflow file once and print the result"},
    {"validate", "Check a workflow file for errors"},
    {"keygen", "Generate a master key for the credential vault"},
    {"export", "Export workflows from the data directory"},
};

void usage(std::FILE* out) {
  std::fprintf(out, "Usage: sutra <command> [options]\n\nCommands:\n");
  for (const auto& c : kCommands)
    std::fprintf(out, "  %-10.*s %.*s\n", static_cast<int>(c.name.size()), c.name.data(),
                 static_cast<int>(c.help.size()), c.help.data());
  std::fprintf(out,
               "\nserve options:\n"
               "  --host <addr>   bind address (default 127.0.0.1)\n"
               "  --port <n>      port (default 8080)\n"
               "  --data <dir>    data directory (default ./sutra-data)\n"
               "\nvalidate <file> [--json]\n"
               "  exit 0 valid, 1 invalid, 64 usage\n"
               "\n  --version       print version\n  --help          show this help\n");
}

int serve(std::span<char*> args) {
  sutra::server::ServerOptions opts;
  std::string data_dir = "./sutra-data";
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
  try {
    // ponytail: only creates/migrates the DB for now; the server takes it in #41.
    const sutra::storage::Database db{data_dir};
    return sutra::server::run_server(opts);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sutra: %s\n", e.what());
    return 1;
  }
}

int validate(std::span<char*> args) {
  const char* file = nullptr;
  bool json = false;
  for (const std::string_view a : args) {
    if (a == "--json") {
      json = true;
    } else if (!file && !a.starts_with("-")) {
      file = a.data();
    } else {
      std::fprintf(stderr, "sutra validate: unexpected argument %s\n", a.data());
      return kExitUsage;
    }
  }
  if (!file) {
    std::fprintf(stderr, "Usage: sutra validate <workflow.json> [--json]\n");
    return kExitUsage;
  }
  std::ifstream in{file, std::ios::binary};
  if (!in) {
    std::fprintf(stderr, "sutra validate: cannot read %s\n", file);
    return 1;
  }
  const std::string text{std::istreambuf_iterator<char>{in}, {}};
  const auto diags = sutra::validate_workflow(text);
  const bool ok = !sutra::has_errors(diags);

  if (json) {
    nlohmann::json out = {{"valid", ok}, {"diagnostics", nlohmann::json::array()}};
    for (const auto& d : diags)
      out["diagnostics"].push_back(
          {{"severity", d.severity == sutra::Diagnostic::Severity::Error ? "error" : "warning"},
           {"path", d.path},
           {"message", d.message}});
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
  for (const auto& c : kCommands) {
    if (c.name == cmd) {
      std::fprintf(stderr, "sutra %s: not implemented yet\n", args[0]);
      return kExitNotImplemented;
    }
  }
  std::fprintf(stderr, "sutra: unknown command '%s'\n\n", args[0]);
  usage(stderr);
  return kExitUsage;
}
