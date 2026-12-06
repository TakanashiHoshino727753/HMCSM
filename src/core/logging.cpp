#include "core/logging.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <system_error>

#include "core/common.h"

namespace hmcsm {
namespace {

constexpr size_t kMaxLogSize = 10 * 1024 * 1024;
constexpr size_t kMaxConsoleSize = 20 * 1024 * 1024;

std::string iso8601_utc(int64_t ts_ms) {
  const auto secs = std::chrono::seconds(ts_ms / 1000);
  const auto millis = ts_ms % 1000;
  const std::time_t t = static_cast<std::time_t>(secs.count());
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                tm.tm_min, tm.tm_sec, static_cast<int>(millis));
  return buf;
}

}  // namespace

const char* log_level_name(LogLevel level) {
  switch (level) {
    case LogLevel::Trace:
      return "trace";
    case LogLevel::Debug:
      return "debug";
    case LogLevel::Info:
      return "info";
    case LogLevel::Warn:
      return "warn";
    case LogLevel::Error:
      return "error";
  }
  return "info";
}

Logger::Logger(std::string log_dir, LogLevel min_level)
    : log_dir_(std::move(log_dir)),
      min_level_(min_level),
      stderr_min_level_(min_level) {
  if (const char* env = std::getenv("HMCSM_LOG_LEVEL"); env != nullptr) {
    const std::string level(env);
    if (level == "trace") min_level_.store(LogLevel::Trace);
    else if (level == "debug") min_level_.store(LogLevel::Debug);
    else if (level == "info") min_level_.store(LogLevel::Info);
    else if (level == "warn") min_level_.store(LogLevel::Warn);
    else if (level == "error") min_level_.store(LogLevel::Error);
  }
  stderr_min_level_.store(min_level_.load());
  std::error_code ec;
  std::filesystem::create_directories(log_dir_, ec);
  std::filesystem::create_directories(log_dir_ + "/instances", ec);
  main_path_ = log_dir_ + "/hmcsm.log";
  file_.open(main_path_, std::ios::app | std::ios::binary);
  file_open_ = file_.is_open();
  if (file_open_) {
    file_.seekp(0, std::ios::end);
    const auto pos = file_.tellp();
    size_ = pos > 0 ? static_cast<size_t>(pos) : 0;
  }
}

Logger::~Logger() = default;

void Logger::log(LogLevel level, std::string_view module,
                 std::string_view message, json::Value fields) {
  if (level < min_level_.load()) return;
  const int64_t ts = now_ms();
  json::Value record = json::Value::object();
  record.set("ts_ms", json::Value(ts));
  record.set("time", json::Value(iso8601_utc(ts)));
  record.set("level", json::Value(log_level_name(level)));
  record.set("module", json::Value(std::string(module)));
  record.set("msg", json::Value(std::string(message)));
  if (fields.is_object() && !fields.as_object().empty()) {
    record.set("fields", std::move(fields));
  }
  const std::string line = record.dump();
  if (level >= stderr_min_level_.load()) {
    std::cerr << line << '\n';
  }
  write_main(line);
}

void Logger::write_main(const std::string& line) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!file_open_) return;
  rotate_main_if_needed(line.size() + 1);
  file_ << line << '\n';
  file_.flush();
  size_ += line.size() + 1;
}

void Logger::rotate_main_if_needed(size_t incoming) {
  if (size_ + incoming <= kMaxLogSize) return;
  file_.close();
  std::error_code ec;
  std::filesystem::rename(main_path_, main_path_ + ".1", ec);
  file_.open(main_path_, std::ios::trunc | std::ios::binary);
  file_open_ = file_.is_open();
  size_ = 0;
}

std::string Logger::console_path(const std::string& instance_id) const {
  return log_dir_ + "/instances/" + instance_id + ".log";
}

void Logger::console_line(const std::string& instance_id,
                          const std::string& line, bool is_stderr) {
  std::lock_guard<std::mutex> lock(mu_);
  const std::string path = console_path(instance_id);
  std::error_code ec;
  const auto size = std::filesystem::exists(path, ec)
                        ? std::filesystem::file_size(path, ec)
                        : 0;
  if (!ec && size > kMaxConsoleSize) {
    std::filesystem::rename(path, path + ".1", ec);
  }
  std::ofstream out(path, std::ios::app | std::ios::binary);
  if (!out.is_open()) return;
  out << iso8601_utc(now_ms()) << ' ' << (is_stderr ? "[err] " : "[out] ")
      << line << '\n';
}

}  // namespace hmcsm
