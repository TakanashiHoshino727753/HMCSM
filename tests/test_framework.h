#pragma once

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace test {

struct Case {
  const char* name;
  void (*fn)();
};

inline std::vector<Case>& cases() {
  static std::vector<Case> value;
  return value;
}

inline int& failures() {
  static int value = 0;
  return value;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { cases().push_back({name, fn}); }
};

inline void check_impl(bool ok, const std::string& what, const char* file,
                       int line) {
  if (ok) return;
  ++failures();
  std::cerr << file << ':' << line << " CHECK failed: " << what << '\n';
}

template <typename A, typename B>
void check_eq_impl(const A& lhs, const B& rhs, const char* left_expr,
                   const char* right_expr, const char* file, int line) {
  if (lhs == rhs) return;
  ++failures();
  std::cerr << file << ':' << line << " CHECK_EQ failed: " << left_expr
            << " == " << right_expr << " (" << lhs << " vs " << rhs << ")\n";
}

inline std::string make_temp_dir(const std::string& prefix) {
  std::string templ =
      (std::filesystem::temp_directory_path() / (prefix + "-XXXXXX")).string();
  std::vector<char> buffer(templ.begin(), templ.end());
  buffer.push_back('\0');
  char* result = mkdtemp(buffer.data());
  if (result == nullptr) {
    throw std::runtime_error("mkdtemp failed");
  }
  return std::string(result);
}

inline void remove_tree(const std::string& path) {
  std::error_code ec;
  std::filesystem::remove_all(path, ec);
}

}  // namespace test

#define TEST(name)                                        \
  static void name();                                     \
  static ::test::Registrar name##_registrar(#name, name); \
  static void name()

#define CHECK(condition) \
  ::test::check_impl((condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(lhs, rhs)                                             \
  ::test::check_eq_impl((lhs), (rhs), #lhs, #rhs, __FILE__, __LINE__)

#define CHECK_THROWS_AS(expression, exception_type) \
  do {                                              \
    bool caught = false;                            \
    try {                                           \
      expression;                                   \
    } catch (const exception_type&) {               \
      caught = true;                                \
    } catch (...) {                                 \
    }                                               \
    CHECK(caught);                                  \
  } while (0)
