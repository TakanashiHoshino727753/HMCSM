#include "core/instance.h"

#include <algorithm>

#include "core/common.h"

namespace hmcsm {
namespace {

std::vector<std::string> read_string_array(const json::Value& spec,
                                           const std::string& key,
                                           const std::string& alias = {}) {
  const json::Value* value = spec.find(key);
  if (value == nullptr && !alias.empty()) value = spec.find(alias);
  if (value == nullptr) return {};
  if (value->is_array()) {
    std::vector<std::string> out;
    for (const auto& item : value->as_array()) {
      if (item.is_string()) out.push_back(item.as_string());
    }
    return out;
  }
  if (value->is_string() && !value->as_string().empty()) {
    return {value->as_string()};
  }
  return {};
}

std::string trim_slash(std::string path) {
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  return path;
}

}  // namespace

json::Value Instance::to_json() const {
  json::Value value = json::Value::object();
  value.set("id", json::Value(id));
  value.set("name", json::Value(name));
  value.set("root_dir", json::Value(root_dir));
  value.set("jar", json::Value(jar));
  value.set("java", json::Value(java_path));
  json::Value args = json::Value::array();
  for (const auto& arg : java_args) args.push_back(json::Value(arg));
  value.set("java_args", std::move(args));
  json::Value command_json = json::Value::array();
  for (const auto& arg : command) command_json.push_back(json::Value(arg));
  value.set("command", std::move(command_json));
  value.set("memory_mb", json::Value(memory_mb));
  value.set("port", json::Value(port));
  json::Value tags_json = json::Value::array();
  for (const auto& tag : tags) tags_json.push_back(json::Value(tag));
  value.set("tags", std::move(tags_json));
  value.set("autostart", json::Value(autostart));
  value.set("status", json::Value(status));
  value.set("created_at", json::Value(created_at));
  value.set("deleted_at", json::Value(deleted_at));
  value.set("pid", json::Value(pid));
  value.set("last_exit_code", json::Value(last_exit_code));
  value.set("crash_count", json::Value(crash_count));
  value.set("last_started_at", json::Value(last_started_at));
  return value;
}

Instance Instance::from_create_spec(const json::Value& spec) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument, "instance spec must be a JSON object");
  }
  Instance inst;
  inst.name = spec.get_string("name");
  if (inst.name.empty()) {
    throw_error(kErrInvalidArgument, "instance name is required");
  }
  inst.root_dir = spec.get_string("root_dir", spec.get_string("root"));
  if (inst.root_dir.empty()) {
    throw_error(kErrInvalidArgument, "instance root directory is required");
  }
  inst.root_dir = trim_slash(inst.root_dir);
  inst.jar = spec.get_string("jar", "server.jar");
  inst.java_path = spec.get_string("java", "java");
  inst.java_args = read_string_array(spec, "java_args");
  inst.command = read_string_array(spec, "command");
  inst.memory_mb =
      static_cast<int>(spec.get_int("memory_mb", spec.get_int("memory", 2048)));
  if (inst.memory_mb < 128 || inst.memory_mb > 65536) {
    throw_error(kErrInvalidArgument, "memory_mb must be between 128 and 65536");
  }
  inst.port = static_cast<int>(spec.get_int("port", 0));
  if (inst.port < 0 || inst.port > 65535) {
    throw_error(kErrInvalidArgument, "port must be between 0 and 65535");
  }
  inst.tags = read_string_array(spec, "tags");
  inst.autostart = spec.get_bool("autostart", false);
  inst.status = "created";
  return inst;
}

std::vector<std::string> Instance::build_argv() const {
  if (!command.empty()) return command;
  std::vector<std::string> argv;
  argv.push_back(java_path);
  for (const auto& arg : java_args) argv.push_back(arg);
  argv.push_back("-Xmx" + std::to_string(memory_mb) + "M");
  argv.push_back("-jar");
  argv.push_back(jar);
  argv.push_back("nogui");
  return argv;
}

bool is_valid_status(const std::string& status) {
  static const char* kStatuses[] = {
      "created", "provisioning", "stopped", "starting", "running",
      "stopping", "crashed", "updating", "backing_up", "quarantined"};
  return std::any_of(std::begin(kStatuses), std::end(kStatuses),
                     [&](const char* s) { return status == s; });
}

bool is_valid_transition(const std::string& from, const std::string& to) {
  if (from == to) return true;
  if (to == "quarantined") return true;
  if (to == "crashed") {
    return from == "starting" || from == "running" || from == "stopping";
  }
  if (from == "created") return to == "provisioning" || to == "stopped";
  if (from == "provisioning") return to == "stopped";
  if (from == "stopped") return to == "starting" || to == "updating";
  if (from == "starting") {
    return to == "running" || to == "stopped" || to == "stopping";
  }
  if (from == "running") {
    return to == "stopping" || to == "backing_up" || to == "updating";
  }
  if (from == "stopping") return to == "stopped" || to == "running";
  if (from == "backing_up" || from == "updating") {
    return to == "stopped" || to == "running";
  }
  if (from == "crashed") return to == "starting" || to == "stopped";
  return false;
}

}  // namespace hmcsm
