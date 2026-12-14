#include "core/kernel.h"

#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>

#include "core/common.h"
#include "hmcsm/version.h"

namespace hmcsm {

Kernel::Kernel(std::string data_dir)
    : data_dir_(std::move(data_dir)),
      logger_(data_dir_ + "/logs"),
      storage_(data_dir_ + "/hmcsm.db"),
      bus_(),
      registry_(storage_, logger_),
      supervisor_(logger_),
      management_(storage_, logger_, bus_),
      http_(),
      downloader_(data_dir_ + "/cache/downloads", http_, logger_, bus_),
      sources_(http_),
      files_(registry_, management_, logger_),
      settings_(registry_, management_, logger_),
      backups_(data_dir_, storage_, registry_, logger_, bus_),
      java_(data_dir_, storage_, sources_, downloader_, logger_, bus_),
      jobs_(storage_, logger_, bus_),
      mods_(registry_, management_, downloader_, logger_, bus_),
      players_(registry_, management_, logger_, bus_),
      diagnostics_(registry_, management_, logger_, bus_, data_dir_),
      performance_(data_dir_, registry_, logger_, bus_, 2000, false),
      watchdog_(data_dir_, registry_, performance_, logger_, bus_,
                [this](const std::string& id) { return watchdog_restart(id); },
                5000, false),
      tls_(data_dir_),
      pairing_(storage_, logger_, bus_) {
  // 默认 stderr 只输出 warn/error；文件日志仍保留 info。CLI / GUI 可再调整阈值。
  logger_.set_stderr_level(LogLevel::Warn);
  registry_.reconcile_after_restart();
  reconcile_attach();
  logger_.log(LogLevel::Info, "kernel", "kernel initialized",
              [&] {
                json::Value fields = json::Value::object();
                fields.set("data_dir", json::Value(data_dir_));
                fields.set("version", json::Value(HMCSM_VERSION_STRING));
                fields.set("abi_version", json::Value(1));
                return fields;
              }());
  performance_.start();
  watchdog_.start();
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
  management_.authorize("instance.delete", id, instance.name);
  watchdog_.forget(id);
  registry_.remove(id);
  {
    std::error_code dec;
    std::filesystem::remove(std::filesystem::path(run_lock_path(id)), dec);
  }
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
    performance_.record_console(id, line);
    watchdog_.record_output(id);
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
  // 写 PID 租约，供控制器重启后安全接管同一进程。
  {
    RunLockInfo info;
    info.pid = pid;
    info.start_jiffies = pid_start_jiffies(pid).value_or(0);
    info.kernel_pid = ::getpid();
    info.instance_id = id;
    write_run_lock(run_lock_path(id), info);
  }
  const auto current = registry_.get(id);
  if (current.has_value() && current->status == "starting") {
    registry_.set_status(id, "running");
    watchdog_.on_start(id);
    performance_.sample_now();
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
                "instance is not managed by this kernel process; run "
                "'instance attach' to take over a process left running by a "
                "previous controller");
  }
  watchdog_.on_manual_stop(id);
  registry_.set_status(id, "stopping");
  publish("instance.stopping", id, json::Value::object());
  if (force) management_.authorize("instance.kill", id);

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
  if (!force) {
    storage_.audit("local", "instance.stop", id, "ok", "");
  }
}

void Kernel::restart_instance(const std::string& id, bool force) {
  const Instance instance = registry_.require(id);
  if (instance.status == "running" || instance.status == "starting") {
    stop_instance(id, force);
  }
  start_instance(id);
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

void Kernel::send_console(const std::string& id, const std::string& line) {
  const Instance instance = registry_.require(id);
  if (instance.status != "running" && instance.status != "starting") {
    throw_error(kErrConflict, "instance is not running (current status: " +
                                  instance.status + ")");
  }
  if (!supervisor_.managed(id)) {
    throw_error(kErrConflict,
                "instance is not managed by this kernel process");
  }
  if (supervisor_.is_attached(id)) {
    throw_error(kErrConflict,
                "instance is attached from a previous controller; restart it "
                "to regain console control");
  }
  const std::string command = line + "\n";
  std::string detail = line;
  if (detail.size() > 200) detail = detail.substr(0, 200) + "...";
  management_.authorize("console.send", id, detail);
  if (!supervisor_.send(id, command)) {
    throw_error(kErrProcess, "failed to write to instance stdin");
  }
  json::Value payload = json::Value::object();
  payload.set("line", json::Value(line));
  publish("instance.console_input", id, std::move(payload), "debug");
}

json::Value Kernel::submit_download(const json::Value& spec) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument, "download spec must be a JSON object");
  }
  DownloadSpec request;
  request.url = spec.get_string("url");
  request.dest_path =
      spec.get_string("dest", spec.get_string("dest_path"));
  request.sha256 = spec.get_string("sha256");
  request.expected_size = spec.get_int("size", 0);
  if (request.url.empty()) {
    throw_error(kErrInvalidArgument, "download url is required");
  }
  if (request.dest_path.empty()) {
    throw_error(kErrInvalidArgument, "download destination is required");
  }
  const std::string idempotency_key = spec.get_string("idempotency_key");
  const int priority = static_cast<int>(spec.get_int("priority", 0));
  return jobs_.submit("download", "", idempotency_key, priority,
                      [this, request](JobContext& ctx) {
                        int last_percent = -1;
                        const std::string path = downloader_.download(
                            request,
                            [&](int64_t now, int64_t total) {
                              const int64_t base = total > 0 ? total
                                                              : request.expected_size;
                              if (base <= 0) return;
                              const int percent =
                                  static_cast<int>(now * 100 / base);
                              if (percent == last_percent) return;
                              last_percent = percent;
                              ctx.progress(0.05 + 0.9 * (percent / 100.0),
                                           "downloading");
                            },
                            [&] { return ctx.cancel_requested(); });
                        json::Value result = json::Value::object();
                        result.set("path", json::Value(path));
                        result.set("url", json::Value(request.url));
                        result.set("sha256", json::Value(request.sha256));
                        ctx.set_result(std::move(result));
                        ctx.progress(1.0, "done");
                      });
}

json::Value Kernel::create_instance_from_source(const json::Value& spec) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument,
                "create-from-source spec must be a JSON object");
  }
  const std::string name = spec.get_string("name");
  const std::string root_dir =
      spec.get_string("root_dir", spec.get_string("root"));
  if (name.empty()) {
    throw_error(kErrInvalidArgument, "instance name is required");
  }
  if (root_dir.empty()) {
    throw_error(kErrInvalidArgument, "instance root directory is required");
  }
  if (storage_.instance_name_exists(name)) {
    throw_error(kErrConflict, "instance name already exists: " + name);
  }

  SourceQuery query;
  query.source = spec.get_string("source", "paper");
  if (query.source != "paper") {
    throw_error(kErrInvalidArgument,
                "M1 instance creation supports source=paper; " + query.source +
                    " is not a server core source");
  }
  query.mc_version =
      spec.get_string("mc_version", spec.get_string("mc-version"));
  query.build = spec.get_string("build", "latest");
  query.java_major =
      static_cast<int>(spec.get_int("java_major", spec.get_int("java-major", 21)));
  query.os = spec.get_string("os", "linux");
  query.arch = spec.get_string("arch", "x64");

  const std::string idempotency_key = spec.get_string("idempotency_key");
  const int priority = static_cast<int>(spec.get_int("priority", 0));
  return jobs_.submit(
      "instance.create_from_source", "", idempotency_key, priority,
      [this, spec, query](JobContext& ctx) {
        ctx.progress(0.02, "resolving source");
        const ResolvedSource resolved = sources_.resolve(query);
        ctx.check_cancel();

        std::optional<json::Value> java_runtime;
        if (spec.get_string("java").empty()) {
          java_runtime = java_.find_for_major(query.java_major);
        }

        json::Value create_spec = spec;
        create_spec.set("name", json::Value(spec.get_string("name")));
        create_spec.set("root_dir",
                        json::Value(spec.get_string("root_dir",
                                                    spec.get_string("root"))));
        const std::string jar = spec.get_string("jar", "server.jar");
        create_spec.set("jar", json::Value(jar));
        if (java_runtime.has_value()) {
          create_spec.set("java",
                          json::Value(java_runtime->get_string("java_bin")));
        }
        const std::filesystem::path destination =
            std::filesystem::path(create_spec.get_string("root_dir")) / jar;

        DownloadSpec download;
        download.url = resolved.url;
        download.dest_path = destination.string();
        download.sha256 = resolved.sha256;
        download.expected_size = resolved.size;

        ctx.progress(0.15, "downloading server artifact");
        int last_percent = -1;
        const std::string path = downloader_.download(
            download,
            [&](int64_t now, int64_t total) {
              const int64_t base = total > 0 ? total : resolved.size;
              if (base <= 0) return;
              const int percent = static_cast<int>(now * 100 / base);
              if (percent == last_percent) return;
              last_percent = percent;
              ctx.progress(0.15 + 0.7 * (percent / 100.0), "downloading");
            },
            [&] { return ctx.cancel_requested(); });

        ctx.progress(0.9, "registering instance");
        json::Value instance = create_instance(create_spec);
        json::Value result = json::Value::object();
        result.set("instance", std::move(instance));
        result.set("source", resolved.to_json());
        result.set("artifact", json::Value(path));
        if (java_runtime.has_value()) {
          result.set("java_runtime", *java_runtime);
        }
        ctx.set_result(std::move(result));
        ctx.progress(1.0, "done");
      });
}

json::Value Kernel::job_get(const std::string& id) {
  return jobs_.get(id);
}

json::Value Kernel::job_list() { return jobs_.list(); }

void Kernel::job_cancel(const std::string& id) {
  if (!jobs_.cancel(id)) {
    throw_error(kErrNotFound, "job not found or already finished: " + id);
  }
  management_.authorize("job.cancel", id);
}

json::Value Kernel::settings_get(const std::string& id) {
  return settings_.get(id);
}

json::Value Kernel::settings_set(const std::string& id,
                                 const json::Value& updates) {
  return settings_.set(id, updates);
}

json::Value Kernel::files_list(const std::string& id, const std::string& path) {
  return files_.list(id, path);
}

std::string Kernel::file_read(const std::string& id, const std::string& path) {
  return files_.read(id, path);
}

void Kernel::file_write(const std::string& id, const std::string& path,
                        const std::string& content) {
  files_.write(id, path, content);
}

void Kernel::file_delete(const std::string& id, const std::string& path) {
  files_.remove(id, path);
}

json::Value Kernel::create_backup(const std::string& id) {
  registry_.require(id);
  management_.authorize("backup.create", id);
  return jobs_.submit("backup.create", id, "", 0,
                      [this, id](JobContext& ctx) {
                        ctx.progress(0.02, "preparing snapshot");
                        const Instance instance = registry_.require(id);
                        const bool running = instance.status == "running";
                        if (running && !supervisor_.managed(id)) {
                          throw_error(
                              kErrConflict,
                              "instance is not managed by this kernel process; "
                              "stop it before creating a backup");
                        }
                        bool save_off_sent = false;
                        try {
                          if (running) {
                            ctx.check_cancel();
                            supervisor_.send(id, "save-off\n");
                            supervisor_.send(id, "save-all flush\n");
                            save_off_sent = true;
                            ctx.progress(0.1, "quiet period");
                            for (int i = 0; i < 20; ++i) {
                              ctx.check_cancel();
                              std::this_thread::sleep_for(
                                  std::chrono::milliseconds(100));
                            }
                          }
                          ctx.progress(0.25, "packing files");
                          json::Value manifest = backups_.create(id);
                          if (save_off_sent) supervisor_.send(id, "save-on\n");
                          ctx.set_result(std::move(manifest));
                          ctx.progress(1.0, "done");
                        } catch (...) {
                          if (save_off_sent) supervisor_.send(id, "save-on\n");
                          throw;
                        }
                      });
}

json::Value Kernel::list_backups(const std::string& id) {
  return backups_.list(id);
}

json::Value Kernel::java_install(const json::Value& spec) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument, "java install spec must be a JSON object");
  }
  JavaInstallSpec request;
  request.major = static_cast<int>(
      spec.get_int("major", spec.get_int("java_major", 21)));
  request.os = spec.get_string("os", "linux");
  request.arch = spec.get_string("arch", "x64");
  request.vendor = spec.get_string("vendor", "eclipse");
  const std::string idempotency_key = spec.get_string("idempotency_key");
  const int priority = static_cast<int>(spec.get_int("priority", 0));
  return jobs_.submit(
      "java.install", "", idempotency_key, priority,
      [this, request](JobContext& ctx) {
        json::Value manifest = java_.install(
            request,
            [&](double progress, const std::string& step) {
              ctx.progress(progress, step);
            },
            [&] { return ctx.cancel_requested(); });
        ctx.set_result(std::move(manifest));
        ctx.progress(1.0, "done");
      });
}

json::Value Kernel::java_list() { return java_.list(); }

json::Value Kernel::player_list(const std::string& id,
                                const std::string& category) {
  return players_.list(id, category);
}

json::Value Kernel::player_update(const std::string& id,
                                  const json::Value& spec) {
  return players_.update(id, spec);
}

json::Value Kernel::mod_list(const std::string& id) { return mods_.list(id); }

json::Value Kernel::mod_install(const std::string& id,
                                const json::Value& spec) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument, "mod install spec must be a JSON object");
  }
  if (spec.get_string("url").empty()) {
    throw_error(kErrInvalidArgument, "mod install requires url");
  }
  registry_.require(id);
  const std::string idempotency_key = spec.get_string("idempotency_key");
  const int priority = static_cast<int>(spec.get_int("priority", 0));
  const int64_t expected_size = spec.get_int("size", 0);
  return jobs_.submit("mod.install", id, idempotency_key, priority,
                      [this, id, spec, expected_size](JobContext& ctx) {
                        int last_percent = -1;
                        json::Value result = mods_.install(
                            id, spec,
                            [&](int64_t now, int64_t total) {
                              const int64_t base =
                                  total > 0 ? total : expected_size;
                              if (base <= 0) return;
                              const int percent =
                                  static_cast<int>(now * 100 / base);
                              if (percent == last_percent) return;
                              last_percent = percent;
                              ctx.progress(0.05 + 0.9 * (percent / 100.0),
                                           "downloading");
                            },
                            [&] { return ctx.cancel_requested(); });
                        ctx.set_result(std::move(result));
                        ctx.progress(1.0, "done");
                      });
}

json::Value Kernel::mod_toggle(const std::string& id,
                               const std::string& file_name, bool enabled) {
  return mods_.toggle(id, file_name, enabled);
}

void Kernel::mod_delete(const std::string& id,
                        const std::string& file_name) {
  mods_.remove(id, file_name);
}

json::Value Kernel::instance_metrics(const std::string& id) {
  return performance_.latest(id);
}

json::Value Kernel::instance_metrics_history(const std::string& id,
                                             size_t limit) {
  return performance_.history(id, limit);
}

json::Value Kernel::system_metrics() { return performance_.system(); }

json::Value Kernel::watchdog_get() { return watchdog_.config(); }

json::Value Kernel::watchdog_set(const json::Value& updates) {
  return watchdog_.update_config(updates);
}

json::Value Kernel::watchdog_status() { return watchdog_.status(); }

json::Value Kernel::start_remote(const json::Value& spec) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument, "remote spec must be a JSON object");
  }
  RemoteOptions options;
  options.data_dir = data_dir_;
  options.listen = spec.get_string("listen", "127.0.0.1:8765");
  options.token = spec.get_string("token");
  options.webui_dir =
      spec.get_string("webui_dir", spec.get_string("webui"));
  options.serve_static = spec.get_bool("static", true);
  options.tls = spec.get_bool("tls", false);
  if (options.tls) {
    std::string cert = spec.get_string("cert_path", spec.get_string("cert"));
    std::string key = spec.get_string("key_path", spec.get_string("key"));
    if (cert.empty() || key.empty()) {
      const auto paths =
          tls_.ensure(spec.get_string("common_name", "hmcsm"));
      cert = paths.cert;
      key = paths.key;
    }
    options.cert_path = cert;
    options.key_path = key;
  }
  if (remote_ != nullptr && !remote_->running()) remote_.reset();
  if (remote_ == nullptr) {
    remote_ = std::make_unique<RemoteServer>(*this, options);
  }
  return remote_->start();
}

void Kernel::stop_remote() {
  if (remote_ != nullptr) {
    remote_->stop();
    remote_.reset();
  }
}

json::Value Kernel::remote_status() {
  if (remote_ == nullptr) {
    json::Value value = json::Value::object();
    value.set("running", json::Value(false));
    return value;
  }
  return remote_->status();
}

std::string Kernel::run_lock_path(const std::string& id) const {
  return (std::filesystem::path(data_dir_) / "run" / (id + ".lock")).string();
}

void Kernel::reconcile_attach() {
  for (const auto& instance : registry_.list()) {
    if (instance.pid <= 0) continue;
    const std::string& status = instance.status;
    if (status != "running" && status != "starting" && status != "stopping") {
      continue;
    }
    if (supervisor_.managed(instance.id)) continue;
    const auto info = read_run_lock(run_lock_path(instance.id));
    if (!info.has_value()) continue;  // 无租约：保留 registry 现状（M0 兼容）
    // 旧控制器仍在运行：不重复接管，避免双控。
    if (info->kernel_pid != 0 && info->kernel_pid != ::getpid() &&
        pid_alive(info->kernel_pid)) {
      continue;
    }
    if (!validate_run_lock(*info)) {
      // 进程已退出或 PID 被复用：诚实标记 crashed。
      try {
        registry_.update_runtime(instance.id, [&](Instance& value) {
          value.pid = 0;
          value.crash_count += 1;
        });
        registry_.set_status(instance.id, "crashed");
      } catch (...) {
      }
      continue;
    }
    ProcessCallbacks callbacks;
    callbacks.on_exit = [this, id = instance.id](int code, bool stop_req) {
      handle_process_exit(id, code, stop_req);
    };
    try {
      supervisor_.attach(instance.id, info->pid, info->start_jiffies,
                         instance.root_dir, std::move(callbacks));
      const auto current = registry_.get(instance.id);
      if (current.has_value() && current->status != "running") {
        registry_.set_status(instance.id, "running");
      }
      watchdog_.on_start(instance.id);
      performance_.sample_now();
      json::Value payload = json::Value::object();
      payload.set("pid", json::Value(static_cast<int64_t>(info->pid)));
      payload.set("attached", json::Value(true));
      publish("instance.attached", instance.id, std::move(payload));
    } catch (const std::exception& e) {
      try {
        registry_.set_status(instance.id, "crashed");
        registry_.update_runtime(instance.id,
                                 [&](Instance& value) { value.pid = 0; });
      } catch (...) {
      }
      logger_.log(LogLevel::Warn, "kernel", "failed to attach instance", [&] {
        json::Value fields = json::Value::object();
        fields.set("instance_id", json::Value(instance.id));
        fields.set("error", json::Value(e.what()));
        return fields;
      }());
    }
  }
}

json::Value Kernel::attach_instance(const std::string& id) {
  std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
  const Instance instance = registry_.require(id);
  management_.authorize("instance.attach", id, instance.name);
  if (supervisor_.managed(id)) {
    throw_error(kErrConflict, "instance is already managed by this kernel");
  }
  const auto info = read_run_lock(run_lock_path(id));
  if (!info.has_value()) {
    throw_error(kErrNotFound,
                "no run lock for instance; cannot attach (start it from a "
                "controller that writes run locks)");
  }
  if (!validate_run_lock(*info)) {
    throw_error(kErrConflict,
                "run lock is invalid: process exited or pid was reused");
  }
  ProcessCallbacks callbacks;
  callbacks.on_exit = [this, id](int code, bool stop_req) {
    handle_process_exit(id, code, stop_req);
  };
  supervisor_.attach(id, info->pid, info->start_jiffies, instance.root_dir,
                     std::move(callbacks));
  // 状态机不允许 stopped/crashed/created 直接进入 running；接管的进程已在外部
  // 运行，先过渡到 starting 再标记 running（starting/stopping 可直接到 running）。
  if (instance.status != "running") {
    if (instance.status == "stopped" || instance.status == "crashed" ||
        instance.status == "created") {
      registry_.set_status(id, "starting");
    }
    registry_.set_status(id, "running");
  }
  watchdog_.on_start(id);
  performance_.sample_now();
  json::Value payload = json::Value::object();
  payload.set("pid", json::Value(static_cast<int64_t>(info->pid)));
  payload.set("attached", json::Value(true));
  publish("instance.attached", id, std::move(payload));
  storage_.audit("local", "instance.attach", id, "ok",
                 "pid=" + std::to_string(info->pid));
  return registry_.require(id).to_json();
}

json::Value Kernel::instance_doctor(const std::string& id) {
  return diagnostics_.scan(id);
}

json::Value Kernel::instance_doctor_fix(const std::string& id,
                                        const std::string& rule) {
  std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
  return diagnostics_.apply(id, rule);
}

json::Value Kernel::pairing_create(const std::string& device_name,
                                   int ttl_seconds) {
  return pairing_.create_code(device_name, ttl_seconds);
}

json::Value Kernel::pairing_exchange(const std::string& code,
                                     const std::string& device_name) {
  return pairing_.exchange(code, device_name);
}

std::vector<json::Value> Kernel::pairing_devices() {
  return pairing_.list_devices();
}

void Kernel::pairing_revoke(const std::string& device_id) {
  management_.authorize("device.revoke", device_id);
  pairing_.revoke(device_id);
  storage_.audit("local", "device.revoke", device_id, "ok", "");
}

std::string Kernel::verify_device_token(const std::string& token) {
  return pairing_.verify_token(token);
}

bool Kernel::watchdog_restart(const std::string& id) {
  if (shutting_down_.load()) return false;
  const auto instance = registry_.get(id);
  if (!instance.has_value() || instance->status != "crashed") return false;
  try {
    start_instance(id);
    return true;
  } catch (const std::exception&) {
    return false;
  }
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
  watchdog_.on_exit(id, exit_code, normal_exit);
  std::error_code ec;
  std::filesystem::remove(std::filesystem::path(run_lock_path(id)), ec);
}

void Kernel::shutdown() {
  if (shutting_down_.exchange(true)) return;
  logger_.log(LogLevel::Info, "kernel", "kernel shutting down");
  stop_remote();
  watchdog_.stop();
  performance_.stop();
  jobs_.shutdown();
  supervisor_.shutdown();
  bus_.shutdown();
}

}  // namespace hmcsm
