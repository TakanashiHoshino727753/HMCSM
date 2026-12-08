#pragma once

#include <string>
#include <vector>

#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/management.h"

namespace hmcsm {

// 单条诊断发现。rule 为稳定标识；severity 取 error / warning / info。
struct DiagnosticFinding {
  std::string rule;
  std::string severity;
  std::string message;
  bool fixable = false;
  bool fixed = false;
  json::Value details;  // 可选结构化细节

  json::Value to_json() const;
};

// 实例健康诊断与自动修复（M3 自动化）。
// 规则全部本地、确定：
//   eula_not_accepted      实例未接受 EULA                      （error，可修复）
//   memory_below_minimum   堆内存低于建议下限                    （warning，可修复）
//   stale_run_lock         遗留 PID 租约已失效                   （warning，可修复）
//   duplicate_mod          同一 Mod id 存在多个启用版本          （warning，可修复）
class Diagnostics {
 public:
  Diagnostics(InstanceRegistry& registry, Management& management,
              Logger& logger, EventBus& bus, std::string data_dir);

  // 扫描实例，返回发现列表（JSON array）。
  json::Value scan(const std::string& instance_id);

  // 应用修复。rule 为空时修复所有可修复项；否则只修复指定规则。
  // 返回 { applied:[rule...], findings:[修复后的剩余发现...] }。
  json::Value apply(const std::string& instance_id, const std::string& rule);

  // 供离线测试的纯函数：判断 eula.txt 内容是否已接受。
  static bool eula_accepted(const std::string& content);

 private:
  std::vector<DiagnosticFinding> collect(const Instance& instance);
  void fix_eula(const Instance& instance, DiagnosticFinding& finding);
  void fix_memory(const Instance& instance, DiagnosticFinding& finding);
  void fix_stale_lock(const Instance& instance, DiagnosticFinding& finding);
  void fix_duplicate_mod(const Instance& instance,
                         DiagnosticFinding& finding);

  std::string run_lock_path(const std::string& instance_id) const;

  InstanceRegistry& registry_;
  Management& management_;
  Logger& logger_;
  EventBus& bus_;
  std::string data_dir_;
};

}  // namespace hmcsm
