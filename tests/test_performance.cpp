#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>

#include "core/common.h"
#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/performance.h"
#include "core/storage.h"
#include "test_framework.h"

TEST(performance_parses_proc_stat) {
  const std::string text =
      "1234 (java) S 1 1234 1234 0 -1 4194560 0 0 0 0 100 50 0 0 20 0 4 0 "
      "5000 123456789 100 18446744073709551615";
  hmcsm::ProcStat stat;
  CHECK(hmcsm::PerformanceMonitor::parse_proc_stat(text, &stat));
  CHECK(stat.cpu_seconds > 0.0);
  CHECK_EQ(stat.threads, 4);
  CHECK_EQ(stat.start_ticks, static_cast<int64_t>(5000));
  CHECK_EQ(stat.rss_pages, static_cast<int64_t>(100));
  CHECK(!hmcsm::PerformanceMonitor::parse_proc_stat("broken", &stat));
}

TEST(performance_parses_meminfo_and_loadavg) {
  int64_t total = 0;
  int64_t available = 0;
  CHECK(hmcsm::PerformanceMonitor::parse_meminfo(
      "MemTotal:       16000000 kB\nMemFree:  1000000 kB\n"
      "MemAvailable:    8000000 kB\n",
      &total, &available));
  CHECK_EQ(total, static_cast<int64_t>(16000000) * 1024);
  CHECK_EQ(available, static_cast<int64_t>(8000000) * 1024);
  double one = 0.0;
  double five = 0.0;
  double fifteen = 0.0;
  CHECK(hmcsm::PerformanceMonitor::parse_loadavg("0.50 1.25 2.00 1/100 1234",
                                                 &one, &five, &fifteen));
  CHECK_EQ(one, 0.5);
  CHECK_EQ(fifteen, 2.0);
}

TEST(performance_parses_tps_and_overload) {
  const auto tps = hmcsm::PerformanceMonitor::parse_console_line(
      "[12:00:00 INFO]: TPS from last 1m, 5m, 15m: 19.9, 20.0, 20.0");
  CHECK(tps.has_tps());
  CHECK(tps.tps_1m > 19.8 && tps.tps_1m < 20.0);
  CHECK_EQ(tps.tps_15m, 20.0);
  CHECK(tps.updated_at > 0);

  const auto mspt = hmcsm::PerformanceMonitor::parse_console_line(
      "MSPT from last 1m, 5m, 15m: 1.5, 2.0, 2.5");
  CHECK_EQ(mspt.mspt_1m, 1.5);
  CHECK_EQ(mspt.mspt_15m, 2.5);

  const auto overload = hmcsm::PerformanceMonitor::parse_console_line(
      "[Server thread/WARN]: Can't keep up! Is the server overloaded? Running "
      "12345ms or 246 ticks behind");
  CHECK_EQ(overload.last_overload_ms, static_cast<int64_t>(12345));
  CHECK_EQ(overload.last_overload_ticks, static_cast<int64_t>(246));

  const auto none =
      hmcsm::PerformanceMonitor::parse_console_line("starting minecraft server");
  CHECK(!none.has_tps());
  CHECK_EQ(none.updated_at, static_cast<int64_t>(0));
}

TEST(performance_samples_self_process_and_history) {
  const std::string dir = test::make_temp_dir("hmcsm-perf");
  hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
  hmcsm::Storage storage(dir + "/hmcsm.db");
  hmcsm::EventBus bus;
  hmcsm::InstanceRegistry registry(storage, logger);
  hmcsm::PerformanceMonitor monitor(dir, registry, logger, bus, 50, false);

  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("name", hmcsm::json::Value("perf"));
  spec.set("root_dir", hmcsm::json::Value(dir + "/perf"));
  const std::string id = registry.create(spec).id;
  registry.set_status(id, "starting");
  registry.set_status(id, "running");
  registry.update_runtime(id, [](hmcsm::Instance& instance) {
    instance.pid = static_cast<int64_t>(getpid());
  });

  monitor.record_console(id, "TPS from last 1m, 5m, 15m: 18.0, 19.0, 20.0");
  monitor.sample_now();
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  monitor.sample_now();

  const auto sample = monitor.latest_sample(id);
  CHECK(sample.has_value());
  if (sample.has_value()) {
    CHECK(sample->alive);
    CHECK(sample->rss_bytes > 0);
    CHECK(sample->threads > 0);
    CHECK(sample->cpu_percent >= 0.0);
    CHECK_EQ(sample->tps.tps_1m, 18.0);
  }

  const auto history = monitor.history(id, 10);
  CHECK(history.as_array().size() >= 2);
  const auto latest = monitor.latest(id);
  CHECK_EQ(latest.get_string("instance_id"), id);
  CHECK(latest.find("sample") != nullptr);

  const auto system = monitor.system();
  CHECK(system.get_int("cpu_count") >= 1);
  const auto* memory = system.find("memory");
  CHECK(memory != nullptr && memory->get_int("total_bytes") > 0);
  const auto* instances = system.find("instances");
  CHECK(instances != nullptr && instances->as_array().size() == 1);
  test::remove_tree(dir);
}
