#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

#include "storage/db.hpp"

namespace sutra::storage {

struct Backpressure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// The only thread that writes. Ops are queued (bounded MPSC) and committed in batches: block for
// the first op, then gather up to max_batch ops or batch_window, whichever comes first, into one
// BEGIN IMMEDIATE ... COMMIT. If any op throws, the batch is rolled back and its ops re-run one by
// one, so only the bad op fails. A full queue blocks producers up to enqueue_timeout, then throws
// Backpressure. Destruction stops intake, drains the queue and checkpoints the WAL.
//
// Takes over `conn` (Database::writer()): nothing else may touch it while the Writer lives.
class Writer {
 public:
  struct Options {
    std::size_t capacity = 8192;
    std::size_t max_batch = 1024;
    std::chrono::milliseconds batch_window{5};
    std::chrono::milliseconds enqueue_timeout{1000};
  };

  explicit Writer(Connection& conn) : Writer(conn, Options{}) {}
  Writer(Connection& conn, Options opts);
  ~Writer();
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

  // Fire-and-forget. A failing op is reported on stderr.
  template <class F>
  void post(F f) {
    enqueue({[f = std::move(f)](Connection& c) mutable { f(c); }, nullptr});
  }

  // The future resolves with f's result once its transaction commits, or with its exception.
  template <class F>
  auto submit(F f) {
    using R = std::invoke_result_t<F&, Connection&>;
    struct State {
      std::promise<R> p;
      std::conditional_t<std::is_void_v<R>, bool, std::optional<R>> v{};
    };
    auto st = std::make_shared<State>();
    auto fut = st->p.get_future();
    enqueue({[f = std::move(f), st](Connection& c) mutable {
               if constexpr (std::is_void_v<R>)
                 f(c);
               else
                 st->v = f(c);
             },
             [st](std::exception_ptr e) {
               if (e)
                 st->p.set_exception(e);
               else if constexpr (std::is_void_v<R>)
                 st->p.set_value();
               else
                 st->p.set_value(std::move(*st->v));
             }});
    return fut;
  }

  std::size_t depth() const;
  std::chrono::system_clock::time_point last_commit() const {
    return std::chrono::system_clock::time_point{
        std::chrono::system_clock::duration{last_commit_.load()}};
  }

 private:
  struct Op {
    std::move_only_function<void(Connection&)> run;
    std::move_only_function<void(std::exception_ptr)> done;  // null for post()
  };
  void enqueue(Op op);
  void loop();
  void commit(std::vector<Op>& batch);

  Connection& conn_;
  Options opts_;
  mutable std::mutex mu_;
  std::condition_variable not_empty_, not_full_;
  std::deque<Op> q_;
  bool stopping_ = false;
  std::atomic<std::chrono::system_clock::rep> last_commit_{0};
  std::jthread thread_;  // last: starts after everything above is ready
};

}  // namespace sutra::storage
