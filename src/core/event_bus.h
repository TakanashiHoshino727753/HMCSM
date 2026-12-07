#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/json.h"

namespace hmcsm {

struct Event {
  uint64_t seq = 0;
  int64_t ts_ms = 0;
  std::string type;
  std::string level = "info";
  std::string instance_id;
  json::Value payload = json::Value::object();

  std::string dump_json() const;
};

// 进程内事件总线：发布与订阅解耦，有界队列 + 独立分发线程。
// 普通事件直接分发；敏感事件的策略与审计由 Management 层负责（M0 尚未引入）。
class EventBus {
 public:
  using Handler = std::function<void(const Event&)>;

  EventBus();
  ~EventBus();

  EventBus(const EventBus&) = delete;
  EventBus& operator=(const EventBus&) = delete;

  uint64_t subscribe(Handler handler);
  void unsubscribe(uint64_t id);
  void publish(Event event);
  void shutdown();

  // 从热环形缓冲回放序号大于 since_seq 的事件，最多 limit 条。
  std::vector<Event> recent(uint64_t since_seq, size_t limit) const;

  uint64_t dropped_count() const { return dropped_.load(); }

 private:
  void dispatch_loop();

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Event> queue_;
  std::deque<Event> history_;
  std::unordered_map<uint64_t, Handler> handlers_;
  bool stopping_ = false;
  std::thread worker_;
  uint64_t next_sub_ = 1;
  std::atomic<uint64_t> next_seq_{1};
  std::atomic<uint64_t> dropped_{0};
};

}  // namespace hmcsm
