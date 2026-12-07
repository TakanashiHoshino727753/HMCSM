#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/event_bus.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/storage.h"

namespace hmcsm {

// M2：配对与设备信任列表。
// - create_code 在控制器侧生成长度 8 的限时配对码（默认 10 分钟）。
// - exchange 客户端用码换取长期设备令牌（仅返回一次明文，哈希入库）。
// - verify_token 供 WSS / HTTP 鉴权使用；revoke 吊销设备。
class PairingManager {
 public:
  PairingManager(Storage& storage, Logger& logger, EventBus& bus);

  json::Value create_code(const std::string& device_name,
                          int ttl_seconds = 600);
  json::Value exchange(const std::string& code,
                       const std::string& device_name);
  std::string verify_token(const std::string& token);
  std::vector<json::Value> list_devices();
  void revoke(const std::string& device_id);

 private:
  Storage& storage_;
  Logger& logger_;
  EventBus& bus_;
  mutable std::mutex mu_;
  // device_id -> 上次写 last_seen 的毫秒时间，用于节流 DB 更新。
  std::unordered_map<std::string, int64_t> last_seen_cache_;
};

}  // namespace hmcsm
