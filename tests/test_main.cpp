#include "test_framework.h"

int main() {
  int failed_cases = 0;
  for (const auto& test_case : test::cases()) {
    const int before = test::failures();
    try {
      test_case.fn();
    } catch (const std::exception& error) {
      ++test::failures();
      std::cerr << "uncaught exception in " << test_case.name << ": "
                << error.what() << '\n';
    } catch (...) {
      ++test::failures();
      std::cerr << "uncaught unknown exception in " << test_case.name << '\n';
    }
    const bool ok = test::failures() == before;
    std::cout << (ok ? "[PASS] " : "[FAIL] ") << test_case.name << '\n';
    if (!ok) ++failed_cases;
  }
  std::cout << "\n" << test::cases().size() << " test(s), " << failed_cases
            << " failed, " << test::failures() << " check failure(s)\n";
  return failed_cases == 0 ? 0 : 1;
}
