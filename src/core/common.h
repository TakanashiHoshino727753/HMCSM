#pragma once

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace hmcsm {

// 与 C ABI 错误码保持一致，避免跨层映射漂移。
enum ErrorCode : int {
  kErrInvalidArgument = 1,
  kErrNotFound = 2,
  kErrConflict = 3,
  kErrProcess = 4,
  kErrStorage = 5,
  kErrInternal = 6,
};

class Error : public std::runtime_error {
 public:
  Error(int code, const std::string& message)
      : std::runtime_error(message), code_(code) {}
  int code() const noexcept { return code_; }

 private:
  int code_;
};

[[noreturn]] inline void throw_error(int code, const std::string& message) {
  throw Error(code, message);
}

inline int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// 生成带前缀的随机 ID（实例 ID 等），格式：prefix_<hex>。
std::string generate_id(const std::string& prefix);

std::vector<std::string> split_string(const std::string& input, char sep);
std::string join_strings(const std::vector<std::string>& parts,
                         const std::string& sep);

}  // namespace hmcsm
