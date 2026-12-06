#pragma once

#include <string>

#include "core/event_bus.h"
#include "core/logging.h"
#include "core/storage.h"

namespace hmcsm {

enum class RiskLevel { L0 = 0, L1 = 1, L2 = 2, L3 = 3, L4 = 4 };

const char* risk_level_name(RiskLevel level);

// 最小 Management：敏感动作分级、审计与审批闸门。
// M1 尚无审批渠道：L0-L2 自动执行并审计，L3/L4 直接拒绝。
class Management {
 public:
  Management(Storage& storage, Logger& logger, EventBus& bus);

  // 通过则写入审计；L3/L4 写入 blocked 审计后抛出 Error(kErrConflict)。
  void authorize(const std::string& action, const std::string& target,
                 const std::string& detail = {},
                 const std::string& actor = "local");

  static RiskLevel risk_of(const std::string& action);

 private:
  Storage& storage_;
  Logger& logger_;
  EventBus& bus_;
};

}  // namespace hmcsm
