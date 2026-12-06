#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/event_bus.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/storage.h"

namespace hmcsm {

// Job 是长任务的稳定描述；运行时状态写入 SQLite，重启后无法续跑的任务标记失败。
struct Job {
  std::string id;
  std::string type;
  std::string target;
  std::string status = "queued";  // queued/running/succeeded/failed/canceled
  double progress = 0.0;
  std::string step;
  std::string error;
  json::Value result = json::Value::object();
  int priority = 0;
  bool cancellable = true;
  std::string idempotency_key;
  int64_t created_at = 0;
  int64_t started_at = 0;
  int64_t finished_at = 0;

  json::Value to_json() const;
};

class JobCenter;
class JobContext;

using JobRunner = std::function<void(JobContext&)>;

struct JobState {
  Job job;
  std::atomic<bool> canceled{false};
  bool terminal = false;
  double persisted_progress = -1.0;
  std::string persisted_step;
  JobRunner runner;
};

// 交给任务执行体的上下文：只暴露取消检查与进度上报。
class JobContext {
 public:
  JobContext(JobCenter& center, std::shared_ptr<JobState> state)
      : center_(center), state_(std::move(state)) {}

  const std::string& id() const { return state_->job.id; }
  bool cancel_requested() const { return state_->canceled.load(); }
  // 已请求取消时抛出 Canceled，供任务在检查点使用。
  void check_cancel() const;
  void progress(double fraction, const std::string& step = {});
  void set_result(json::Value result);

 private:
  JobCenter& center_;
  std::shared_ptr<JobState> state_;
};

// 任务中心：工作线程池、全局与每目标并发上限、取消、幂等键与持久化。
class JobCenter {
 public:
  JobCenter(Storage& storage, Logger& logger, EventBus& bus);
  ~JobCenter();

  JobCenter(const JobCenter&) = delete;
  JobCenter& operator=(const JobCenter&) = delete;

  json::Value submit(const std::string& type, const std::string& target,
                     const std::string& idempotency_key, int priority,
                     JobRunner runner);
  json::Value get(const std::string& id);
  json::Value list();
  // 返回 false 表示任务不存在或已结束。
  bool cancel(const std::string& id);
  void shutdown();

  size_t active_count() const;

 private:
  friend class JobContext;

  void update_progress(JobState& state, double fraction,
                       const std::string& step);
  void set_result(JobState& state, json::Value result);
  void persist_locked(const Job& job);
  void publish_event(const std::string& type, const Job& job);
  void worker_loop();
  bool runnable_locked(const Job& job) const;

  Storage& storage_;
  Logger& logger_;
  EventBus& bus_;

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::shared_ptr<JobState>> pending_;
  std::unordered_map<std::string, std::shared_ptr<JobState>> jobs_;
  std::unordered_map<std::string, std::string> idempotency_;
  std::unordered_map<std::string, int> running_by_target_;
  std::vector<std::thread> workers_;
  bool stopping_ = false;
  static constexpr size_t kWorkerCount = 2;
};

}  // namespace hmcsm
