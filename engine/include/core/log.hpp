#pragma once

#include <format>
#include <string_view>
#include <utility>

// Daemon logs on stderr, one line per entry: pretty "2026-12-14T13:50:39.123Z info  msg" or
// JSON {"ts":..,"level":"info","msg":..}. serve sets both from --log-format / --log-level.
namespace sutra::log {

enum class Level { debug, info, warn, error };

bool configure(std::string_view format, std::string_view level);  // false: unknown value
bool enabled(Level l);
void write(Level l, std::string_view msg);

template <class... A>
void info(std::format_string<A...> f, A&&... a) {
  if (enabled(Level::info)) write(Level::info, std::format(f, std::forward<A>(a)...));
}
template <class... A>
void warn(std::format_string<A...> f, A&&... a) {
  if (enabled(Level::warn)) write(Level::warn, std::format(f, std::forward<A>(a)...));
}
template <class... A>
void error(std::format_string<A...> f, A&&... a) {
  if (enabled(Level::error)) write(Level::error, std::format(f, std::forward<A>(a)...));
}

}  // namespace sutra::log
