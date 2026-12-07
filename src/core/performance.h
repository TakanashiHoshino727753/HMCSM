#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/json.h"
#include "core/logging.h"

namespace hmcsm {

// 从控制台输出解析出的 TPS / MSPT；-1 表示未知。
struct TpsReading {
  double tps_1m = -1.0;
  double tps_5m = -1.0;
  double tps_15m = -1.0;
  double mspt_1m = -1.0;
  double mspt_5m = -1.0;
  double mspt_15m = -1.0;
  int64_t last_overload_ms = 0;
  int64_t last_overload_ticks = 0;
  int64_t updated_at = 0;

  bool has_tps() const { return tps_1m >= 0.0; }
  json::Value to_json() const;
};

struct ProcStat {
  double cpu_seconds = 0.0;
  int threads = 0;
  int64_t start_ticks = 0;
  int64_t rss_pages = 0;
};

struct MetricSample {
  int64_t ts_ms = 0;
  bool alive = false;
  int64_t pid = 0;
  double cpu_percent = -1.0;
  int64_t rss_bytes = 0;
  int threads = 0;
  int64_t uptime_sec = 0;
  int64_t open_fds = -1;
  int64_t disk_total_bytes = 0;
  int64_t disk_free_bytes = 0;
  TpsReading tps;

  json::Value to_json() const;
};

struct SystemMetrics {
  int64_t ts_ms = 0;
  int cpu_count = 0;
  double load_1 = 0.0;
  double load_5 = 0.0;
  double load_15 = 0.0;
  int64_t memory_total_bytes = 0;
  int64_t memory_available_bytes = 0;
  int64_t uptime_sec = 0;
  std::string disk_path;
  int64_t disk_total_bytes = 0;
  int64_t disk_free_bytes = 0;

  json::Value to_json() const;
};

// 性能监控：周期采集进程与系统指标，保留内存环形历史，并从控制台输出解析 TPS。
// M1.5 为进程内实现；指标持久化与时序 rollup 在后续里程碑接入。
class PerformanceMonitor {
 public:
  PerformanceMonitor(std::string data_dir, InstanceRegistry& registry,
                     Logger& logger, EventBus& bus, int interval_ms = 2000,
                     bool background = true);
  ~PerformanceMonitor();

  PerformanceMonitor(const PerformanceMonitor&) = delete;
  PerformanceMonitor& operator=(const PerformanceMonitor&) = delete;

  void start();
  void sample_now();
  void stop();

  // 最新指标（包含实例状态）；实例不存在时抛 NotFound。
  json::Value latest(const std::string& instance_id);
  json::Value history(const std::string& instance_id, size_t limit);
  json::Value system();
  std::optional<MetricSample> latest_sample(const std::string& instance_id) const;

  // 控制台输出进入解析器，更新 TPS / MSPT / 过载信息。
  void record_console(const std::string& instance_id, const std::string& line);

  static TpsReading parse_console_line(const std::string& line);
  static bool parse_proc_stat(const std::string& text, ProcStat* out);
  static bool parse_meminfo(const std::string& text, int64_t* total,
                            int64_t* available);
  static bool parse_loadavg(const std::string& text, double* load_1,
                            double* load_5, double* load_15);

 private:
  void loop();
  MetricSample sample_instance(const Instance& instance);
  void refresh_system();
  int64_t read_uptime_seconds();
  int64_t count_open_fds(int64_t pid);

  std::string data_dir_;
  InstanceRegistry& registry_;
  Logger& logger_;
  EventBus& bus_;
  int interval_ms_;

  mutable std::mutex mu_;
  std::unordered_map<std::string, std::deque<MetricSample>> history_;
  std::unordered_map<std::string, MetricSample> latest_;
  std::unordered_map<std::string, TpsReading> tps_;
  SystemMetrics system_;

  struct CpuCursor {
    int64_t pid = 0;
    double cpu_seconds = 0.0;
    int64_t ts_ms = 0;
  };
  std::unordered_map<std::string, CpuCursor> cpu_;

  std::mutex loop_mu_;
  std::condition_variable cv_;
  bool stopping_ = false;
  std::thread worker_;

  static constexpr size_t kHistoryLimit = 300;
};

}  // namespace hmcsm
