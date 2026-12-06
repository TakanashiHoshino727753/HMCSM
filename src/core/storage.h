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

 private:
  void exec(const std::string& sql);
  void get_instance_locked(const std::string& id, bool include_deleted,
                           std::optional<Instance>* out);

  sqlite3* db_ = nullptr;
  std::mutex mu_;
};

}  // namespace hmcsm
