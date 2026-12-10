#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

#include "runtime/js.hpp"

using namespace sutra::js;
using namespace std::chrono_literals;
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

TEST_CASE("js eval returns the completion value as json", "[js]") {
  CHECK(eval("1 + 2").value() == 3);
  CHECK(eval("({a: [1, 'x', true, null]})").value() == json{{"a", {1, "x", true, nullptr}}});
  CHECK(eval("undefined").value().is_null());
  CHECK(eval("new Map([[1, 2]]).get(1) + /b+/.exec('abbb')[0].length").value() == 5);
  CHECK(eval("BigInt(2) ** 64n === 18446744073709551616n").value() == true);
  CHECK(eval("new Date(0).toISOString()").value() == "1970-01-01T00:00:00.000Z");
  CHECK(eval("eval('6 * 7')").value() == 42);
}

TEST_CASE("js eval exposes globals", "[js]") {
  const json g{{"$json", {{"user", {{"id", 7}}}}}, {"items", {1, 2, 3}}};
  CHECK(eval("$json.user.id + items.length", g).value() == 10);
}

TEST_CASE("js contexts are fresh per eval", "[js]") {
  REQUIRE(eval("globalThis.leak = 1; Object.prototype.polluted = 1; 0").has_value());
  CHECK(eval("typeof leak + typeof ({}).polluted").value() == "undefinedundefined");
}

TEST_CASE("js sandbox has no host access", "[js]") {
  for (const char* name : {"require", "process", "std", "os", "fetch", "setTimeout"})
    CHECK(eval(std::string{"typeof "} + name).value() == "undefined");
}

TEST_CASE("js exceptions carry message, stack and line", "[js]") {
  auto r = eval("let a = 1;\nnull.x;");
  REQUIRE(!r);
  auto& e = std::get<JsException>(r.error());
  CHECK(e.message.starts_with("TypeError:"));
  CHECK(e.line == 2);
  CHECK(!e.stack.empty());
  CHECK(std::get<JsException>(eval("throw 'plain'").error()).message == "plain");
  CHECK(std::get<JsException>(eval("(").error()).message.starts_with("SyntaxError:"));
}

TEST_CASE("js infinite loop hits the deadline", "[js]") {
  auto t0 = Clock::now();
  auto r = eval("while (true) {}", json::object(), {.timeout = 300ms});
  auto took = Clock::now() - t0;
  REQUIRE(!r);
  CHECK(std::holds_alternative<JsTimeout>(r.error()));
  CHECK(took >= 300ms);
  CHECK(took < 350ms);
  // try/catch cannot swallow the interrupt
  CHECK(std::holds_alternative<JsTimeout>(
      eval("for (;;) { try { while (true) {} } catch (e) {} }", json::object(), {.timeout = 100ms})
          .error()));
  CHECK(eval("1").value() == 1);
}

TEST_CASE("js infinite loop terminates in 5 s by default", "[js][.slow]") {
  auto t0 = Clock::now();
  auto r = eval("while (true) {}");
  auto took = Clock::now() - t0;
  CHECK(std::holds_alternative<JsTimeout>(r.error()));
  CHECK(took >= 5000ms);
  CHECK(took < 5050ms);
}

TEST_CASE("js stop token interrupts", "[js]") {
  std::stop_source src;
  std::jthread t{[&] {
    std::this_thread::sleep_for(50ms);
    src.request_stop();
  }};
  auto r = eval("while (true) {}", json::object(), {}, src.get_token());
  CHECK(std::holds_alternative<JsTimeout>(r.error()));
}

TEST_CASE("js out of memory recovers on the same thread", "[js]") {
  auto r = eval("new Array(1e9).fill(1)");
  REQUIRE(!r);
  CHECK(std::holds_alternative<JsOutOfMemory>(r.error()));
  // catching it does not help: the next allocation fails again and the error escapes
  CHECK(std::holds_alternative<JsOutOfMemory>(
      eval("let a = []; try { for (;;) a.push({}); } catch (e) {} a.push(new Array(1e7).fill(1))")
          .error()));
  CHECK(eval("[1, 2, 3].map(x => x * 2)").value() == json{2, 4, 6});
}

TEST_CASE("js deep recursion is a catchable stack overflow", "[js]") {
  auto r = eval("function f() { return f(); } f()");
  REQUIRE(!r);
  CHECK(std::get<JsException>(r.error()).message.starts_with("RangeError:"));
}

// Run with: sutra_tests "[.bench]" on a Release build.
TEST_CASE("js context create + simple eval p50 < 100us", "[js][.bench]") {
  const json g{{"$json", {{"a", 1}}}};
  std::vector<Clock::duration> t(2000);
  for (auto& d : t) {
    auto t0 = Clock::now();
    auto r = eval("$json.a + 1", g);
    d = Clock::now() - t0;
    REQUIRE(r.value() == 2);
  }
  std::ranges::nth_element(t, t.begin() + 1000);
  auto p50 = std::chrono::duration_cast<std::chrono::microseconds>(t[1000]);
  WARN("p50 = " << p50.count() << " us");
  CHECK(p50 < 100us);
}
