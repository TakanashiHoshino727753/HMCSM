#pragma once

#include <string>

#include "core/json.h"

namespace hmcsm {

class EventBus;
class InstanceRegistry;
class Logger;
class Management;
struct Instance;

// 玩家管理：以 Minecraft 标准 JSON 文件为数据源，在 Path Guard 约束下读写。
//
// 支持的文件（均位于实例根目录）：
//   whitelist.json       白名单
//   ops.json             管理员（OP）
//   banned-players.json  封禁玩家
//   banned-ips.json      封禁 IP
//   usercache.json       用户缓存（只读）
//
// 所有写入都走 Management 审计（L2），与 file.write 同级。读操作不产生审计。
class PlayerManager {
 public:
  PlayerManager(InstanceRegistry& registry, Management& management,
                Logger& logger, EventBus& bus);

  // category: whitelist | ops | banned_players | banned_ips | usercache
  json::Value list(const std::string& instance_id,
                   const std::string& category);

  // spec 必须包含 action，取值：
  //   whitelist_add    {uuid, name}
  //   whitelist_remove {uuid}
  //   op_add           {uuid, name, level?}
  //   op_remove        {uuid}
  //   ban_player       {uuid, name, reason?, expires?}
  //   unban_player     {uuid}
  //   ban_ip           {ip, reason?, expires?}
  //   unban_ip         {ip}
  // 返回该类别更新后的列表。
  json::Value update(const std::string& instance_id, const json::Value& spec);

 private:
  json::Value read_array(const Instance& instance, const std::string& file);
  void write_array(const Instance& instance, const std::string& file,
                   const json::Value& arr);
  int find_index(const json::Value& arr, const std::string& key,
                 const std::string& value) const;
  void publish(const std::string& type, const std::string& instance_id,
               json::Value payload);
  static void validate_uuid(const std::string& uuid);
  static void validate_ip(const std::string& ip);

  InstanceRegistry& registry_;
  Management& management_;
  Logger& logger_;
  EventBus& bus_;
};

}  // namespace hmcsm
