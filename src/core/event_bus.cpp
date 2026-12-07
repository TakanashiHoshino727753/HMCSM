#include "core/event_bus.h"

#include <utility>
#include <vector>

#include "core/common.h"

namespace hmcsm {
namespace {
constexpr size_t kMaxQueue = 8192;
constexpr size_t kMaxHistory = 512;
}

EventBus::EventBus() { worker_ = std::thread([this] { dispatch_loop(); }); }

EventBus::~EventBus() { shutdown(); }

uint64_t EventBus::subscribe(Handler handler) {
  std::lock_guard<std::mutex> lock(mu_);
  const uint64_t id = next_sub_++;
  handlers_.emplace(id, std::move(handler));
  return id;
}

void EventBus::unsubscribe(uint64_t id) {
  std::lock_guard<std::mutex> lock(mu_);
  handlers_.erase(id);
}

void EventBus::publish(Event event) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopping_) return;
    if (event.seq == 0) event.seq = next_seq_.fetch_add(1);
    if (event.ts_ms == 0) event.ts_ms = now_ms();
    history_.push_back(event);
    while (history_.size() > kMaxHistory) history_.pop_front();
    if (queue_.size() >= kMaxQueue) {
      queue_.pop_front();
      dropped_.fetch_add(1);
    }
    queue_.push_back(std::move(event));
  }
  cv_.notify_one();
}

void EventBus::shutdown() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopping_) return;
    stopping_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

std::vector<Event> EventBus::recent(uint64_t since_seq, size_t limit) const {
  std::vector<Event> out;
  if (limit == 0) return out;
  std::lock_guard<std::mutex> lock(mu_);
  for (const auto& event : history_) {
    if (event.seq <= since_seq) continue;
    out.push_back(event);
    if (out.size() >= limit) break;
  }
  return out;
}

void EventBus::dispatch_loop() {
  while (true) {
    std::vector<Handler> handlers;
    Event event;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
      if (stopping_ && queue_.empty()) return;
      event = std::move(queue_.front());
      queue_.pop_front();
      handlers.reserve(handlers_.size());
      for (const auto& [id, handler] : handlers_) {
        handlers.push_back(handler);
      }
    }
    for (const auto& handler : handlers) {
      try {
        handler(event);
      } catch (...) {
        // 订阅者异常不得影响总线与其他订阅者。
      }
    }
  }
}

std::string Event::dump_json() const {
  json::Value value = json::Value::object();
  value.set("seq", json::Value(seq));
  value.set("ts_ms", json::Value(ts_ms));
  value.set("type", json::Value(type));
  value.set("level", json::Value(level));
  if (!instance_id.empty()) {
    value.set("instance_id", json::Value(instance_id));
  }
  value.set("payload", payload);
  return value.dump();
}

}  // namespace hmcsm
