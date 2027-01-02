// The whole test harness: self-registering tests and thread-safe checks. No third-party framework.
//
//   TEST("pop on an empty ring") { MPMC_CHECK_EQ(q.try_pop().error(), status::empty); }
//
// A failed check prints file:line, the expression and the values, marks the run failed and carries
// on. It returns its verdict, so a test that cannot carry on writes `if (!MPMC_CHECK(x)) return;`.
#pragma once

#include <atomic>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace mpmc_test {

struct test_case {
  std::string name;
  std::function<void()> body;
};

inline std::vector<test_case>& registry() {
  static std::vector<test_case> tests;
  return tests;
}

inline bool add_test(std::string name, std::function<void()> body) {
  registry().push_back({std::move(name), std::move(body)});
  return true;
}

// Seed of this run, printed by main. MPMC_SEED=<n> repeats it.
[[nodiscard]] std::uint64_t seed() noexcept;

// Relaxed: a count, read after the test's threads are joined.
inline std::atomic<std::uint64_t> failures{0};

[[gnu::noinline]] inline bool fail(const char* file, int line, const std::string& what) {
  constexpr std::uint64_t print_limit = 50;  // a broken stress loop must not write gigabytes
  if (failures.fetch_add(1, std::memory_order_relaxed) < print_limit) {
    std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line, what.c_str());
  }
  return false;
}

template <class T>
std::string show(const T& v) {
  if constexpr (std::same_as<T, bool>) {
    return v ? "true" : "false";
  } else if constexpr (std::is_arithmetic_v<T>) {
    return std::to_string(v);
  } else if constexpr (std::convertible_to<const T&, std::string_view>) {
    return std::string(std::string_view(v));
  } else if constexpr (requires { std::string(to_string(v)); }) {
    return std::string(to_string(v));
  } else if constexpr (requires { v.has_value(), *v, v.error(); }) {
    return v.has_value() ? show(*v) : "unexpected(" + show(v.error()) + ")";
  } else if constexpr (requires { v.count, to_string(v.why); }) {
    return std::to_string(v.count) + " and " + std::string(to_string(v.why));
  } else if constexpr (requires { v.error(); }) {
    return "unexpected(" + show(v.error()) + ")";
  } else {
    return "<value>";
  }
}

[[gnu::noinline]] inline bool fail_expr(const char* expr, const char* file, int line) {
  return fail(file, line, expr);
}

inline bool check(bool ok, const char* expr, const char* file, int line) {
  return ok || fail_expr(expr, file, line);
}

template <class A, class B>
[[gnu::noinline]] bool fail_eq(const A& a, const B& b, const char* exprs, const char* file,
                               int line) {
  return fail(file, line, std::string(exprs) + "\n  left:  " + show(a) + "\n  right: " + show(b));
}

template <class A, class B>
bool check_eq(const A& a, const B& b, const char* exprs, const char* file, int line) {
  bool equal = false;
  if constexpr (std::integral<A> && std::integral<B> && !std::same_as<A, B> &&
                !std::same_as<A, bool> && !std::same_as<B, bool>) {
    equal = std::cmp_equal(a, b);  // no sign-compare trap; takes no bool
  } else {
    equal = a == b;
  }
  return equal || fail_eq(a, b, exprs, file, line);
}

}  // namespace mpmc_test

#define MPMC_CHECK(...) \
  ::mpmc_test::check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)
#define MPMC_CHECK_EQ(a, ...) \
  ::mpmc_test::check_eq((a), (__VA_ARGS__), #a " == " #__VA_ARGS__, __FILE__, __LINE__)

#define MPMC_TEST_CONCAT_(a, b) a##b
#define MPMC_TEST_CONCAT(a, b) MPMC_TEST_CONCAT_(a, b)
#define MPMC_TEST_DEFINE(name, id)                                                 \
  static void MPMC_TEST_CONCAT(mpmc_test_body_, id)();                             \
  [[maybe_unused]] static const bool MPMC_TEST_CONCAT(mpmc_test_registered_, id) = \
      ::mpmc_test::add_test(name, &MPMC_TEST_CONCAT(mpmc_test_body_, id));         \
  static void MPMC_TEST_CONCAT(mpmc_test_body_, id)()
// One TEST per line: the line number names the function (__COUNTER__ is an extension warning).
#define TEST(name) MPMC_TEST_DEFINE(name, __LINE__)
