#pragma once

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/instance.h"
#include "core/logging.h"
#include "core/storage.h"

namespace hmcsm {

// 实例注册表：内存缓存 + SQLite 持久化，负责状态机校验与端口自动分配。
class InstanceRegistry {
 public:
  InstanceRegistry(Storage& storage, Logger& logger);

  InstanceRegistry(const InstanceRegistry&) = delete;
  InstanceRegistry& operator=(const InstanceRegistry&) = delete;

  Instance create(const json::Value& spec);
  std::vector<Instance> list();
  std::optional<Instance> get(const std::string& id);
  Instance require(const std::string& id);
  void remove(const std::string& id);

  void set_status(const std::string& id, const std::string& status);
  // 在锁内修改运行时字段并持久化。
  void update_runtime(const std::string& id,
                      const std::function<void(Instance&)>& mutator);

  // 启动时核对上次运行状态：M0 未实现进程接管，遗留运行态一律标记 crashed。
  void reconcile_after_restart();

 private:
  int allocate_port_locked(int requested);

  std::mutex mu_;
  Storage& storage_;
  Logger& logger_;
  std::unordered_map<std::string, Instance> cache_;
};

}  // namespace hmcsm
