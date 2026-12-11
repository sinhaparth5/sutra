#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

extern char** environ;

namespace sutra {
namespace {

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kDefaultMaxBytes = 10 << 20;
constexpr auto kGrace = std::chrono::seconds{2};

struct Fd {
  int fd = -1;
  Fd() = default;
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  ~Fd() { close(); }
  void close() {
    if (fd >= 0) ::close(fd);
    fd = -1;
  }
};

// Child end blocking, parent end non-blocking; both close-on-exec (dup2 clears it in the child).
void make_pipe(Fd& r, Fd& w, bool parent_reads) {
  int p[2];
  if (::pipe2(p, O_CLOEXEC) != 0) throw std::runtime_error(std::string{"pipe: "} + strerror(errno));
  r.fd = p[0];
  w.fd = p[1];
  const int mine = parent_reads ? r.fd : w.fd;
  ::fcntl(mine, F_SETFL, ::fcntl(mine, F_GETFL) | O_NONBLOCK);
}

struct Stream {
  Fd fd;
  std::string data;
  std::size_t cap = 0;
  bool truncated = false;

  // Reads what is available now; past the cap it keeps reading and discards, so the child
  // never blocks on a full pipe.
  void drain() {
    char buf[65536];
    while (fd.fd >= 0) {
      const ssize_t n = ::read(fd.fd, buf, sizeof buf);
      if (n > 0) {
        const auto take = std::min(static_cast<std::size_t>(n), cap - data.size());
        data.append(buf, take);
        truncated |= take < static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        if (n == 0 || errno != EAGAIN) fd.close();
        return;
      }
    }
  }
};

std::string text(const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); }

std::vector<char*> c_strs(std::vector<std::string>& v) {
  std::vector<char*> out;
  for (auto& s : v) out.push_back(s.data());
  out.push_back(nullptr);
  return out;
}

std::vector<std::string> environment(const json& p) {
  std::map<std::string, std::string> env;
  if (p.value("envMode", "merge") != "replace") {
    for (char** e = environ; *e; ++e) {
      const std::string_view kv{*e};
      const auto eq = kv.find('=');
      if (eq != std::string_view::npos) env[std::string{kv.substr(0, eq)}] = kv.substr(eq + 1);
    }
  }
  for (const json obj = p.value("env", json::object()); const auto& [k, v] : obj.items()) {
    if (v.is_null()) {
      env.erase(k);
    } else {
      env[k] = text(v);
    }
  }
  std::vector<std::string> out;
  for (const auto& [k, v] : env) out.push_back(k + "=" + v);
  return out;
}

// Blocks SIGPIPE on this thread while we write the child's stdin, so a child that exits early
// gives EPIPE instead of killing the process; any SIGPIPE that came in is consumed.
struct NoSigpipe {
  sigset_t set{}, old{};
  NoSigpipe() {
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &set, &old);
  }
  ~NoSigpipe() {
    const timespec zero{};
    while (sigtimedwait(&set, nullptr, &zero) > 0) {
    }
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
  }
};

json run(const json& p, std::stop_token stop) {
  const auto command = p.value("command", "");
  if (command.empty()) throw std::runtime_error("command is required");
  std::vector<std::string> argv;
  if (p.value("shell", false)) {
    argv = {"/bin/sh", "-c", command, "sh"};  // args become $1, $2, ...
  } else {
    argv = {command};
  }
  for (const auto& a : p.value("args", json::array())) argv.push_back(text(a));
  auto envs = environment(p);
  const auto cap = p.value("maxOutputBytes", kDefaultMaxBytes);
  const json stdin_v = p.value("stdin", json{});
  const std::string input = stdin_v.is_null() ? "" : text(stdin_v);
  const auto cwd = p.value("cwd", "");

  Fd in_r, in_w;
  Stream out, err;
  out.cap = err.cap = cap;
  Fd out_w, err_w;
  if (!stdin_v.is_null()) make_pipe(in_r, in_w, false);
  make_pipe(out.fd, out_w, true);
  make_pipe(err.fd, err_w, true);

  posix_spawn_file_actions_t fa;
  posix_spawnattr_t at;
  posix_spawn_file_actions_init(&fa);
  posix_spawnattr_init(&at);
  if (stdin_v.is_null()) {
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  } else {
    posix_spawn_file_actions_adddup2(&fa, in_r.fd, 0);
  }
  posix_spawn_file_actions_adddup2(&fa, out_w.fd, 1);
  posix_spawn_file_actions_adddup2(&fa, err_w.fd, 2);
  if (!cwd.empty()) posix_spawn_file_actions_addchdir_np(&fa, cwd.c_str());
  sigset_t none, pipe;
  sigemptyset(&none);
  sigemptyset(&pipe);
  sigaddset(&pipe, SIGPIPE);
  posix_spawnattr_setsigmask(&at, &none);
  posix_spawnattr_setsigdefault(&at, &pipe);
  posix_spawnattr_setpgroup(&at, 0);  // own group, so a kill reaches grandchildren
  posix_spawnattr_setflags(&at,
                           POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  const auto args = c_strs(argv);
  const auto envp = c_strs(envs);
  pid_t pid = 0;
  const auto start = Clock::now();
  const int rc = posix_spawnp(&pid, args[0], &fa, &at, args.data(), envp.data());
  posix_spawn_file_actions_destroy(&fa);
  posix_spawnattr_destroy(&at);
  if (rc != 0) throw std::runtime_error("cannot run '" + argv[0] + "': " + strerror(rc));
  in_r.close();
  out_w.close();
  err_w.close();

  std::size_t written = 0;
  std::optional<Clock::time_point> term;
  bool killed = false;
  {
    const NoSigpipe guard;
    if (input.empty()) in_w.close();
    for (;;) {
      if (stop.stop_requested() && !term) {
        ::kill(-pid, SIGTERM);
        term = Clock::now();
      }
      if (term && !killed && Clock::now() - *term >= kGrace) {
        ::kill(-pid, SIGKILL);
        killed = true;
      }
      pollfd fds[3];
      nfds_t n = 0;
      if (in_w.fd >= 0) fds[n++] = {in_w.fd, POLLOUT, 0};
      if (out.fd.fd >= 0) fds[n++] = {out.fd.fd, POLLIN, 0};
      if (err.fd.fd >= 0) fds[n++] = {err.fd.fd, POLLIN, 0};
      // ponytail: 20 ms tick to notice exit and stop; pidfd + eventfd if idle wakeups matter.
      ::poll(fds, n, 20);
      if (in_w.fd >= 0) {
        const ssize_t w = ::write(in_w.fd, input.data() + written, input.size() - written);
        if (w > 0) written += static_cast<std::size_t>(w);
        if (written == input.size() || (w < 0 && errno != EAGAIN && errno != EINTR)) in_w.close();
      }
      out.drain();
      err.drain();
      siginfo_t si{};
      if (::waitid(P_PID, static_cast<id_t>(pid), &si, WEXITED | WNOHANG | WNOWAIT) == 0 &&
          si.si_pid == pid)
        break;
    }
  }
  // The exited child still holds its pid as our group id until reaped: sweep the group first.
  if (term) ::kill(-pid, SIGKILL);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  out.drain();  // what the child wrote just before exiting
  err.drain();

  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
  return {{"stdout", std::move(out.data)},
          {"stderr", std::move(err.data)},
          {"exitCode", WIFEXITED(status) ? json(WEXITSTATUS(status)) : json{}},
          {"signal", WIFSIGNALED(status) ? json(WTERMSIG(status)) : json{}},
          {"durationMs", ms.count()},
          {"truncated", out.truncated || err.truncated}};
}

}  // namespace

Outputs execute_command(NodeContext& ctx, std::stop_token stop) {
  if (const char* off = std::getenv("SUTRA_DISABLE_EXECUTE_COMMAND");
      off && std::string{off} == "1")
    throw std::runtime_error("executeCommand is disabled (SUTRA_DISABLE_EXECUTE_COMMAND=1)");
  Outputs out{{"main", {}}};
  if (ctx.inputs.empty()) return out;
  const auto& in = ctx.inputs[0];
  expr::Resolver r{{}, stop};
  for (std::size_t i = 0; i < in.size() && !stop.stop_requested(); ++i) {
    Item o;
    o.json = run(r.resolve(ctx.parameters, in[i].json, i), stop);
    o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
    out["main"].push_back(std::move(o));
  }
  return out;
}

}  // namespace sutra
