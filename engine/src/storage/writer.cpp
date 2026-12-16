#include "storage/writer.hpp"

#include "core/log.hpp"
#include "core/metrics.hpp"

namespace sutra::storage {
namespace {

void rollback(Connection& c) {
  try {
    c.exec("ROLLBACK");
  } catch (const Error&) {  // SQLite may already have rolled back on its own
  }
}

void finish(auto& op, std::exception_ptr e) {
  if (op.done) {
    op.done(e);
  } else if (e) {
    try {
      std::rethrow_exception(e);
    } catch (const std::exception& ex) {
      log::error("write failed: {}", ex.what());
    } catch (...) {
      log::error("write failed");
    }
  }
}

}  // namespace

Writer::Writer(Connection& conn, Options opts)
    : conn_(conn), opts_(opts), thread_([this] { loop(); }) {}

Writer::~Writer() {
  {
    const std::lock_guard lock{mu_};
    stopping_ = true;
  }
  not_empty_.notify_all();
  not_full_.notify_all();
  thread_.join();
}

std::size_t Writer::depth() const {
  const std::lock_guard lock{mu_};
  return q_.size();
}

void Writer::enqueue(Op op) {
  {
    std::unique_lock lock{mu_};
    if (!not_full_.wait_for(lock, opts_.enqueue_timeout,
                            [&] { return stopping_ || q_.size() < opts_.capacity; }))
      throw Backpressure{"storage: write queue full"};
    if (stopping_) throw Backpressure{"storage: writer is shutting down"};
    q_.push_back(std::move(op));
  }
  not_empty_.notify_one();
}

void Writer::loop() {
  std::vector<Op> batch;
  batch.reserve(opts_.max_batch);
  for (;;) {
    {
      std::unique_lock lock{mu_};
      not_empty_.wait(lock, [&] { return stopping_ || !q_.empty(); });
      if (q_.empty()) break;  // stopping and drained
      const auto deadline = std::chrono::steady_clock::now() + opts_.batch_window;
      for (;;) {
        while (!q_.empty() && batch.size() < opts_.max_batch) {
          batch.push_back(std::move(q_.front()));
          q_.pop_front();
        }
        if (batch.size() >= opts_.max_batch || stopping_ ||
            !not_empty_.wait_until(lock, deadline, [&] { return stopping_ || !q_.empty(); }))
          break;
      }
    }
    not_full_.notify_all();
    commit(batch);
    batch.clear();
  }
  try {
    conn_.exec("PRAGMA wal_checkpoint(TRUNCATE)");
  } catch (const Error& e) {
    log::error("wal checkpoint failed: {}", e.what());
  }
}

void Writer::commit(std::vector<Op>& batch) {
  const auto t0 = std::chrono::steady_clock::now();
  metrics().batch_ops.observe(static_cast<double>(batch.size()));
  const struct Timed {  // commit latency, either way out
    std::chrono::steady_clock::time_point t0;
    ~Timed() {
      metrics().commit_seconds.observe(
          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
  } timed{t0};
  try {
    conn_.exec("BEGIN IMMEDIATE");
    for (auto& op : batch) op.run(conn_);
    conn_.exec("COMMIT");
  } catch (...) {
    rollback(conn_);
    // Isolate the failure: one transaction per op.
    for (auto& op : batch) {
      std::exception_ptr err;
      try {
        conn_.exec("BEGIN IMMEDIATE");
        op.run(conn_);
        conn_.exec("COMMIT");
      } catch (...) {
        err = std::current_exception();
        rollback(conn_);
      }
      finish(op, err);
    }
    last_commit_ = std::chrono::system_clock::now().time_since_epoch().count();
    return;
  }
  last_commit_ = std::chrono::system_clock::now().time_since_epoch().count();
  for (auto& op : batch) finish(op, nullptr);
}

}  // namespace sutra::storage
