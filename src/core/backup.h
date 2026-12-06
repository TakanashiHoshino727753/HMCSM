#pragma once

#include <cstdint>
#include <string>

#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/storage.h"

namespace hmcsm {

// 备份管理（M1）：本地全量快照，ZIP（不压缩）打包 + JSON 清单。
class BackupManager {
 public:
  BackupManager(std::string data_dir, Storage& storage,
                InstanceRegistry& registry, Logger& logger, EventBus& bus);

  // 立即创建快照；一致性处理（save-off / save-all）由调用方负责。
  json::Value create(const std::string& instance_id);
  json::Value list(const std::string& instance_id);

 private:
  std::string data_dir_;
  Storage& storage_;
  InstanceRegistry& registry_;
  Logger& logger_;
  EventBus& bus_;
};

}  // namespace hmcsm
