#include "core/log.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>

#include <nlohmann/json.hpp>

namespace sutra::log {
namespace {

constexpr std::array<std::string_view, 4> kNames = {"debug", "info", "warn", "error"};
std::atomic<Level> g_level = Level::info;
std::atomic<bool> g_json = false;

}  // namespace

bool configure(std::string_view format, std::string_view level) {
  if (format != "pretty" && format != "json") return false;
  for (std::size_t i = 0; i < kNames.size(); ++i)
    if (kNames[i] == level) {
      g_level = static_cast<Level>(i);
      g_json = format == "json";
      return true;
    }
  return false;
}

bool enabled(Level l) { return l >= g_level.load(std::memory_order_relaxed); }

void write(Level l, std::string_view msg) {
  const auto ts = std::format(
      "{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
  const auto name = kNames[static_cast<std::size_t>(l)];
  std::string line;
  if (g_json)
    line = nlohmann::json{{"ts", ts}, {"level", name}, {"msg", msg}}.dump(
               -1, ' ', false, nlohmann::json::error_handler_t::replace) +
           '\n';
  else
    line = std::format("{} {:<5} {}\n", ts, name, msg);
  // One call, so lines from different threads don't interleave.
  std::fwrite(line.data(), 1, line.size(), stderr);
}

}  // namespace sutra::log
