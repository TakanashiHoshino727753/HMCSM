#include "core/kernel.h"

#include <deque>
#include <filesystem>
#include <fstream>

#include "core/common.h"
#include "hmcsm/version.h"

namespace hmcsm {

Kernel::Kernel(std::string data_dir)
    : data_dir_(std::move(data_dir)),
      logger_(data_dir_ + "/logs"),
      storage_(data_dir_ + "/hmcsm.db"),
      bus_(),
      registry_(storage_, logger_),
      supervisor_(logger_) {
  registry_.reconcile_after_restart();
  logger_.log(LogLevel::Info, "kernel", "kernel initialized",
              [&] {
                json::Value fields = json::Value::object();
                fields.set("data_dir", json::Value(data_dir_));
                fields.set("version", json::Value(HMCSM_VERSION_STRING));
                fields.set("abi_version", json::Value(1));
                return fields;
              }());
}

Kernel::~Kernel() { shutdown(); }

void Kernel::set_console_log_level(LogLevel level) {
  logger_.set_stderr_level(level);
}

void Kernel::publish(const std::string& type, const std::string& instance_id,
                     json::Value payload, const std::string& level) {
  Event event;
  event.type = type;
  event.instance_id = instance_id;
  event.level = level;
  event.payload = std::move(payload);
  bus_.publish(std::move(event));
}

json::Value Kernel::create_instance(const json::Value& spec) {
  Instance instance = registry_.create(spec);
  storage_.audit("local", "instance.create", instance.id, "ok", instance.name);
  json::Value payload = json::Value::object();
  payload.set("name", json::Value(instance.name));
  payload.set("port", json::Value(instance.port));
  publish("instance.created", instance.id, std::move(payload));
  return instance.to_json();
}

std::vector<json::Value> Kernel::list_instances() {
  std::vector<json::Value> out;
  for (const auto& instance : registry_.list()) {
    out.push_back(instance.to_json());
  }
  return out;
}

json::Value Kernel::get_instance(const std::string& id) {
  return registry_.require(id).to_json();
}

json::Value Kernel::instance_status(const std::string& id) {
  return registry_.require(id).to_json();
}

void Kernel::delete_instance(const std::string& id) {
  std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
  const Instance instance = registry_.require(id);
  registry_.remove(id);
  storage_.audit("local", "instance.delete", id, "ok", instance.name);
  publish("instance.deleted", id, json::Value::object());
}

void Kernel::start_instance(const std::string& id) {
  std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
  const Instance instance = registry_.require(id);
  if (instance.status != "stopped" && instance.status != "crashed" &&
      instance.status != "created") {
    throw_error(kErrConflict, "instance is not stopped (current status: " +
                                  instance.status + ")");
  }
  const std::vector<std::string> argv = instance.build_argv();
  if (instance.command.empty()) {
    const auto jar_path =
        std::filesystem::path(instance.root_dir) / instance.jar;
    if (!std::filesystem::exists(jar_path)) {
      throw_error(kErrInvalidArgument,
                  "server jar not found: " + jar_path.string());
    }
  }

  registry_.set_status(id, "starting");
  publish("instance.starting", id, json::Value::object());

  ProcessCallbacks callbacks;
  callbacks.on_output = [this, id](const std::string& line, bool is_stderr) {
    logger_.console_line(id, line, is_stderr);
    json::Value payload = json::Value::object();
    payload.set("line", json::Value(line));
    payload.set("stream", json::Value(is_stderr ? "stderr" : "stdout"));
    publish("instance.console", id, std::move(payload), "debug");
  };
  callbacks.on_exit = [this, id](int exit_code, bool stop_requested) {
    handle_process_exit(id, exit_code, stop_requested);
  };

  pid_t pid = 0;
  try {
    pid = supervisor_.start(id, argv, instance.root_dir, std::move(callbacks));
  } catch (...) {
    try {
      registry_.set_status(id, "stopped");
    } catch (...) {
    }
    publish("instance.start_failed", id, json::Value::object(), "error");
    throw;
  }

  registry_.update_runtime(id, [&](Instance& value) {
    value.pid = pid;
    value.last_started_at = now_ms();
  });
  const auto current = registry_.get(id);
  if (current.has_value() && current->status == "starting") {
    registry_.set_status(id, "running");
    json::Value payload = json::Value::object();
    payload.set("pid", json::Value(static_cast<int64_t>(pid)));
    publish("instance.started", id, std::move(payload));
  }
  storage_.audit("local", "instance.start", id, "ok",
                 "pid=" + std::to_string(pid));
}

void Kernel::stop_instance(const std::string& id, bool force) {
  std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
  const Instance instance = registry_.require(id);
  if (instance.status != "running" && instance.status != "starting") {
    throw_error(kErrConflict, "instance is not running (current status: " +
                                  instance.status + ")");
  }
  if (!supervisor_.managed(id)) {
    throw_error(kErrConflict,
                "instance is not managed by this kernel process; local "
                "multi-process control requires the Control layer (M2)");
  }
  registry_.set_status(id, "stopping");
  publish("instance.stopping", id, json::Value::object());

  const bool exited = supervisor_.stop(id, force, 10000);
  if (!exited) {
    registry_.set_status(id, "running");
    throw_error(kErrProcess,
                "instance did not exit within grace period; retry with force");
  }
  const auto current = registry_.get(id);
  if (current.has_value() && current->status == "stopping") {
    registry_.set_status(id, "stopped");
  }
  storage_.audit("local", force ? "instance.kill" : "instance.stop", id, "ok",
                 force ? "force=true" : "");
}

std::string Kernel::instance_logs(const std::string& id, int max_lines) {
  registry_.require(id);
  if (max_lines <= 0) max_lines = 100;
  std::ifstream in(logger_.console_path(id), std::ios::binary);
  if (!in.is_open()) return {};
  std::deque<std::string> lines;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(line);
    if (static_cast<int>(lines.size()) > max_lines) lines.pop_front();
  }
  std::string out;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i != 0) out.push_back('\n');
    out += lines[i];
  }
  return out;
}

void Kernel::handle_process_exit(const std::string& id, int exit_code,
                                 bool stop_requested) {
  const auto instance = registry_.get(id);
  if (!instance.has_value()) return;
  const bool normal_exit = stop_requested || exit_code == 0 ||
                           instance->status == "stopping";
  registry_.update_runtime(id, [&](Instance& value) {
    value.pid = 0;
    value.last_exit_code = exit_code;
    if (!normal_exit) value.crash_count += 1;
  });

  json::Value payload = json::Value::object();
  payload.set("exit_code", json::Value(exit_code));
  if (normal_exit) {
    // 外部/关停导致的退出：先从 running/starting 过渡到 stopping。
    const auto current = registry_.get(id);
    if (current.has_value() &&
        (current->status == "running" || current->status == "starting")) {
      try {
        registry_.set_status(id, "stopping");
      } catch (...) {
      }
    }
    try {
      registry_.set_status(id, "stopped");
    } catch (...) {
    }
    publish("instance.stopped", id, std::move(payload));
  } else {
    try {
      registry_.set_status(id, "crashed");
    } catch (...) {
    }
    payload.set("crash_count", json::Value(instance->crash_count + 1));
    publish("instance.crashed", id, std::move(payload), "error");
    logger_.log(LogLevel::Error, "kernel", "instance crashed",
                [&] {
                  json::Value fields = json::Value::object();
                  fields.set("instance_id", json::Value(id));
                  fields.set("exit_code", json::Value(exit_code));
                  return fields;
                }());
  }
}

void Kernel::shutdown() {
  if (shutting_down_.exchange(true)) return;
  logger_.log(LogLevel::Info, "kernel", "kernel shutting down");
  supervisor_.shutdown();
  bus_.shutdown();
}

}  // namespace hmcsm
