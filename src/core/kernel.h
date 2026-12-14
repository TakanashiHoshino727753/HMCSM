#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/backup.h"
#include "core/diagnostics.h"
#include "core/download.h"
#include "core/event_bus.h"
#include "core/file_service.h"
#include "core/http.h"
#include "core/instance_registry.h"
#include "core/java_manager.h"
#include "core/job.h"
#include "core/logging.h"
#include "core/management.h"
#include "core/mod_manager.h"
#include "core/performance.h"
#include "core/pairing.h"
#include "core/player_manager.h"
#include "core/process_supervisor.h"
#include "core/remote_server.h"
#include "core/run_lock.h"
#include "core/settings_editor.h"
#include "core/source.h"
#include "core/storage.h"
#include "core/tls_manager.h"
#include "core/watchdog.h"

namespace hmcsm {

// 内核编排层：把实例注册表、进程监督、事件总线与持久化串成可用的纵向切片。
class Kernel {
 public:
  explicit Kernel(std::string data_dir);
  ~Kernel();

  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;

  const std::string& data_dir() const { return data_dir_; }
  Logger& logger() { return logger_; }
  EventBus& events() { return bus_; }
  InstanceRegistry& registry() { return registry_; }
  void set_console_log_level(LogLevel level);

  json::Value create_instance(const json::Value& spec);
  std::vector<json::Value> list_instances();
  json::Value get_instance(const std::string& id);
  json::Value instance_status(const std::string& id);
  void delete_instance(const std::string& id);
  void start_instance(const std::string& id);
  void stop_instance(const std::string& id, bool force);
  void restart_instance(const std::string& id, bool force);
  std::string instance_logs(const std::string& id, int max_lines);
  void send_console(const std::string& id, const std::string& line);

  // M1：下载、从源创建、Job、配置、文件与备份。
  json::Value submit_download(const json::Value& spec);
  json::Value create_instance_from_source(const json::Value& spec);
  json::Value job_get(const std::string& id);
  json::Value job_list();
  void job_cancel(const std::string& id);
  json::Value settings_get(const std::string& id);
  json::Value settings_set(const std::string& id, const json::Value& updates);
  json::Value files_list(const std::string& id, const std::string& path);
  std::string file_read(const std::string& id, const std::string& path);
  void file_write(const std::string& id, const std::string& path,
                  const std::string& content);
  void file_delete(const std::string& id, const std::string& path);
  json::Value create_backup(const std::string& id);
  json::Value list_backups(const std::string& id);
  json::Value java_install(const json::Value& spec);
  json::Value java_list();
  // M1：玩家管理（白名单 / OP / 封禁 / 封禁 IP / 用户缓存）。
  json::Value player_list(const std::string& id, const std::string& category);
  json::Value player_update(const std::string& id, const json::Value& spec);

  // M1.5：Mod / 插件、性能监控与 WatchDog。
  json::Value mod_list(const std::string& id);
  json::Value mod_install(const std::string& id, const json::Value& spec);
  json::Value mod_toggle(const std::string& id, const std::string& file_name,
                         bool enabled);
  void mod_delete(const std::string& id, const std::string& file_name);
  json::Value instance_metrics(const std::string& id);
  json::Value instance_metrics_history(const std::string& id, size_t limit);
  json::Value system_metrics();
  json::Value watchdog_get();
  json::Value watchdog_set(const json::Value& updates);
  json::Value watchdog_status();

  // M2：远程 API（HTTPS + WSS 同端口）。
  json::Value start_remote(const json::Value& spec);
  void stop_remote();
  json::Value remote_status();

  // M2：配对与设备信任列表。
  json::Value pairing_create(const std::string& device_name, int ttl_seconds);
  json::Value pairing_exchange(const std::string& code,
                               const std::string& device_name);
  std::vector<json::Value> pairing_devices();
  void pairing_revoke(const std::string& device_id);
  // 供远程 API 鉴权：返回 device_id（有效）或空串。
  std::string verify_device_token(const std::string& token);

  // M2：多进程控制 —— 接管上一控制器进程留下的运行中实例。
  json::Value attach_instance(const std::string& id);

  // M3：实例诊断与自动修复（doctor）。
  json::Value instance_doctor(const std::string& id);
  json::Value instance_doctor_fix(const std::string& id,
                                  const std::string& rule);

  void shutdown();

 private:
  void publish(const std::string& type, const std::string& instance_id,
               json::Value payload, const std::string& level = "info");
  void handle_process_exit(const std::string& id, int exit_code,
                           bool stop_requested);
  bool watchdog_restart(const std::string& id);
  void reconcile_attach();
  std::string run_lock_path(const std::string& id) const;

  std::string data_dir_;
  Logger logger_;
  Storage storage_;
  EventBus bus_;
  InstanceRegistry registry_;
  ProcessSupervisor supervisor_;
  Management management_;
  HttpClient http_;
  DownloadManager downloader_;
  SourceRegistry sources_;
  FileService files_;
  SettingsEditor settings_;
  BackupManager backups_;
  JavaManager java_;
  JobCenter jobs_;
  ModManager mods_;
  PlayerManager players_;
  Diagnostics diagnostics_;
  PerformanceMonitor performance_;
  WatchDog watchdog_;
  TlsManager tls_;
  PairingManager pairing_;
  std::unique_ptr<RemoteServer> remote_;
  std::mutex lifecycle_mu_;
  std::atomic<bool> shutting_down_{false};
};

}  // namespace hmcsm
