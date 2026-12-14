#include "core/player_manager.h"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <system_error>

#include "core/common.h"
#include "core/event_bus.h"
#include "core/file_service.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/management.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

const char* category_file(const std::string& category) {
  if (category == "whitelist") return "whitelist.json";
  if (category == "ops") return "ops.json";
  if (category == "banned_players") return "banned-players.json";
  if (category == "banned_ips") return "banned-ips.json";
  if (category == "usercache") return "usercache.json";
  return nullptr;
}

std::string iso_now_utc() {
  std::time_t now = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&now, &tm);
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S +0000", &tm);
  return buffer;
}

std::string normalize_expires(const std::string& value) {
  if (value.empty()) return "forever";
  return value;
}

}  // namespace

PlayerManager::PlayerManager(InstanceRegistry& registry,
                             Management& management, Logger& logger,
                             EventBus& bus)
    : registry_(registry),
      management_(management),
      logger_(logger),
      bus_(bus) {}

json::Value PlayerManager::read_array(const Instance& instance,
                                      const std::string& file) {
  const fs::path target =
      PathGuard::resolve(instance.root_dir, file, /*must_exist=*/true);
  const std::string content = read_file_contents(target.string());
  if (content.empty()) return json::Value::array();
  const json::Value value = json::Value::parse(content);
  if (!value.is_array()) {
    throw Error(kErrStorage, file + " is not a JSON array");
  }
  return value;
}

void PlayerManager::write_array(const Instance& instance,
                                const std::string& file,
                                const json::Value& arr) {
  const fs::path target =
      PathGuard::resolve(instance.root_dir, file, /*must_exist=*/false);
  write_file_atomic(target.string(), arr.dump());
}

int PlayerManager::find_index(const json::Value& arr, const std::string& key,
                              const std::string& value) const {
  if (!arr.is_array()) return -1;
  const auto& items = arr.as_array();
  for (size_t i = 0; i < items.size(); ++i) {
    if (items[i].is_object() && items[i].get_string(key) == value) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

void PlayerManager::publish(const std::string& type,
                            const std::string& instance_id,
                            json::Value payload) {
  Event event;
  event.type = type;
  event.instance_id = instance_id;
  event.level = "info";
  event.payload = std::move(payload);
  bus_.publish(std::move(event));
}

void PlayerManager::validate_uuid(const std::string& uuid) {
  if (uuid.empty() || uuid.find('\0') != std::string::npos ||
      uuid.find('/') != std::string::npos ||
      uuid.find('\\') != std::string::npos ||
      uuid.find(' ') != std::string::npos || uuid == "." || uuid == "..") {
    throw_error(kErrInvalidArgument, "invalid uuid");
  }
  if (uuid.size() != 32 && uuid.size() != 36) {
    throw_error(kErrInvalidArgument,
                "uuid must be 32 or 36 characters (dashed or undashed)");
  }
}

void PlayerManager::validate_ip(const std::string& ip) {
  if (ip.empty() || ip.find('\0') != std::string::npos ||
      ip.find('/') != std::string::npos ||
      ip.find('\\') != std::string::npos ||
      ip.find(' ') != std::string::npos || ip == "." || ip == "..") {
    throw_error(kErrInvalidArgument, "invalid ip");
  }
  if (ip.find('.') == std::string::npos && ip.find(':') == std::string::npos) {
    throw_error(kErrInvalidArgument, "ip must contain '.' or ':'");
  }
}

json::Value PlayerManager::list(const std::string& instance_id,
                                const std::string& category) {
  const char* file = category_file(category);
  if (file == nullptr) {
    throw_error(kErrInvalidArgument,
                "unknown player category: " + category);
  }
  const Instance instance = registry_.require(instance_id);
  try {
    return read_array(instance, file);
  } catch (const Error& error) {
    if (error.code() == kErrNotFound) return json::Value::array();
    throw;
  }
}

json::Value PlayerManager::update(const std::string& instance_id,
                                  const json::Value& spec) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument, "player update spec must be an object");
  }
  const std::string action = spec.get_string("action");
  if (action.empty()) {
    throw_error(kErrInvalidArgument, "player update requires action");
  }

  const Instance instance = registry_.require(instance_id);

  auto mutate = [&](const std::string& category,
                    const std::function<void(json::Value& arr)>& change) {
    const char* file = category_file(category);
    if (file == nullptr) {
      throw_error(kErrInternal, "unsupported category");
    }
    json::Value arr = json::Value::array();
    try {
      arr = read_array(instance, file);
    } catch (const Error& error) {
      if (error.code() != kErrNotFound) throw;
    }
    change(arr);
    write_array(instance, file, arr);
  };

  if (action == "whitelist_add") {
    const std::string uuid = spec.get_string("uuid");
    const std::string name = spec.get_string("name");
    validate_uuid(uuid);
    if (name.empty()) throw_error(kErrInvalidArgument, "name is required");
    management_.authorize("player.whitelist_add", instance_id,
                          uuid + " " + name);
    mutate("whitelist", [&](json::Value& arr) {
      const int idx = find_index(arr, "uuid", uuid);
      if (idx >= 0) {
        arr.as_array()[idx].set("name", json::Value(name));
      } else {
        json::Value entry = json::Value::object();
        entry.set("uuid", json::Value(uuid));
        entry.set("name", json::Value(name));
        arr.push_back(std::move(entry));
      }
    });
    publish("player.whitelist_updated", instance_id, [&] {
      json::Value payload = json::Value::object();
      payload.set("uuid", json::Value(uuid));
      payload.set("name", json::Value(name));
      return payload;
    }());
    return list(instance_id, "whitelist");
  }

  if (action == "whitelist_remove") {
    const std::string uuid = spec.get_string("uuid");
    validate_uuid(uuid);
    management_.authorize("player.whitelist_remove", instance_id, uuid);
    mutate("whitelist", [&](json::Value& arr) {
      json::Value next = json::Value::array();
      for (const auto& item : arr.as_array()) {
        if (item.get_string("uuid") != uuid) next.push_back(item);
      }
      arr = std::move(next);
    });
    return list(instance_id, "whitelist");
  }

  if (action == "op_add") {
    const std::string uuid = spec.get_string("uuid");
    const std::string name = spec.get_string("name");
    int level = static_cast<int>(spec.get_int("level", 4));
    validate_uuid(uuid);
    if (name.empty()) throw_error(kErrInvalidArgument, "name is required");
    if (level < 0 || level > 4) {
      throw_error(kErrInvalidArgument, "op level must be between 0 and 4");
    }
    const bool bypass = spec.get_bool("bypassesPlayerLimit", false);
    management_.authorize("player.op_add", instance_id,
                          uuid + " " + name + " level " + std::to_string(level));
    mutate("ops", [&](json::Value& arr) {
      const int idx = find_index(arr, "uuid", uuid);
      if (idx >= 0) {
        auto& entry = arr.as_array()[idx];
        entry.set("name", json::Value(name));
        entry.set("level", json::Value(level));
        entry.set("bypassesPlayerLimit", json::Value(bypass));
      } else {
        json::Value entry = json::Value::object();
        entry.set("uuid", json::Value(uuid));
        entry.set("name", json::Value(name));
        entry.set("level", json::Value(level));
        entry.set("bypassesPlayerLimit", json::Value(bypass));
        arr.push_back(std::move(entry));
      }
    });
    return list(instance_id, "ops");
  }

  if (action == "op_remove") {
    const std::string uuid = spec.get_string("uuid");
    validate_uuid(uuid);
    management_.authorize("player.op_remove", instance_id, uuid);
    mutate("ops", [&](json::Value& arr) {
      json::Value next = json::Value::array();
      for (const auto& item : arr.as_array()) {
        if (item.get_string("uuid") != uuid) next.push_back(item);
      }
      arr = std::move(next);
    });
    return list(instance_id, "ops");
  }

  if (action == "ban_player") {
    const std::string uuid = spec.get_string("uuid");
    const std::string name = spec.get_string("name");
    const std::string reason = spec.get_string("reason");
    const std::string expires = normalize_expires(spec.get_string("expires"));
    validate_uuid(uuid);
    management_.authorize("player.ban", instance_id,
                          uuid + " " + name + " " + expires);
    mutate("banned_players", [&](json::Value& arr) {
      const int idx = find_index(arr, "uuid", uuid);
      json::Value entry = json::Value::object();
      if (idx >= 0) entry = std::move(arr.as_array()[idx]);
      entry.set("uuid", json::Value(uuid));
      entry.set("name", json::Value(name));
      entry.set("created", json::Value(iso_now_utc()));
      entry.set("expires", json::Value(expires));
      entry.set("reason", json::Value(reason));
      entry.set("source", json::Value("HMCSM"));
      if (idx >= 0) {
        arr.as_array()[idx] = std::move(entry);
      } else {
        arr.push_back(std::move(entry));
      }
    });
    return list(instance_id, "banned_players");
  }

  if (action == "unban_player") {
    const std::string uuid = spec.get_string("uuid");
    validate_uuid(uuid);
    management_.authorize("player.unban", instance_id, uuid);
    mutate("banned_players", [&](json::Value& arr) {
      json::Value next = json::Value::array();
      for (const auto& item : arr.as_array()) {
        if (item.get_string("uuid") != uuid) next.push_back(item);
      }
      arr = std::move(next);
    });
    return list(instance_id, "banned_players");
  }

  if (action == "ban_ip") {
    const std::string ip = spec.get_string("ip");
    const std::string reason = spec.get_string("reason");
    const std::string expires = normalize_expires(spec.get_string("expires"));
    validate_ip(ip);
    management_.authorize("player.ban_ip", instance_id, ip + " " + expires);
    mutate("banned_ips", [&](json::Value& arr) {
      const int idx = find_index(arr, "ip", ip);
      json::Value entry = json::Value::object();
      if (idx >= 0) entry = std::move(arr.as_array()[idx]);
      entry.set("ip", json::Value(ip));
      entry.set("created", json::Value(iso_now_utc()));
      entry.set("expires", json::Value(expires));
      entry.set("reason", json::Value(reason));
      entry.set("source", json::Value("HMCSM"));
      if (idx >= 0) {
        arr.as_array()[idx] = std::move(entry);
      } else {
        arr.push_back(std::move(entry));
      }
    });
    return list(instance_id, "banned_ips");
  }

  if (action == "unban_ip") {
    const std::string ip = spec.get_string("ip");
    validate_ip(ip);
    management_.authorize("player.unban_ip", instance_id, ip);
    mutate("banned_ips", [&](json::Value& arr) {
      json::Value next = json::Value::array();
      for (const auto& item : arr.as_array()) {
        if (item.get_string("ip") != ip) next.push_back(item);
      }
      arr = std::move(next);
    });
    return list(instance_id, "banned_ips");
  }

  throw_error(kErrInvalidArgument, "unknown player action: " + action);
}

}  // namespace hmcsm
