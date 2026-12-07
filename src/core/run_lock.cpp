#include "core/run_lock.h"

#include <signal.h>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include "core/common.h"
#include "core/json.h"

namespace hmcsm {

bool pid_alive(pid_t pid) {
  if (pid <= 0) return false;
  if (kill(pid, 0) != 0) return errno == EPERM;
  // kill(pid,0) 对僵尸进程也返回 0，但僵尸已退出只是未被回收。接管的外部进程
  // 若原父进程尚未回收，会短暂处于 Z 状态；这里读取 /proc state 排除僵尸，
  // 避免监督线程把已退出的进程误判为存活。
  const std::string path = "/proc/" + std::to_string(pid) + "/stat";
  std::ifstream in(path);
  if (!in.is_open()) return true;  // 无法读取时退化为 kill 语义
  std::string content((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  const auto close_paren = content.rfind(')');
  if (close_paren == std::string::npos) return true;
  std::istringstream stream(content.substr(close_paren + 1));
  std::string state;
  if (stream >> state && !state.empty() && state[0] == 'Z') return false;
  return true;
}

std::optional<int64_t> pid_start_jiffies(pid_t pid) {
  if (pid <= 0) return std::nullopt;
  const std::string path = "/proc/" + std::to_string(pid) + "/stat";
  std::ifstream in(path);
  if (!in.is_open()) return std::nullopt;
  std::string content((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  const auto close_paren = content.rfind(')');
  if (close_paren == std::string::npos) return std::nullopt;
  std::istringstream stream(content.substr(close_paren + 1));
  std::vector<std::string> fields;
  std::string token;
  while (stream >> token) fields.push_back(token);
  // fields[0] = state, starttime 是整体第 22 个字段，即 fields[19]。
  if (fields.size() <= 19) return std::nullopt;
  try {
    return static_cast<int64_t>(std::stoll(fields[19]));
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<RunLockInfo> read_run_lock(const std::string& path) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) return std::nullopt;
  try {
    const json::Value value = json::Value::parse(read_file_contents(path));
    RunLockInfo info;
    info.pid = static_cast<pid_t>(value.get_int("pid"));
    info.start_jiffies = value.get_int("start_jiffies");
    info.kernel_pid = static_cast<pid_t>(value.get_int("kernel_pid"));
    info.instance_id = value.get_string("instance_id");
    if (info.pid <= 0) return std::nullopt;
    return info;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

void write_run_lock(const std::string& path, const RunLockInfo& info) {
  json::Value value = json::Value::object();
  value.set("pid", json::Value(static_cast<int64_t>(info.pid)));
  value.set("start_jiffies", json::Value(info.start_jiffies));
  value.set("kernel_pid", json::Value(static_cast<int64_t>(info.kernel_pid)));
  value.set("instance_id", json::Value(info.instance_id));
  value.set("written_at", json::Value(now_ms()));
  write_file_atomic(path, value.dump());
}

bool validate_run_lock(const RunLockInfo& info) {
  if (!pid_alive(info.pid)) return false;
  const auto current = pid_start_jiffies(info.pid);
  if (!current.has_value()) return false;
  return *current == info.start_jiffies;
}

}  // namespace hmcsm
