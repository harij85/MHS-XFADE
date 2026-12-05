#pragma once

// Minimal self-contained test harness for genesis_tests (plan section 3: no mandatory
// external unit-test library). Test code only; never included by src/.

#include <cmath>
#include <cstdio>
#include <vector>

namespace genesis::test {

using TestFn = void (*)();

struct TestCase {
  const char* name;
  TestFn fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> tests;
  return tests;
}

inline int& failureCount() {
  static int failures = 0;
  return failures;
}

struct Registrar {
  Registrar(const char* name, TestFn fn) { registry().push_back({name, fn}); }
};

inline void reportFailure(const char* file, int line, const char* expr) {
  ++failureCount();
  std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, expr);
}

} // namespace genesis::test

#define GENESIS_CONCAT_INNER(a, b) a##b
#define GENESIS_CONCAT(a, b) GENESIS_CONCAT_INNER(a, b)

#define GENESIS_TEST(name)                                                                  \
  static void GENESIS_CONCAT(genesis_test_fn_, __LINE__)();                                 \
  static const ::genesis::test::Registrar GENESIS_CONCAT(genesis_test_reg_, __LINE__){      \
      name, &GENESIS_CONCAT(genesis_test_fn_, __LINE__)};                                   \
  static void GENESIS_CONCAT(genesis_test_fn_, __LINE__)()

#define CHECK(expr)                                                                         \
  do {                                                                                      \
    if (!(expr)) ::genesis::test::reportFailure(__FILE__, __LINE__, #expr);                 \
  } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                             \
  do {                                                                                      \
    const double genesis_a_ = static_cast<double>(actual);                                  \
    const double genesis_e_ = static_cast<double>(expected);                                \
    if (!(std::abs(genesis_a_ - genesis_e_) <= static_cast<double>(tolerance))) {           \
      ::genesis::test::reportFailure(__FILE__, __LINE__, #actual " ~= " #expected);         \
      std::fprintf(stderr, "       actual=%.17g expected=%.17g tol=%.3g\n", genesis_a_,      \
                   genesis_e_, static_cast<double>(tolerance));                             \
    }                                                                                       \
  } while (false)
