#include "support/check.hpp"

#include <cstdio>
#include <cstring>

// Usage: genesis_tests [substring]  (runs tests whose name contains substring). Without one, tests named "[slow]" are
// skipped: each has its own CTest entry (tests/CMakeLists.txt) and so its own timeout.
int main(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : nullptr;
  int run = 0;
  int failedTests = 0;
  for (const auto& test : genesis::test::registry()) {
    if (filter && !std::strstr(test.name, filter)) continue;
    if (!filter && std::strstr(test.name, "[slow]")) continue;
    const int before = genesis::test::failureCount();
    test.fn();
    ++run;
    const bool ok = genesis::test::failureCount() == before;
    if (!ok) ++failedTests;
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", test.name);
  }
  std::printf("genesis_tests: %d run, %d passed, %d failed\n", run, run - failedTests, failedTests);
  if (run == 0) {
    std::fprintf(stderr, "No tests matched\n");
    return 1;
  }
  return failedTests == 0 ? 0 : 1;
}
