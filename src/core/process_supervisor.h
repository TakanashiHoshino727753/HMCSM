#pragma once

#include <sys/types.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/logging.h"

namespace hmcsm {

struct ProcessCallbacks {
  std::function<void(const std::string& line, bool is_stderr)> on_output;
  // stop_requested 为 true 表示内核主动停止，否则视为意外退出。
  std::function<void(int exit_code, bool stop_requested)> on_exit;
};

// 进程监督：PTY 之外的 stdout/stderr 管道捕获、进程组信号、退出码回收。
class ProcessSupervisor {
 public:
  explicit ProcessSupervisor(Logger& logger);
  ~ProcessSupervisor();

  ProcessSupervisor(const ProcessSupervisor&) = delete;
  ProcessSupervisor& operator=(const ProcessSupervisor&) = delete;

  pid_t start(const std::string& key, const std::vector<std::string>& argv,
              const std::string& cwd, ProcessCallbacks callbacks);

  // M2：接管一个由其他控制器进程启动的运行中进程（PID 租约校验）。
  // 接管后可 stop（SIGTERM/SIGKILL），但不支持 stdin 写入。
  bool attach(const std::string& key, pid_t pid, int64_t start_jiffies,
              const std::string& root_dir, ProcessCallbacks callbacks);

  // force=false：SIGTERM + 等待宽限期；force=true：SIGKILL。
  // 返回 true 表示进程已退出；false 表示宽限期结束仍未退出。
  bool stop(const std::string& key, bool force, int grace_ms = 10000);

  bool running(const std::string& key) const;
  // 当前内核进程是否正在托管该 key（区别于仅从数据库读到的历史运行态）。
  bool managed(const std::string& key) const;
  std::optional<pid_t> pid(const std::string& key) const;
  bool is_attached(const std::string& key) const;

  // 向实例 stdin 写入一行命令（自动补换行由调用方决定）。返回 false 表示管道不可用。
  bool send(const std::string& key, const std::string& data);

  // 强制终止所有进程并回收线程。
  void shutdown();

 private:
  struct Proc {
    pid_t pid = 0;
    bool external = false;  // 非本进程 fork，通过 PID 租约接管
    int64_t start_jiffies = 0;
    std::string root_dir;
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<bool> exited{false};
    std::atomic<bool> done{false};
    bool stop_requested = false;
    bool joined = false;
    int exit_code = -1;
    std::mutex stdin_mu;
    int stdin_fd = -1;
    std::thread monitor;
    std::thread out_reader;
    std::thread err_reader;
  };

  void join_proc(const std::shared_ptr<Proc>& proc);
  void supervise(const std::shared_ptr<Proc>& proc, ProcessCallbacks callbacks);
  void supervise_external(const std::shared_ptr<Proc>& proc,
                          ProcessCallbacks callbacks);
  void read_stream(const std::shared_ptr<Proc>& proc, int fd, bool is_stderr,
                   const ProcessCallbacks& callbacks);

  Logger& logger_;
  mutable std::mutex mu_;
  std::unordered_map<std::string, std::shared_ptr<Proc>> procs_;
  std::atomic<bool> shutting_down_{false};
};

}  // namespace hmcsm
