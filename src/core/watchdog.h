#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/performance.h"

namespace hmcsm {

struct WatchDogConfig {
  bool enabled = true;
  bool auto_restart_on_crash = false;
  int max_restarts = 3;
  int restart_window_sec = 300;
  int restart_delay_sec = 5;
  int console_silence_sec = 0;  // 0 表示关闭
  double min_tps = 5.0;         // <=0 表示关闭低 TPS 告警
  int tps_strikes = 3;
  int check_interval_sec = 5;

  json::Value to_json() const;
};

// WatchDog：崩溃循环检测、低 TPS 告警、控制台静默告警与可选自动重启。
// 默认只告警、不自动重启；自动重启受窗口内次数限制，避免崩溃循环。
class WatchDog {
 public:
  using RestartFn = std::function<bool(const std::string&)>;

  WatchDog(std::string data_dir, InstanceRegistry& registry,
           PerformanceMonitor& performance, Logger& logger, EventBus& bus,
           RestartFn restart, int tick_ms = 5000, bool background = true);
  ~WatchDog();

  WatchDog(const WatchDog&) = delete;
  WatchDog& operator=(const WatchDog&) = delete;

  json::Value config();
  // 支持部分字段更新；非法值抛 InvalidArgument。返回更新后的完整配置。
  json::Value update_config(const json::Value& updates);
  json::Value status();

  void on_start(const std::string& instance_id);
  void on_manual_stop(const std::string& instance_id);
  void on_exit(const std::string& instance_id, int exit_code,
               bool stop_requested);
  void record_output(const std::string& instance_id);
  void forget(const std::string& instance_id);

  void start();
  void tick_now();
  void stop();

  static WatchDogConfig parse_config(const json::Value& value,
                                     const WatchDogConfig& base);

 private:
  struct InstanceState {
    int64_t last_output_ms = 0;
    int low_tps_strikes = 0;
    std::deque<int64_t> crashes;
    std::deque<int64_t> restarts;
    std::string last_alert;
    int64_t last_alert_ms = 0;
  };

  void loop();
  void load();
  void save_locked();
  void publish_alert(const std::string& instance_id, const std::string& kind,
                     const std::string& message, const std::string& level);

  std::string data_dir_;
  InstanceRegistry& registry_;
  PerformanceMonitor& performance_;
  Logger& logger_;
  EventBus& bus_;
  RestartFn restart_;

  mutable std::mutex mu_;
  WatchDogConfig config_;
  std::unordered_map<std::string, InstanceState> states_;
  std::unordered_map<std::string, int64_t> pending_restarts_;

  std::mutex loop_mu_;
  std::condition_variable cv_;
  bool stopping_ = false;
  int tick_ms_;
  std::thread worker_;
};

}  // namespace hmcsm
