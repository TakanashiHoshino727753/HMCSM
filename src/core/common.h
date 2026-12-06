#pragma once

#include <chrono>
#include <cstdint>
#include <exception>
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
  kErrNetwork = 7,
};

// 协作式取消：长任务在检查点抛出该异常，Job Center 会将其标记为 canceled。
class Canceled : public std::exception {
 public:
  const char* what() const noexcept override { return "operation canceled"; }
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

// 以临时文件 + rename 的方式原子替换文件内容（同一文件系统内）。
void write_file_atomic(const std::string& path, const std::string& content);
// 读取整个文件；文件不存在或读取失败时抛出 Error。
std::string read_file_contents(const std::string& path);

}  // namespace hmcsm
