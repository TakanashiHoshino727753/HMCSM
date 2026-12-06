#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/process_supervisor.h"
#include "core/storage.h"

namespace hmcsm {

// 内核编排层：把实例注册表、进程监督、事件总线与持久化串成可用的纵向切片。
class Kernel {
 public:
  explicit Kernel(std::string data_dir);
  ~Kernel();

  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;

  const std::string& data_dir() const { return data_dir_; }
  Logger& logger() { return logger_; }
  EventBus& events() { return bus_; }
  InstanceRegistry& registry() { return registry_; }
  void set_console_log_level(LogLevel level);

  json::Value create_instance(const json::Value& spec);
  std::vector<json::Value> list_instances();
  json::Value get_instance(const std::string& id);
  json::Value instance_status(const std::string& id);
  void delete_instance(const std::string& id);
  void start_instance(const std::string& id);
  void stop_instance(const std::string& id, bool force);
  std::string instance_logs(const std::string& id, int max_lines);

  void shutdown();

 private:
  void publish(const std::string& type, const std::string& instance_id,
               json::Value payload, const std::string& level = "info");
  void handle_process_exit(const std::string& id, int exit_code,
                           bool stop_requested);

  std::string data_dir_;
  Logger logger_;
  Storage storage_;
  EventBus bus_;
  InstanceRegistry registry_;
  ProcessSupervisor supervisor_;
  std::mutex lifecycle_mu_;
  std::atomic<bool> shutting_down_{false};
};

}  // namespace hmcsm
