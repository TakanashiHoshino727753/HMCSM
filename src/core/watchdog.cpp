#include "core/watchdog.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <vector>

#include "core/common.h"

namespace hmcsm {
namespace fs = std::filesystem;

json::Value WatchDogConfig::to_json() const {
  json::Value value = json::Value::object();
  value.set("enabled", json::Value(enabled));
  value.set("auto_restart_on_crash", json::Value(auto_restart_on_crash));
  value.set("max_restarts", json::Value(max_restarts));
  value.set("restart_window_sec", json::Value(restart_window_sec));
  value.set("restart_delay_sec", json::Value(restart_delay_sec));
  value.set("console_silence_sec", json::Value(console_silence_sec));
  value.set("min_tps", json::Value(min_tps));
  value.set("tps_strikes", json::Value(tps_strikes));
  value.set("check_interval_sec", json::Value(check_interval_sec));
  return value;
}

WatchDogConfig WatchDog::parse_config(const json::Value& value,
                                      const WatchDogConfig& base) {
  if (!value.is_object()) {
    throw_error(kErrInvalidArgument, "watchdog config must be an object");
  }
  WatchDogConfig config = base;
  if (value.find("enabled") != nullptr) {
    config.enabled = value.get_bool("enabled");
  }
  if (value.find("auto_restart_on_crash") != nullptr) {
    config.auto_restart_on_crash = value.get_bool("auto_restart_on_crash");
  }
  if (value.find("max_restarts") != nullptr) {
    config.max_restarts = static_cast<int>(value.get_int("max_restarts"));
  }
  if (value.find("restart_window_sec") != nullptr) {
    config.restart_window_sec =
        static_cast<int>(value.get_int("restart_window_sec"));
  }
  if (value.find("restart_delay_sec") != nullptr) {
    config.restart_delay_sec =
        static_cast<int>(value.get_int("restart_delay_sec"));
  }
  if (value.find("console_silence_sec") != nullptr) {
    config.console_silence_sec =
        static_cast<int>(value.get_int("console_silence_sec"));
  }
  if (value.find("min_tps") != nullptr) {
    config.min_tps = value.find("min_tps")->as_number();
  }
  if (value.find("tps_strikes") != nullptr) {
    config.tps_strikes = static_cast<int>(value.get_int("tps_strikes"));
  }
  if (value.find("check_interval_sec") != nullptr) {
    config.check_interval_sec =
        static_cast<int>(value.get_int("check_interval_sec"));
  }
  if (config.max_restarts < 0 || config.max_restarts > 100) {
    throw_error(kErrInvalidArgument, "max_restarts must be between 0 and 100");
  }
  if (config.restart_window_sec < 10 || config.restart_window_sec > 86400) {
    throw_error(kErrInvalidArgument,
                "restart_window_sec must be between 10 and 86400");
  }
  if (config.restart_delay_sec < 0 || config.restart_delay_sec > 3600) {
    throw_error(kErrInvalidArgument,
                "restart_delay_sec must be between 0 and 3600");
  }
  if (config.console_silence_sec < 0 || config.console_silence_sec > 86400) {
    throw_error(kErrInvalidArgument,
                "console_silence_sec must be between 0 and 86400");
  }
  if (config.min_tps < 0.0 || config.min_tps > 20.0) {
    throw_error(kErrInvalidArgument, "min_tps must be between 0 and 20");
  }
  if (config.tps_strikes < 1 || config.tps_strikes > 100) {
    throw_error(kErrInvalidArgument, "tps_strikes must be between 1 and 100");
  }
  if (config.check_interval_sec < 1 || config.check_interval_sec > 3600) {
    throw_error(kErrInvalidArgument,
                "check_interval_sec must be between 1 and 3600");
  }
  return config;
}

WatchDog::WatchDog(std::string data_dir, InstanceRegistry& registry,
                   PerformanceMonitor& performance, Logger& logger,
                   EventBus& bus, RestartFn restart, int tick_ms,
                   bool background)
    : data_dir_(std::move(data_dir)),
      registry_(registry),
      performance_(performance),
      logger_(logger),
      bus_(bus),
      restart_(std::move(restart)),
      tick_ms_(tick_ms > 100 ? tick_ms : 100) {
  load();
  if (background) worker_ = std::thread([this] { loop(); });
}

WatchDog::~WatchDog() { stop(); }

void WatchDog::start() {
  std::lock_guard<std::mutex> lock(loop_mu_);
  if (worker_.joinable()) return;
  stopping_ = false;
  worker_ = std::thread([this] { loop(); });
}

void WatchDog::stop() {
  {
    std::lock_guard<std::mutex> lock(loop_mu_);
    if (stopping_) return;
    stopping_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

void WatchDog::load() {
  const fs::path path = fs::path(data_dir_) / "watchdog.json";
  std::error_code ec;
  if (!fs::exists(path, ec) || ec) return;
  try {
    config_ = parse_config(
        json::Value::parse(read_file_contents(path.string())), config_);
  } catch (const std::exception& error) {
    logger_.log(LogLevel::Warn, "watchdog",
                "failed to load watchdog config; using defaults", [&] {
                  json::Value fields = json::Value::object();
                  fields.set("error", json::Value(error.what()));
                  return fields;
                }());
  }
}

void WatchDog::save_locked() {
  try {
    write_file_atomic((fs::path(data_dir_) / "watchdog.json").string(),
                      config_.to_json().dump());
  } catch (const std::exception& error) {
    logger_.log(LogLevel::Warn, "watchdog",
                "failed to persist watchdog config", [&] {
                  json::Value fields = json::Value::object();
                  fields.set("error", json::Value(error.what()));
                  return fields;
                }());
  }
}

json::Value WatchDog::config() {
  std::lock_guard<std::mutex> lock(mu_);
  return config_.to_json();
}

json::Value WatchDog::update_config(const json::Value& updates) {
  std::lock_guard<std::mutex> lock(mu_);
  config_ = parse_config(updates, config_);
  save_locked();
  if (!config_.enabled) pending_restarts_.clear();
  logger_.log(LogLevel::Info, "watchdog", "watchdog config updated",
              config_.to_json());
  return config_.to_json();
}

void WatchDog::publish_alert(const std::string& instance_id,
                             const std::string& kind,
                             const std::string& message,
                             const std::string& level) {
  Event event;
  event.type = "watchdog.alert";
  event.instance_id = instance_id;
  event.level = level;
  event.payload = json::Value::object();
  event.payload.set("kind", json::Value(kind));
  event.payload.set("message", json::Value(message));
  event.payload.set("ts_ms", json::Value(now_ms()));
  bus_.publish(std::move(event));
  logger_.log(level == "error" ? LogLevel::Error : LogLevel::Warn, "watchdog",
              message, [&] {
                json::Value fields = json::Value::object();
                fields.set("instance_id", json::Value(instance_id));
                fields.set("kind", json::Value(kind));
                return fields;
              }());
}

json::Value WatchDog::status() {
  const std::vector<Instance> instances = registry_.list();
  const int64_t now = now_ms();
  std::lock_guard<std::mutex> lock(mu_);
  json::Value value = json::Value::object();
  value.set("config", config_.to_json());
  json::Value list = json::Value::array();
  for (const auto& instance : instances) {
    InstanceState& state = states_[instance.id];
    const int64_t window_ms =
        static_cast<int64_t>(config_.restart_window_sec) * 1000;
    while (!state.crashes.empty() && state.crashes.front() < now - window_ms) {
      state.crashes.pop_front();
    }
    while (!state.restarts.empty() &&
           state.restarts.front() < now - window_ms) {
      state.restarts.pop_front();
    }
    json::Value item = json::Value::object();
    item.set("instance_id", json::Value(instance.id));
    item.set("name", json::Value(instance.name));
    item.set("status", json::Value(instance.status));
    item.set("last_output_ms", json::Value(state.last_output_ms));
    item.set("low_tps_strikes", json::Value(state.low_tps_strikes));
    item.set("crashes_in_window",
             json::Value(static_cast<int64_t>(state.crashes.size())));
    item.set("restarts_in_window",
             json::Value(static_cast<int64_t>(state.restarts.size())));
    item.set("last_alert", json::Value(state.last_alert));
    item.set("last_alert_ms", json::Value(state.last_alert_ms));
    item.set("pending_restart",
             json::Value(pending_restarts_.count(instance.id) != 0));
    list.push_back(std::move(item));
  }
  value.set("instances", std::move(list));
  return value;
}

void WatchDog::on_start(const std::string& instance_id) {
  const int64_t now = now_ms();
  std::lock_guard<std::mutex> lock(mu_);
  InstanceState& state = states_[instance_id];
  state.last_output_ms = now;
  state.low_tps_strikes = 0;
  state.last_alert.clear();
  state.last_alert_ms = 0;
  pending_restarts_.erase(instance_id);
}

void WatchDog::on_manual_stop(const std::string& instance_id) {
  std::lock_guard<std::mutex> lock(mu_);
  pending_restarts_.erase(instance_id);
  const auto found = states_.find(instance_id);
  if (found != states_.end()) {
    found->second.low_tps_strikes = 0;
    found->second.last_output_ms = now_ms();
  }
}

void WatchDog::record_output(const std::string& instance_id) {
  std::lock_guard<std::mutex> lock(mu_);
  states_[instance_id].last_output_ms = now_ms();
}

void WatchDog::forget(const std::string& instance_id) {
  std::lock_guard<std::mutex> lock(mu_);
  states_.erase(instance_id);
  pending_restarts_.erase(instance_id);
}

void WatchDog::on_exit(const std::string& instance_id, int exit_code,
                       bool stop_requested) {
  (void)exit_code;
  const int64_t now = now_ms();
  bool schedule = false;
  bool crash_loop = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    InstanceState& state = states_[instance_id];
    if (stop_requested) {
      pending_restarts_.erase(instance_id);
      state.low_tps_strikes = 0;
      state.last_output_ms = now;
      return;
    }
    const int64_t window_ms =
        static_cast<int64_t>(config_.restart_window_sec) * 1000;
    while (!state.crashes.empty() && state.crashes.front() < now - window_ms) {
      state.crashes.pop_front();
    }
    while (!state.restarts.empty() &&
           state.restarts.front() < now - window_ms) {
      state.restarts.pop_front();
    }
    state.crashes.push_back(now);
    state.last_output_ms = now;
    if (config_.enabled && config_.auto_restart_on_crash) {
      const int attempts = static_cast<int>(state.restarts.size());
      if (attempts < config_.max_restarts) {
        pending_restarts_[instance_id] =
            now + static_cast<int64_t>(config_.restart_delay_sec) * 1000;
        state.restarts.push_back(now);
        schedule = true;
      } else {
        crash_loop = true;
      }
    }
  }
  if (schedule) {
    publish_alert(instance_id, "restart_scheduled",
                  "watchdog scheduled an automatic restart after a crash",
                  "warn");
  }
  if (crash_loop) {
    publish_alert(instance_id, "crash_loop",
                  "watchdog stopped automatic restarts: crash loop threshold "
                  "reached",
                  "error");
  }
}

void WatchDog::tick_now() {
  const std::vector<Instance> instances = registry_.list();
  struct Snapshot {
    Instance instance;
    std::optional<MetricSample> sample;
  };
  std::vector<Snapshot> snapshots;
  snapshots.reserve(instances.size());
  for (const auto& instance : instances) {
    snapshots.push_back({instance, performance_.latest_sample(instance.id)});
  }

  struct Alert {
    std::string instance_id;
    std::string kind;
    std::string message;
    std::string level;
  };
  std::vector<Alert> alerts;
  std::vector<std::string> restarts;
  const int64_t now = now_ms();
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!config_.enabled) {
      pending_restarts_.clear();
      return;
    }
    for (const auto& snapshot : snapshots) {
      const Instance& instance = snapshot.instance;
      InstanceState& state = states_[instance.id];
      if (instance.status != "running" && instance.status != "starting") {
        state.low_tps_strikes = 0;
        continue;
      }
      if (state.last_output_ms == 0) state.last_output_ms = now;

      double tps = -1.0;
      if (snapshot.sample.has_value() &&
          snapshot.sample->tps.tps_1m >= 0.0) {
        tps = snapshot.sample->tps.tps_1m;
      }
      if (config_.min_tps > 0.0 && tps >= 0.0) {
        if (tps < config_.min_tps) {
          state.low_tps_strikes += 1;
          if (state.low_tps_strikes >= config_.tps_strikes &&
              now - state.last_alert_ms >=
                  static_cast<int64_t>(config_.check_interval_sec) * 1000) {
            state.last_alert = "low_tps";
            state.last_alert_ms = now;
            alerts.push_back({instance.id, "low_tps",
                              "instance TPS is below watchdog threshold (" +
                                  std::to_string(tps) + " < " +
                                  std::to_string(config_.min_tps) + ")",
                              "warn"});
          }
        } else {
          state.low_tps_strikes = 0;
        }
      }

      if (config_.console_silence_sec > 0 && state.last_output_ms > 0 &&
          now - state.last_output_ms >
              static_cast<int64_t>(config_.console_silence_sec) * 1000) {
        state.last_output_ms = now;
        state.last_alert = "console_silence";
        state.last_alert_ms = now;
        alerts.push_back({instance.id, "console_silence",
                          "instance console has been silent for " +
                              std::to_string(config_.console_silence_sec) +
                              " seconds",
                          "warn"});
      }
    }

    for (auto it = pending_restarts_.begin(); it != pending_restarts_.end();) {
      if (it->second <= now) {
        restarts.push_back(it->first);
        it = pending_restarts_.erase(it);
      } else {
        ++it;
      }
    }
  }

  for (const auto& alert : alerts) {
    publish_alert(alert.instance_id, alert.kind, alert.message, alert.level);
  }
  for (const auto& id : restarts) {
    bool ok = false;
    try {
      ok = restart_ && restart_(id);
    } catch (const std::exception&) {
      ok = false;
    }
    if (ok) {
      publish_alert(id, "restarted", "watchdog restarted the instance", "info");
    } else {
      publish_alert(id, "restart_failed",
                    "watchdog automatic restart failed", "error");
    }
  }
}

void WatchDog::loop() {
  while (true) {
    {
      std::unique_lock<std::mutex> lock(loop_mu_);
      cv_.wait_for(lock, std::chrono::milliseconds(tick_ms_),
                   [this] { return stopping_; });
      if (stopping_) return;
    }
    try {
      tick_now();
    } catch (const std::exception& error) {
      logger_.log(LogLevel::Warn, "watchdog", "watchdog tick failed", [&] {
        json::Value fields = json::Value::object();
        fields.set("error", json::Value(error.what()));
        return fields;
      }());
    }
  }
}

}  // namespace hmcsm
