#include "core/process_supervisor.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>

#include "core/common.h"
#include "core/run_lock.h"

namespace hmcsm {
namespace {

std::string describe_wait_status(int status) {
  if (WIFEXITED(status)) {
    return "exit code " + std::to_string(WEXITSTATUS(status));
  }
  if (WIFSIGNALED(status)) {
    return "signal " + std::to_string(WTERMSIG(status));
  }
  return "unknown wait status";
}

int exit_code_from_wait_status(int status) {
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return -1;
}

}  // namespace

ProcessSupervisor::ProcessSupervisor(Logger& logger) : logger_(logger) {
  // 向已退出实例的 stdin 写入时避免 SIGPIPE 终止内核进程。
  ::signal(SIGPIPE, SIG_IGN);
}

ProcessSupervisor::~ProcessSupervisor() { shutdown(); }

pid_t ProcessSupervisor::start(const std::string& key,
                               const std::vector<std::string>& argv,
                               const std::string& cwd,
                               ProcessCallbacks callbacks) {
  if (shutting_down_.load()) {
    throw_error(kErrProcess, "process supervisor is shutting down");
  }
  if (argv.empty()) {
    throw_error(kErrInvalidArgument, "empty start command");
  }

  std::shared_ptr<Proc> previous;
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = procs_.find(key);
    if (it != procs_.end()) {
      if (!it->second->exited) {
        throw_error(kErrConflict, "process already running for: " + key);
      }
      previous = it->second;
      procs_.erase(it);
    }
  }
  if (previous) join_proc(previous);

  int in_pipe[2] = {-1, -1};
  int out_pipe[2] = {-1, -1};
  int err_pipe[2] = {-1, -1};
  int exec_pipe[2] = {-1, -1};
  if (pipe2(in_pipe, O_CLOEXEC) != 0 || pipe2(out_pipe, O_CLOEXEC) != 0 ||
      pipe2(err_pipe, O_CLOEXEC) != 0 || pipe2(exec_pipe, O_CLOEXEC) != 0) {
    const std::string message = std::strerror(errno);
    for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1],
                   err_pipe[0], err_pipe[1], exec_pipe[0], exec_pipe[1]}) {
      if (fd >= 0) close(fd);
    }
    throw_error(kErrProcess, "failed to create pipes: " + message);
  }

  std::vector<char*> cargv;
  cargv.reserve(argv.size() + 1);
  for (const auto& arg : argv) cargv.push_back(const_cast<char*>(arg.c_str()));
  cargv.push_back(nullptr);

  const pid_t pid = fork();
  if (pid < 0) {
    const std::string message = std::strerror(errno);
    for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1],
                   err_pipe[0], err_pipe[1], exec_pipe[0], exec_pipe[1]}) {
      close(fd);
    }
    throw_error(kErrProcess, "fork failed: " + message);
  }

  if (pid == 0) {
    // 子进程：仅使用异步信号安全调用。
    setpgid(0, 0);
    if (!cwd.empty()) {
      if (chdir(cwd.c_str()) != 0) {
        const int err = errno;
        (void)!write(exec_pipe[1], &err, sizeof(err));
        _exit(127);
      }
    }
    dup2(in_pipe[0], STDIN_FILENO);
    dup2(out_pipe[1], STDOUT_FILENO);
    dup2(err_pipe[1], STDERR_FILENO);
    close(in_pipe[0]);
    close(in_pipe[1]);
    close(out_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[0]);
    close(err_pipe[1]);
    close(exec_pipe[0]);
    execvp(cargv[0], cargv.data());
    const int err = errno;
    (void)!write(exec_pipe[1], &err, sizeof(err));
    _exit(127);
  }

  // 父进程
  close(in_pipe[0]);
  close(out_pipe[1]);
  close(err_pipe[1]);
  close(exec_pipe[1]);
  setpgid(pid, pid);

  int exec_errno = 0;
  ssize_t got = 0;
  do {
    got = read(exec_pipe[0], &exec_errno, sizeof(exec_errno));
  } while (got < 0 && errno == EINTR);
  close(exec_pipe[0]);

  if (got == static_cast<ssize_t>(sizeof(exec_errno))) {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    close(out_pipe[0]);
    close(err_pipe[0]);
    close(in_pipe[1]);
    throw_error(kErrProcess,
                "failed to execute '" + argv.front() + "': " +
                    std::strerror(exec_errno));
  }

  auto proc = std::make_shared<Proc>();
  proc->pid = pid;
  proc->stdin_fd = in_pipe[1];
  {
    std::lock_guard<std::mutex> lock(mu_);
    procs_[key] = proc;
  }

  try {
    proc->out_reader =
        std::thread([this, proc, fd = out_pipe[0], callbacks] {
          read_stream(proc, fd, false, callbacks);
        });
    proc->err_reader =
        std::thread([this, proc, fd = err_pipe[0], callbacks] {
          read_stream(proc, fd, true, callbacks);
        });
    proc->monitor = std::thread([this, proc, callbacks] {
      supervise(proc, callbacks);
    });
  } catch (const std::exception& e) {
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
    proc->done.store(true);
    {
      std::lock_guard<std::mutex> lock(proc->stdin_mu);
      if (proc->stdin_fd >= 0) {
        close(proc->stdin_fd);
        proc->stdin_fd = -1;
      }
    }
    if (proc->out_reader.joinable()) proc->out_reader.join();
    if (proc->err_reader.joinable()) proc->err_reader.join();
    if (proc->monitor.joinable()) proc->monitor.join();
    throw_error(kErrProcess, std::string("failed to start supervisor threads: ") +
                                 e.what());
  }

  logger_.log(LogLevel::Info, "supervisor", "process started",
              [&] {
                json::Value fields = json::Value::object();
                fields.set("key", json::Value(key));
                fields.set("pid", json::Value(static_cast<int64_t>(pid)));
                fields.set("cwd", json::Value(cwd));
                return fields;
              }());
  return pid;
}

bool ProcessSupervisor::attach(const std::string& key, pid_t pid,
                               int64_t start_jiffies,
                               const std::string& root_dir,
                               ProcessCallbacks callbacks) {
  if (shutting_down_.load()) {
    throw_error(kErrProcess, "process supervisor is shutting down");
  }
  if (pid <= 0) {
    throw_error(kErrInvalidArgument, "invalid pid for attach");
  }
  if (!pid_alive(pid)) {
    throw_error(kErrNotFound, "process is not alive: " + std::to_string(pid));
  }
  const auto current = pid_start_jiffies(pid);
  if (!current.has_value() || *current != start_jiffies) {
    throw_error(kErrConflict, "pid lease mismatch (pid reused): " +
                                  std::to_string(pid));
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = procs_.find(key);
    if (it != procs_.end() && !it->second->exited.load()) {
      throw_error(kErrConflict, "process already running for: " + key);
    }
  }
  auto proc = std::make_shared<Proc>();
  proc->pid = pid;
  proc->external = true;
  proc->start_jiffies = start_jiffies;
  proc->root_dir = root_dir;
  proc->stdin_fd = -1;
  {
    std::lock_guard<std::mutex> lock(mu_);
    procs_[key] = proc;
  }
  try {
    proc->monitor = std::thread([this, proc, callbacks] {
      supervise_external(proc, callbacks);
    });
  } catch (const std::exception& e) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      procs_.erase(key);
    }
    throw_error(kErrProcess,
                std::string("failed to start attach monitor: ") + e.what());
  }
  logger_.log(LogLevel::Info, "supervisor", "process attached", [&] {
    json::Value fields = json::Value::object();
    fields.set("key", json::Value(key));
    fields.set("pid", json::Value(static_cast<int64_t>(pid)));
    return fields;
  }());
  return true;
}

void ProcessSupervisor::supervise_external(
    const std::shared_ptr<Proc>& proc, ProcessCallbacks callbacks) {
  while (!proc->done.load() && !shutting_down_.load()) {
    if (!pid_alive(proc->pid)) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
  bool stop_requested = false;
  {
    std::lock_guard<std::mutex> lock(proc->mu);
    proc->exit_code = -1;
    proc->exited = true;
    stop_requested = proc->stop_requested;
  }
  proc->done.store(true);
  proc->cv.notify_all();
  logger_.log(LogLevel::Info, "supervisor", "attached process exited", [&] {
    json::Value fields = json::Value::object();
    fields.set("pid", json::Value(static_cast<int64_t>(proc->pid)));
    fields.set("stop_requested", json::Value(stop_requested));
    return fields;
  }());
  if (callbacks.on_exit) {
    try {
      callbacks.on_exit(-1, stop_requested);
    } catch (...) {
    }
  }
}

bool ProcessSupervisor::is_attached(const std::string& key) const {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = procs_.find(key);
  if (it == procs_.end()) return false;
  return it->second->external && !it->second->exited.load();
}

void ProcessSupervisor::read_stream(const std::shared_ptr<Proc>& proc, int fd,
                                    bool is_stderr,
                                    const ProcessCallbacks& callbacks) {
  std::string buffer;
  auto emit = [&](std::string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (callbacks.on_output) {
      try {
        callbacks.on_output(line, is_stderr);
      } catch (...) {
      }
    }
  };
  auto consume = [&](const char* data, size_t size) {
    buffer.append(data, size);
    size_t pos = 0;
    while (true) {
      const size_t newline = buffer.find('\n', pos);
      if (newline == std::string::npos) break;
      emit(buffer.substr(pos, newline - pos));
      pos = newline + 1;
    }
    buffer.erase(0, pos);
    // 防止无换行的超长输出无限占用内存。
    if (buffer.size() > 64 * 1024) {
      emit(buffer.substr(0, 64 * 1024));
      buffer.erase(0, 64 * 1024);
    }
  };

  char chunk[4096];
  while (true) {
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int ready = poll(&pfd, 1, 200);
    if (ready < 0 && errno == EINTR) continue;
    if (ready > 0) {
      const ssize_t n = read(fd, chunk, sizeof(chunk));
      if (n > 0) {
        consume(chunk, static_cast<size_t>(n));
        continue;
      }
      if (n == 0) break;
      if (errno == EINTR) continue;
      break;
    }
    if (proc->done.load()) break;
    if (ready < 0) break;
  }
  if (!buffer.empty()) emit(std::move(buffer));
  close(fd);
}

void ProcessSupervisor::supervise(const std::shared_ptr<Proc>& proc,
                                  ProcessCallbacks callbacks) {
  int status = 0;
  pid_t result = -1;
  do {
    result = waitpid(proc->pid, &status, 0);
  } while (result < 0 && errno == EINTR);

  const int exit_code =
      result == proc->pid ? exit_code_from_wait_status(status) : -1;
  bool stop_requested = false;
  {
    std::lock_guard<std::mutex> lock(proc->mu);
    proc->exit_code = exit_code;
    proc->exited = true;
    stop_requested = proc->stop_requested;
  }
  proc->done.store(true);
  proc->cv.notify_all();
  {
    std::lock_guard<std::mutex> lock(proc->stdin_mu);
    if (proc->stdin_fd >= 0) {
      close(proc->stdin_fd);
      proc->stdin_fd = -1;
    }
  }

  if (proc->out_reader.joinable()) proc->out_reader.join();
  if (proc->err_reader.joinable()) proc->err_reader.join();

  logger_.log(LogLevel::Info, "supervisor", "process exited",
              [&] {
                json::Value fields = json::Value::object();
                fields.set("pid", json::Value(static_cast<int64_t>(proc->pid)));
                fields.set("exit_code", json::Value(exit_code));
                fields.set("stop_requested", json::Value(stop_requested));
                fields.set("wait", json::Value(describe_wait_status(status)));
                return fields;
              }());

  if (callbacks.on_exit) {
    try {
      callbacks.on_exit(exit_code, stop_requested);
    } catch (...) {
    }
  }
}

void ProcessSupervisor::join_proc(const std::shared_ptr<Proc>& proc) {
  {
    std::lock_guard<std::mutex> lock(proc->mu);
    if (proc->joined) return;
    proc->joined = true;
  }
  if (proc->monitor.joinable()) proc->monitor.join();
}

bool ProcessSupervisor::stop(const std::string& key, bool force,
                             int grace_ms) {
  std::shared_ptr<Proc> proc;
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = procs_.find(key);
    if (it == procs_.end()) return true;
    proc = it->second;
  }

  {
    std::lock_guard<std::mutex> lock(proc->mu);
    if (proc->exited) {
      // 已退出，直接回收。
    } else {
      proc->stop_requested = true;
    }
  }
  if (proc->exited.load()) {
    join_proc(proc);
    return true;
  }

  const int sig = force ? SIGKILL : SIGTERM;
  if (proc->external) {
    // 外部进程不属于我们的进程组，直接对 pid 发信号。
    kill(proc->pid, sig);
  } else if (kill(-proc->pid, sig) != 0 && errno == ESRCH) {
    kill(proc->pid, sig);
  }

  std::unique_lock<std::mutex> lock(proc->mu);
  const int wait_ms = force ? 5000 : grace_ms;
  const bool exited =
      proc->cv.wait_for(lock, std::chrono::milliseconds(wait_ms),
                        [&] { return proc->exited.load(); });
  lock.unlock();
  if (!exited) {
    logger_.log(LogLevel::Warn, "supervisor",
                "process did not exit within grace period",
                [&] {
                  json::Value fields = json::Value::object();
                  fields.set("key", json::Value(key));
                  fields.set("force", json::Value(force));
                  return fields;
                }());
    return false;
  }
  join_proc(proc);
  return true;
}

bool ProcessSupervisor::running(const std::string& key) const {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = procs_.find(key);
  if (it == procs_.end()) return false;
  std::lock_guard<std::mutex> proc_lock(it->second->mu);
  return !it->second->exited;
}

bool ProcessSupervisor::managed(const std::string& key) const {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = procs_.find(key);
  if (it == procs_.end()) return false;
  return !it->second->exited.load();
}

std::optional<pid_t> ProcessSupervisor::pid(const std::string& key) const {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = procs_.find(key);
  if (it == procs_.end()) return std::nullopt;
  std::lock_guard<std::mutex> proc_lock(it->second->mu);
  if (it->second->exited) return std::nullopt;
  return it->second->pid;
}

bool ProcessSupervisor::send(const std::string& key, const std::string& data) {
  std::shared_ptr<Proc> proc;
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = procs_.find(key);
    if (it == procs_.end()) return false;
    proc = it->second;
  }
  if (proc->external) {
    // 接管的外部进程没有可写的 stdin 管道；需重启以恢复完整控制。
    return false;
  }
  std::lock_guard<std::mutex> lock(proc->stdin_mu);
  if (proc->stdin_fd < 0 || proc->exited.load()) return false;
  size_t written = 0;
  while (written < data.size()) {
    const ssize_t count =
        write(proc->stdin_fd, data.data() + written, data.size() - written);
    if (count < 0) {
      if (errno == EINTR) continue;
      close(proc->stdin_fd);
      proc->stdin_fd = -1;
      return false;
    }
    written += static_cast<size_t>(count);
  }
  return true;
}

void ProcessSupervisor::shutdown() {
  if (shutting_down_.exchange(true)) return;
  std::vector<std::pair<std::string, std::shared_ptr<Proc>>> procs;
  {
    std::lock_guard<std::mutex> lock(mu_);
    procs.reserve(procs_.size());
    for (const auto& entry : procs_) procs.push_back(entry);
  }
  for (const auto& [key, proc] : procs) {
    {
      std::lock_guard<std::mutex> lock(proc->mu);
      if (!proc->exited) proc->stop_requested = true;
    }
    if (!proc->exited.load()) {
      kill(-proc->pid, SIGKILL);
      kill(proc->pid, SIGKILL);
      std::unique_lock<std::mutex> lock(proc->mu);
      proc->cv.wait_for(lock, std::chrono::seconds(5),
                        [&] { return proc->exited.load(); });
    }
    join_proc(proc);
    logger_.log(LogLevel::Info, "supervisor", "process reaped on shutdown",
                [&] {
                  json::Value fields = json::Value::object();
                  fields.set("key", json::Value(key));
                  return fields;
                }());
  }
}

}  // namespace hmcsm
