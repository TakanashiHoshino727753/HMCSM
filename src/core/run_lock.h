#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <sys/types.h>

namespace hmcsm {

// 进程租约：写在 <data_dir>/run/<id>.lock，用于控制器重启后安全接管。
// 通过 /proc/<pid>/stat 的 starttime（jiffies，开机以来）防止 PID 复用误判。
struct RunLockInfo {
  pid_t pid = 0;
  int64_t start_jiffies = 0;
  pid_t kernel_pid = 0;  // 写入该锁的控制器进程 PID
  std::string instance_id;
};

// 读取 /proc/<pid>/stat 的 starttime 字段（jiffies）；进程不存在返回 nullopt。
std::optional<int64_t> pid_start_jiffies(pid_t pid);
// 进程是否存活（kill(pid,0)；EPERM 视为存活）。
bool pid_alive(pid_t pid);

std::optional<RunLockInfo> read_run_lock(const std::string& path);
void write_run_lock(const std::string& path, const RunLockInfo& info);
// pid 存活且 starttime 与锁中记录一致。
bool validate_run_lock(const RunLockInfo& info);

}  // namespace hmcsm
