#pragma once

#include <atomic>
#include <cstddef>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

#include "core/json.h"

namespace hmcsm {

enum class LogLevel { Trace = 0, Debug, Info, Warn, Error };

const char* log_level_name(LogLevel level);

// 结构化日志：同时输出到 stderr 与 <data_dir>/logs/hmcsm.log（按大小轮转）。
// 实例控制台输出写入 <data_dir>/logs/instances/<id>.log。
class Logger {
 public:
  explicit Logger(std::string log_dir, LogLevel min_level = LogLevel::Info);
  ~Logger();

  Logger(const Logger&) = delete;
  Logger& operator=(const Logger&) = delete;

  void set_min_level(LogLevel level) { min_level_.store(level); }
  LogLevel min_level() const { return min_level_.load(); }
  // 仅调整 stderr 输出阈值，文件日志仍按 min_level 记录。
  void set_stderr_level(LogLevel level) { stderr_min_level_.store(level); }

  void log(LogLevel level, std::string_view module, std::string_view message,
           json::Value fields = json::Value::object());

  void console_line(const std::string& instance_id, const std::string& line,
                    bool is_stderr);

  std::string console_path(const std::string& instance_id) const;
  const std::string& log_dir() const { return log_dir_; }

 private:
  void write_main(const std::string& line);
  void rotate_main_if_needed(size_t incoming);

  std::mutex mu_;
  std::string log_dir_;
  std::string main_path_;
  std::ofstream file_;
  size_t size_ = 0;
  bool file_open_ = false;
  std::atomic<LogLevel> min_level_;
  std::atomic<LogLevel> stderr_min_level_;
};

}  // namespace hmcsm
