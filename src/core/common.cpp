#include "core/common.h"

#include <cstdio>
#include <random>

namespace hmcsm {

std::string generate_id(const std::string& prefix) {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  const uint64_t a = rng();
  const uint64_t b = rng();
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                static_cast<unsigned long long>(a),
                static_cast<unsigned long long>(b));
  return prefix + "_" + std::string(buf, 32);
}

std::vector<std::string> split_string(const std::string& input, char sep) {
  std::vector<std::string> out;
  std::string current;
  for (char ch : input) {
    if (ch == sep) {
      out.push_back(current);
      current.clear();
    } else {
      current.push_back(ch);
    }
  }
  out.push_back(current);
  return out;
}

std::string join_strings(const std::vector<std::string>& parts,
                         const std::string& sep) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i != 0) out += sep;
    out += parts[i];
  }
  return out;
}

}  // namespace hmcsm
