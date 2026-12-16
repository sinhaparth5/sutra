#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

namespace sutra {

// A Prometheus histogram with fixed buckets; observe() is lock-free.
// ponytail: sum is an atomic double CAS loop; fine at node/commit rates.
template <std::size_t N>
class Histogram {
 public:
  explicit constexpr Histogram(std::array<double, N> bounds) : bounds_(bounds) {}
  void observe(double v) {
    for (std::size_t i = 0; i < N; ++i)
      if (v <= bounds_[i]) ++buckets_[i];  // cumulative, as exposed
    ++count_;
    for (double s = sum_.load(); !sum_.compare_exchange_weak(s, s + v);) {
    }
  }
  // HELP/TYPE header plus _bucket/_sum/_count lines.
  void render(std::string& out, std::string_view name, std::string_view help) const {
    out += std::format("# HELP {0} {1}\n# TYPE {0} histogram\n", name, help);
    for (std::size_t i = 0; i < N; ++i)
      out += std::format("{}_bucket{{le=\"{}\"}} {}\n", name, bounds_[i], buckets_[i].load());
    out += std::format("{0}_bucket{{le=\"+Inf\"}} {1}\n{0}_sum {2}\n{0}_count {1}\n", name,
                       count_.load(), sum_.load());
  }

 private:
  std::array<double, N> bounds_;
  std::array<std::atomic<std::uint64_t>, N> buckets_{};
  std::atomic<std::uint64_t> count_{0};
  std::atomic<double> sum_{0};
};

// Process-wide counters the hot paths bump; /metrics reads them (server/health.hpp).
struct Metrics {
  Histogram<10> node_seconds{{0.001, 0.005, 0.01, 0.05, 0.1, 0.5, 1, 5, 30, 120}};
  Histogram<8> commit_seconds{{0.0005, 0.001, 0.005, 0.01, 0.05, 0.1, 0.5, 2}};
  Histogram<8> batch_ops{{1, 2, 5, 10, 50, 100, 500, 1024}};

  void webhook(unsigned status) {
    const std::scoped_lock lock{mu};
    ++webhooks[status];
  }
  std::map<unsigned, std::uint64_t> webhook_counts() const {
    const std::scoped_lock lock{mu};
    return webhooks;
  }

 private:
  mutable std::mutex mu;
  std::map<unsigned, std::uint64_t> webhooks;
};

inline Metrics& metrics() {
  static Metrics m;
  return m;
}

}  // namespace sutra
