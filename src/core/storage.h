#pragma once

#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/instance.h"

struct sqlite3;

namespace hmcsm {

// SQLite（WAL）持久化。M0 不启用 SQLCipher，加密在后续里程碑接入。
class Storage {
 public:
  explicit Storage(const std::string& db_path);
  ~Storage();

  Storage(const Storage&) = delete;
  Storage& operator=(const Storage&) = delete;

  void migrate();

  void upsert_instance(const Instance& instance);
  std::optional<Instance> get_instance(const std::string& id,
                                       bool include_deleted = false);
  std::vector<Instance> list_instances(bool include_deleted = false);
  bool instance_name_exists(const std::string& name,
                            const std::string& except_id = {});
  void soft_delete_instance(const std::string& id, int64_t deleted_at);
  int max_active_port();

  void audit(const std::string& actor, const std::string& action,
             const std::string& target, const std::string& result,
             const std::string& detail);

  // Job 持久化：记录以 JSON 形式保存，便于后续字段演进。
  void save_job(const std::string& id, const std::string& type,
                const std::string& target, const std::string& status,
                const std::string& idempotency_key, const json::Value& data);
  std::optional<json::Value> get_job(const std::string& id);
  std::vector<json::Value> list_jobs(int limit = 100);
  std::optional<json::Value> find_job_by_idempotency(const std::string& key);
  // 内核重启后，将遗留的 queued / running 任务标记为 failed。
  void mark_interrupted_jobs(const std::string& reason);

  // 备份元数据（清单）持久化。
  void save_backup(const std::string& id, const std::string& instance_id,
                   int64_t created_at, const json::Value& data);
  std::vector<json::Value> list_backups(const std::string& instance_id,
                                        int limit = 100);

  // Java 运行时持久化。
  void save_java_runtime(const std::string& id, int major,
                         const std::string& version, const std::string& path,
                         int64_t created_at, const json::Value& data);
  std::vector<json::Value> list_java_runtimes(int limit = 100);

 private:
  void exec(const std::string& sql);
  void get_instance_locked(const std::string& id, bool include_deleted,
                           std::optional<Instance>* out);

  sqlite3* db_ = nullptr;
  std::mutex mu_;
};

}  // namespace hmcsm
