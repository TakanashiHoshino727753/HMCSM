#include "core/instance_registry.h"

#include <cerrno>
#include <csignal>
#include <algorithm>
#include <filesystem>
#include <set>

#include "core/common.h"

namespace hmcsm {
namespace {

// M0 的轻量存活判断：仅校验 PID 是否存在，完整重连在后续里程碑实现。
bool pid_alive(int64_t pid) {
  if (pid <= 0) return false;
  if (kill(static_cast<pid_t>(pid), 0) == 0) return true;
  return errno == EPERM;
}

}  // namespace

InstanceRegistry::InstanceRegistry(Storage& storage, Logger& logger)
    : storage_(storage), logger_(logger) {
  for (auto& instance : storage_.list_instances(false)) {
    cache_.emplace(instance.id, std::move(instance));
  }
}

int InstanceRegistry::allocate_port_locked(int requested) {
  if (requested > 0) {
    const auto it = std::find_if(
        cache_.begin(), cache_.end(), [&](const auto& entry) {
          return entry.second.deleted_at == 0 &&
                 entry.second.port == requested;
        });
    if (it != cache_.end()) {
      throw_error(kErrConflict,
                  "port " + std::to_string(requested) + " is already in use by " +
                      it->second.id);
    }
    return requested;
  }
  std::set<int> used;
  for (const auto& [id, instance] : cache_) {
    if (instance.deleted_at == 0 && instance.port > 0) {
      used.insert(instance.port);
    }
  }
  int candidate = std::max(25565, storage_.max_active_port() + 1);
  while (used.count(candidate) != 0) ++candidate;
  return candidate;
}

Instance InstanceRegistry::create(const json::Value& spec) {
  Instance instance = Instance::from_create_spec(spec);
  std::lock_guard<std::mutex> lock(mu_);
  if (storage_.instance_name_exists(instance.name)) {
    throw_error(kErrConflict, "instance name already exists: " + instance.name);
  }
  std::error_code ec;
  std::filesystem::create_directories(instance.root_dir, ec);
  if (ec) {
    throw_error(kErrInvalidArgument,
                "failed to create instance directory: " + ec.message());
  }
  instance.id = generate_id("inst");
  instance.port = allocate_port_locked(instance.port);
  instance.created_at = now_ms();
  instance.deleted_at = 0;
  instance.status = "stopped";
  instance.pid = 0;
  instance.last_exit_code = -1;
  instance.crash_count = 0;
  instance.last_started_at = 0;

  storage_.upsert_instance(instance);
  cache_.emplace(instance.id, instance);
  logger_.log(LogLevel::Info, "registry", "instance created",
              [&] {
                json::Value fields = json::Value::object();
                fields.set("instance_id", json::Value(instance.id));
                fields.set("name", json::Value(instance.name));
                fields.set("root_dir", json::Value(instance.root_dir));
                fields.set("port", json::Value(instance.port));
                return fields;
              }());
  return instance;
}

std::vector<Instance> InstanceRegistry::list() {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<Instance> out;
  out.reserve(cache_.size());
  for (const auto& [id, instance] : cache_) {
    if (instance.deleted_at == 0) out.push_back(instance);
  }
  std::sort(out.begin(), out.end(), [](const Instance& a, const Instance& b) {
    return a.created_at < b.created_at;
  });
  return out;
}

std::optional<Instance> InstanceRegistry::get(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = cache_.find(id);
  if (it == cache_.end() || it->second.deleted_at != 0) return std::nullopt;
  return it->second;
}

Instance InstanceRegistry::require(const std::string& id) {
  auto instance = get(id);
  if (!instance.has_value()) {
    throw_error(kErrNotFound, "instance not found: " + id);
  }
  return *instance;
}

void InstanceRegistry::remove(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = cache_.find(id);
  if (it == cache_.end() || it->second.deleted_at != 0) {
    throw_error(kErrNotFound, "instance not found: " + id);
  }
  if (it->second.status == "running" || it->second.status == "starting" ||
      it->second.status == "stopping") {
    throw_error(kErrConflict,
                "instance is still active, stop it before deleting");
  }
  storage_.soft_delete_instance(id, now_ms());
  cache_.erase(it);
  logger_.log(LogLevel::Info, "registry", "instance soft-deleted",
              [&] {
                json::Value fields = json::Value::object();
                fields.set("instance_id", json::Value(id));
                return fields;
              }());
}

void InstanceRegistry::set_status(const std::string& id,
                                  const std::string& status) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = cache_.find(id);
  if (it == cache_.end() || it->second.deleted_at != 0) {
    throw_error(kErrNotFound, "instance not found: " + id);
  }
  Instance& instance = it->second;
  if (!is_valid_status(status)) {
    throw_error(kErrInvalidArgument, "unknown instance status: " + status);
  }
  if (!is_valid_transition(instance.status, status)) {
    throw_error(kErrConflict, "invalid status transition: " +
                                  instance.status + " -> " + status);
  }
  const std::string from = instance.status;
  instance.status = status;
  storage_.upsert_instance(instance);
  logger_.log(LogLevel::Debug, "registry", "instance status changed",
              [&] {
                json::Value fields = json::Value::object();
                fields.set("instance_id", json::Value(id));
                fields.set("from", json::Value(from));
                fields.set("to", json::Value(status));
                return fields;
              }());
}

void InstanceRegistry::update_runtime(
    const std::string& id, const std::function<void(Instance&)>& mutator) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = cache_.find(id);
  if (it == cache_.end()) {
    throw_error(kErrNotFound, "instance not found: " + id);
  }
  mutator(it->second);
  storage_.upsert_instance(it->second);
}

void InstanceRegistry::reconcile_after_restart() {
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& [id, instance] : cache_) {
    if (instance.deleted_at != 0) continue;
    if (instance.status == "running" || instance.status == "starting" ||
        instance.status == "stopping" || instance.status == "backing_up" ||
        instance.status == "updating") {
      if (pid_alive(instance.pid)) {
        // 进程仍存活：保留状态，避免其他本地命令误将其标记为崩溃。
        logger_.log(LogLevel::Warn, "registry",
                    "process still alive but not reattached in M0",
                    [&] {
                      json::Value fields = json::Value::object();
                      fields.set("instance_id", json::Value(id));
                      fields.set("pid", json::Value(instance.pid));
                      return fields;
                    }());
        continue;
      }
      logger_.log(LogLevel::Warn, "registry",
                  "recovered stale runtime state as crashed",
                  [&] {
                    json::Value fields = json::Value::object();
                    fields.set("instance_id", json::Value(id));
                    fields.set("previous_status",
                               json::Value(instance.status));
                    return fields;
                  }());
      instance.status = "crashed";
      instance.pid = 0;
      instance.crash_count += 1;
      storage_.upsert_instance(instance);
    }
  }
}

}  // namespace hmcsm
