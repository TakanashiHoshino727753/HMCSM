#include <chrono>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "core/common.h"
#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/performance.h"
#include "core/storage.h"
#include "core/watchdog.h"
#include "test_framework.h"

namespace {

struct Alerts {
  std::mutex mutex;
  std::map<std::string, int> kinds;

  int count(const std::string& kind) {
    std::lock_guard<std::mutex> lock(mutex);
    return kinds[kind];
  }
};

void count_alert(const hmcsm::Event& event, Alerts* alerts) {
  if (event.type != "watchdog.alert") return;
  const std::string kind = event.payload.get_string("kind");
  std::lock_guard<std::mutex> lock(alerts->mutex);
  alerts->kinds[kind] += 1;
}

bool wait_alert(Alerts& alerts, const std::string& kind, int timeout_ms = 2000) {
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (alerts.count(kind) >= 1) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return alerts.count(kind) >= 1;
}

struct Fixture {
  explicit Fixture(const std::string& directory)
      : dir(directory),
        logger(dir + "/logs", hmcsm::LogLevel::Error),
        storage(dir + "/hmcsm.db"),
        bus(),
        registry(storage, logger),
        performance(dir, registry, logger, bus, 50, false),
        restarts(0),
        watchdog(dir, registry, performance, logger, bus,
                 [this](const std::string&) {
                   ++restarts;
                   return true;
                 },
                 50, false),
        subscription(bus.subscribe(
            [this](const hmcsm::Event& event) { count_alert(event, &alerts); })) {}

  ~Fixture() { bus.unsubscribe(subscription); }

  std::string create_running_instance() {
    hmcsm::json::Value spec = hmcsm::json::Value::object();
    spec.set("name", hmcsm::json::Value("watch"));
    spec.set("root_dir", hmcsm::json::Value(dir + "/watch"));
    const std::string id = registry.create(spec).id;
    registry.set_status(id, "starting");
    registry.set_status(id, "running");
    return id;
  }

  std::string dir;
  hmcsm::Logger logger;
  hmcsm::Storage storage;
  hmcsm::EventBus bus;
  hmcsm::InstanceRegistry registry;
  hmcsm::PerformanceMonitor performance;
  int restarts;
  hmcsm::WatchDog watchdog;
  Alerts alerts;
  uint64_t subscription;
};

}  // namespace

TEST(watchdog_config_persists_and_validates) {
  const std::string dir = test::make_temp_dir("hmcsm-watchdog");
  Fixture fixture(dir);
  hmcsm::json::Value updates = hmcsm::json::Value::parse(
      R"({"auto_restart_on_crash":true,"max_restarts":1,)"
      R"("restart_window_sec":30,"restart_delay_sec":0,)"
      R"("console_silence_sec":0,"min_tps":5,"tps_strikes":2})");
  const auto config = fixture.watchdog.update_config(updates);
  CHECK(config.get_bool("auto_restart_on_crash"));
  CHECK_EQ(config.get_int("max_restarts"), static_cast<int64_t>(1));
  CHECK(std::filesystem::exists(dir + "/watchdog.json"));

  hmcsm::WatchDog reloaded(dir, fixture.registry, fixture.performance,
                           fixture.logger, fixture.bus,
                           [](const std::string&) { return true; }, 50, false);
  CHECK(reloaded.config().get_bool("auto_restart_on_crash"));

  CHECK_THROWS_AS(
      fixture.watchdog.update_config(
          hmcsm::json::Value::parse(R"({"max_restarts":999})")),
      hmcsm::Error);
  test::remove_tree(dir);
}

TEST(watchdog_detects_low_tps_and_console_silence) {
  const std::string dir = test::make_temp_dir("hmcsm-watchdog-alerts");
  Fixture fixture(dir);
  const std::string id = fixture.create_running_instance();
  fixture.watchdog.update_config(hmcsm::json::Value::parse(
      R"({"min_tps":10,"tps_strikes":2,"console_silence_sec":1,)"
      R"("restart_window_sec":30})"));
  fixture.watchdog.on_start(id);
  fixture.performance.record_console(
      id, "TPS from last 1m, 5m, 15m: 3.0, 4.0, 5.0");
  fixture.performance.sample_now();

  fixture.watchdog.tick_now();
  fixture.watchdog.tick_now();
  CHECK(wait_alert(fixture.alerts, "low_tps"));

  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  fixture.watchdog.tick_now();
  CHECK(wait_alert(fixture.alerts, "console_silence"));
  test::remove_tree(dir);
}

TEST(watchdog_restarts_once_then_reports_crash_loop) {
  const std::string dir = test::make_temp_dir("hmcsm-watchdog-restart");
  Fixture fixture(dir);
  const std::string id = fixture.create_running_instance();
  fixture.watchdog.update_config(hmcsm::json::Value::parse(
      R"({"auto_restart_on_crash":true,"max_restarts":1,)"
      R"("restart_window_sec":30,"restart_delay_sec":0,)"
      R"("min_tps":0,"console_silence_sec":0})"));
  fixture.watchdog.on_start(id);

  fixture.watchdog.on_exit(id, 1, false);
  fixture.watchdog.tick_now();
  CHECK_EQ(fixture.restarts, 1);
  CHECK(wait_alert(fixture.alerts, "restart_scheduled"));
  CHECK(wait_alert(fixture.alerts, "restarted"));

  fixture.watchdog.on_exit(id, 1, false);
  fixture.watchdog.tick_now();
  CHECK_EQ(fixture.restarts, 1);
  CHECK(wait_alert(fixture.alerts, "crash_loop"));

  fixture.watchdog.on_exit(id, 0, true);
  const auto status = fixture.watchdog.status();
  const auto* instances = status.find("instances");
  CHECK(instances != nullptr && instances->as_array().size() == 1);
  test::remove_tree(dir);
}
