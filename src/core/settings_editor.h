#pragma once

#include <string>
#include <vector>

#include "core/file_service.h"
#include "core/instance_registry.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/management.h"

namespace hmcsm {

// server.properties 编辑器：保留注释与未知键，原子写入。
class SettingsEditor {
 public:
  SettingsEditor(InstanceRegistry& registry, Management& management,
                 Logger& logger);

  json::Value get(const std::string& instance_id);
  json::Value set(const std::string& instance_id, const json::Value& updates);

  static json::Value parse(const std::string& text);
  static std::string apply(const std::string& original,
                           const json::Value& updates);

 private:
  InstanceRegistry& registry_;
  Management& management_;
  Logger& logger_;
};

}  // namespace hmcsm
