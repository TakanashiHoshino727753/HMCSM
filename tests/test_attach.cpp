#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "core/common.h"
#include "core/json.h"
#include "core/kernel.h"
#include "core/logging.h"
#include "core/process_supervisor.h"
#include "core/run_lock.h"
#include "test_framework.h"

namespace {

pid_t fork_sleep(int seconds) {
  const pid_t pid = fork();
  if (pid == 0) {
    const std::string cmd = "sleep " + std::to_string(seconds);
    execl("/bin/sh", "sh", "-c", cmd.c_str(), nullptr);
    _exit(127);
  }
  return pid;
}

void reap(pid_t pid) {
  if (pid <= 0) return;
  int status = 0;
  waitpid(pid, &status, 0);
}

int error_code_of(const std::function<void()>& fn) {
  try {
    fn();
  } catch (const hmcsm::Error& e) {
    return e.code();
  } catch (...) {
    return -1;
  }
  return 0;
}

}  // namespace

TEST(run_lock_write_validate_and_reuse_detection) {
  const std::string dir = test::make_temp_dir("hmcsm-lock");
  const std::string lock_path = dir + "/run/inst.lock";

  const pid_t child = fork_sleep(30);
  CHECK(child > 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const auto jiffies = hmcsm::pid_start_jiffies(child);
  CHECK(jiffies.has_value());
  CHECK(hmcsm::pid_alive(child));

  hmcsm::RunLockInfo info;
  info.pid = child;
  info.start_jiffies = *jiffies;
  info.kernel_pid = ::getpid();
  info.instance_id = "inst";
  hmcsm::write_run_lock(lock_path, info);

  const auto read_back = hmcsm::read_run_lock(lock_path);
  CHECK(read_back.has_value());
  CHECK_EQ(static_cast<int>(read_back->pid), static_cast<int>(child));
  CHECK_EQ(read_back->start_jiffies, *jiffies);
  CHECK(hmcsm::validate_run_lock(*read_back));

  // PID 复用防护：starttime 不一致应判定无效。
  hmcsm::RunLockInfo reused = *read_back;
  reused.start_jiffies = *jiffies + 123456;
  CHECK(!hmcsm::validate_run_lock(reused));

  // 进程退出后租约失效。
  kill(child, SIGKILL);
  reap(child);
  CHECK(!hmcsm::pid_alive(child));
  CHECK(!hmcsm::validate_run_lock(*read_back));

  // 不存在的锁返回 nullopt。
  CHECK(!hmcsm::read_run_lock(dir + "/run/missing.lock").has_value());

  test::remove_tree(dir);
}

TEST(process_supervisor_attach_and_stop) {
  const std::string dir = test::make_temp_dir("hmcsm-sup");
  hmcsm::Logger logger(dir + "/logs");
  logger.set_stderr_level(hmcsm::LogLevel::Warn);
  hmcsm::ProcessSupervisor supervisor(logger);

  const pid_t child = fork_sleep(30);
  CHECK(child > 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const auto jiffies = hmcsm::pid_start_jiffies(child);
  CHECK(jiffies.has_value());

  hmcsm::ProcessCallbacks cb;
  CHECK(supervisor.attach("k", child, *jiffies, dir, std::move(cb)));
  CHECK(supervisor.managed("k"));
  CHECK(supervisor.is_attached("k"));
  CHECK(supervisor.running("k"));
  // 接管的外部进程没有 stdin 管道。
  CHECK(!supervisor.send("k", "list"));

  // 错误的 starttime 应抛出 conflict（PID 复用）。
  CHECK_EQ(error_code_of([&] {
    supervisor.attach("k2", child, *jiffies + 99999, dir,
                      hmcsm::ProcessCallbacks{});
  }), hmcsm::kErrConflict);

  CHECK(supervisor.stop("k", true));
  // 给 monitor 线程一点时间检测到进程退出。
  for (int i = 0; i < 50 && hmcsm::pid_alive(child); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK(!hmcsm::pid_alive(child));
  CHECK(!supervisor.running("k"));
  reap(child);

  // 已退出进程不可再 attach。
  CHECK_EQ(error_code_of([&] {
    supervisor.attach("k3", child, *jiffies, dir,
                      hmcsm::ProcessCallbacks{});
  }), hmcsm::kErrNotFound);

  test::remove_tree(dir);
}

TEST(kernel_attach_instance_valid_and_invalid) {
  const std::string dir = test::make_temp_dir("hmcsm-kattach");
  hmcsm::Kernel kernel(dir);
  kernel.set_console_log_level(hmcsm::LogLevel::Warn);

  auto make_spec = [&](const std::string& name, const std::string& root) {
    hmcsm::json::Value spec = hmcsm::json::Value::object();
    spec.set("name", hmcsm::json::Value(name));
    spec.set("root_dir", hmcsm::json::Value(root));
    hmcsm::json::Value cmd = hmcsm::json::Value::array();
    cmd.push_back(hmcsm::json::Value("/bin/sh"));
    cmd.push_back(hmcsm::json::Value("-c"));
    cmd.push_back(hmcsm::json::Value("sleep 30"));
    spec.set("command", std::move(cmd));
    return spec;
  };

  // 1) 有效接管：实例已由"另一控制器"启动并写好租约。
  const auto created1 = kernel.create_instance(make_spec("a", dir + "/a"));
  const std::string id1 = created1.get_string("id");
  const pid_t child1 = fork_sleep(30);
  CHECK(child1 > 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const auto jiffies1 = hmcsm::pid_start_jiffies(child1);
  CHECK(jiffies1.has_value());
  {
    hmcsm::RunLockInfo info;
    info.pid = child1;
    info.start_jiffies = *jiffies1;
    info.kernel_pid = ::getpid();
    info.instance_id = id1;
    hmcsm::write_run_lock(dir + "/run/" + id1 + ".lock", info);
  }

  const auto attached = kernel.attach_instance(id1);
  CHECK_EQ(attached.get_string("status"), std::string("running"));
  CHECK_EQ(kernel.instance_status(id1).get_string("status"),
           std::string("running"));

  // 重复接管应冲突。
  CHECK_EQ(error_code_of([&] { kernel.attach_instance(id1); }),
           hmcsm::kErrConflict);

  // 2) starttime 错误 → 租约无效，冲突。
  const auto created2 = kernel.create_instance(make_spec("b", dir + "/b"));
  const std::string id2 = created2.get_string("id");
  const pid_t child2 = fork_sleep(30);
  CHECK(child2 > 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  {
    hmcsm::RunLockInfo info;
    info.pid = child2;
    info.start_jiffies = *hmcsm::pid_start_jiffies(child2) + 999999;
    info.kernel_pid = ::getpid();
    info.instance_id = id2;
    hmcsm::write_run_lock(dir + "/run/" + id2 + ".lock", info);
  }
  CHECK_EQ(error_code_of([&] { kernel.attach_instance(id2); }),
           hmcsm::kErrConflict);

  // 3) 没有租约 → 不可接管。
  const auto created3 = kernel.create_instance(make_spec("c", dir + "/c"));
  const std::string id3 = created3.get_string("id");
  CHECK_EQ(error_code_of([&] { kernel.attach_instance(id3); }),
           hmcsm::kErrNotFound);

  // 清理：由内核管理的 child1 通过 stop_instance 停止；其余手动回收。
  kernel.stop_instance(id1, true);
  for (int i = 0; i < 50 && hmcsm::pid_alive(child1); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK(!hmcsm::pid_alive(child1));
  reap(child1);

  kill(child2, SIGKILL);
  reap(child2);

  test::remove_tree(dir);
}
