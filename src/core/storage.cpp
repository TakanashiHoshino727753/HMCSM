#include "core/storage.h"

#include <sqlite3.h>

#include <filesystem>

#include "core/common.h"

namespace hmcsm {
namespace {

constexpr const char* kSchemaVersion = "4";

class Statement {
 public:
  Statement(sqlite3* db, const std::string& sql) {
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt_, nullptr) != SQLITE_OK) {
      throw Error(kErrStorage,
                  std::string("sqlite prepare failed: ") + sqlite3_errmsg(db));
    }
  }
  ~Statement() {
    if (stmt_ != nullptr) sqlite3_finalize(stmt_);
  }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  sqlite3_stmt* get() { return stmt_; }

  void bind_text(int index, const std::string& value) {
    sqlite3_bind_text(stmt_, index, value.c_str(),
                      static_cast<int>(value.size()), SQLITE_TRANSIENT);
  }
  void bind_int64(int index, int64_t value) {
    sqlite3_bind_int64(stmt_, index, value);
  }
  void bind_int(int index, int value) { sqlite3_bind_int(stmt_, index, value); }

 private:
  sqlite3_stmt* stmt_ = nullptr;
};

std::string encode_string_array(const std::vector<std::string>& values) {
  json::Value array = json::Value::array();
  for (const auto& value : values) array.push_back(json::Value(value));
  return array.dump();
}

std::vector<std::string> decode_string_array(const std::string& text) {
  std::vector<std::string> out;
  if (text.empty()) return out;
  try {
    const json::Value value = json::Value::parse(text);
    if (value.is_array()) {
      for (const auto& item : value.as_array()) {
        if (item.is_string()) out.push_back(item.as_string());
      }
    }
  } catch (const std::exception&) {
    // 损坏字段按空处理，不阻塞实例加载。
  }
  return out;
}

std::string column_text(sqlite3_stmt* stmt, int index) {
  const unsigned char* text = sqlite3_column_text(stmt, index);
  if (text == nullptr) return {};
  return reinterpret_cast<const char*>(text);
}

Instance read_instance(sqlite3_stmt* stmt) {
  Instance inst;
  inst.id = column_text(stmt, 0);
  inst.name = column_text(stmt, 1);
  inst.root_dir = column_text(stmt, 2);
  inst.jar = column_text(stmt, 3);
  inst.java_path = column_text(stmt, 4);
  inst.java_args = decode_string_array(column_text(stmt, 5));
  inst.command = decode_string_array(column_text(stmt, 6));
  inst.memory_mb = sqlite3_column_int(stmt, 7);
  inst.port = sqlite3_column_int(stmt, 8);
  inst.tags = decode_string_array(column_text(stmt, 9));
  inst.autostart = sqlite3_column_int(stmt, 10) != 0;
  inst.status = column_text(stmt, 11);
  inst.created_at = sqlite3_column_int64(stmt, 12);
  inst.deleted_at = sqlite3_column_int64(stmt, 13);
  inst.pid = sqlite3_column_int64(stmt, 14);
  inst.last_exit_code = sqlite3_column_int(stmt, 15);
  inst.crash_count = sqlite3_column_int(stmt, 16);
  inst.last_started_at = sqlite3_column_int64(stmt, 17);
  return inst;
}

constexpr const char* kInstanceColumns =
    "id, name, root_dir, jar, java_path, java_args, command, memory_mb, port, "
    "tags, autostart, status, created_at, deleted_at, pid, last_exit_code, "
    "crash_count, last_started_at";

}  // namespace

Storage::Storage(const std::string& db_path) {
  const auto parent = std::filesystem::path(db_path).parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
  }
  const int rc = sqlite3_open_v2(
      db_path.c_str(), &db_,
      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
      nullptr);
  if (rc != SQLITE_OK) {
    const std::string message =
        db_ != nullptr ? sqlite3_errmsg(db_) : "unknown sqlite error";
    if (db_ != nullptr) sqlite3_close(db_);
    db_ = nullptr;
    throw Error(kErrStorage, "failed to open database: " + message);
  }
  sqlite3_busy_timeout(db_, 5000);
  exec("PRAGMA journal_mode=WAL;");
  exec("PRAGMA synchronous=NORMAL;");
  migrate();
}

Storage::~Storage() {
  if (db_ != nullptr) sqlite3_close(db_);
}

void Storage::exec(const std::string& sql) {
  char* err = nullptr;
  if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
    const std::string message = err != nullptr ? err : "unknown sqlite error";
    if (err != nullptr) sqlite3_free(err);
    throw Error(kErrStorage, "sqlite exec failed: " + message);
  }
}

void Storage::migrate() {
  std::lock_guard<std::mutex> lock(mu_);
  exec(
      "CREATE TABLE IF NOT EXISTS schema_meta ("
      "key TEXT PRIMARY KEY, value TEXT NOT NULL);");
  exec(
      "CREATE TABLE IF NOT EXISTS instances ("
      "id TEXT PRIMARY KEY,"
      "name TEXT NOT NULL,"
      "root_dir TEXT NOT NULL,"
      "jar TEXT NOT NULL,"
      "java_path TEXT NOT NULL,"
      "java_args TEXT NOT NULL DEFAULT '[]',"
      "command TEXT NOT NULL DEFAULT '[]',"
      "memory_mb INTEGER NOT NULL DEFAULT 2048,"
      "port INTEGER NOT NULL DEFAULT 0,"
      "tags TEXT NOT NULL DEFAULT '[]',"
      "autostart INTEGER NOT NULL DEFAULT 0,"
      "status TEXT NOT NULL,"
      "created_at INTEGER NOT NULL,"
      "deleted_at INTEGER NOT NULL DEFAULT 0,"
      "pid INTEGER NOT NULL DEFAULT 0,"
      "last_exit_code INTEGER NOT NULL DEFAULT -1,"
      "crash_count INTEGER NOT NULL DEFAULT 0,"
      "last_started_at INTEGER NOT NULL DEFAULT 0);");
  exec(
      "CREATE INDEX IF NOT EXISTS idx_instances_active "
      "ON instances(deleted_at, name);");
  exec(
      "CREATE TABLE IF NOT EXISTS audit_log ("
      "id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "ts INTEGER NOT NULL,"
      "actor TEXT NOT NULL,"
      "action TEXT NOT NULL,"
      "target TEXT NOT NULL,"
      "result TEXT NOT NULL,"
      "detail TEXT NOT NULL DEFAULT '');");
  exec(
      "CREATE INDEX IF NOT EXISTS idx_audit_ts ON audit_log(ts);");
  exec(
      "CREATE TABLE IF NOT EXISTS jobs ("
      "id TEXT PRIMARY KEY,"
      "type TEXT NOT NULL,"
      "target TEXT NOT NULL DEFAULT '',"
      "status TEXT NOT NULL,"
      "idempotency_key TEXT NOT NULL DEFAULT '',"
      "created_at INTEGER NOT NULL,"
      "data TEXT NOT NULL);");
  exec(
      "CREATE INDEX IF NOT EXISTS idx_jobs_created ON jobs(created_at DESC);");
  exec(
      "CREATE INDEX IF NOT EXISTS idx_jobs_idempotency "
      "ON jobs(idempotency_key);");
  exec(
      "CREATE TABLE IF NOT EXISTS backups ("
      "id TEXT PRIMARY KEY,"
      "instance_id TEXT NOT NULL,"
      "created_at INTEGER NOT NULL,"
      "data TEXT NOT NULL);");
  exec(
      "CREATE INDEX IF NOT EXISTS idx_backups_instance "
      "ON backups(instance_id, created_at DESC);");
  exec(
      "CREATE TABLE IF NOT EXISTS java_runtimes ("
      "id TEXT PRIMARY KEY,"
      "major INTEGER NOT NULL,"
      "version TEXT NOT NULL,"
      "path TEXT NOT NULL,"
      "created_at INTEGER NOT NULL,"
      "data TEXT NOT NULL);");
  exec(
      "CREATE INDEX IF NOT EXISTS idx_java_major "
      "ON java_runtimes(major, created_at DESC);");
  exec(
      "CREATE TABLE IF NOT EXISTS pairings ("
      "code_hash TEXT PRIMARY KEY,"
      "device_name TEXT NOT NULL DEFAULT '',"
      "created_at INTEGER NOT NULL,"
      "expires_at INTEGER NOT NULL,"
      "status TEXT NOT NULL DEFAULT 'pending',"
      "consumed_at INTEGER NOT NULL DEFAULT 0,"
      "device_id TEXT NOT NULL DEFAULT '');");
  exec(
      "CREATE INDEX IF NOT EXISTS idx_pairings_expires "
      "ON pairings(expires_at);");
  exec(
      "CREATE TABLE IF NOT EXISTS devices ("
      "device_id TEXT PRIMARY KEY,"
      "name TEXT NOT NULL DEFAULT '',"
      "token_hash TEXT NOT NULL,"
      "trusted INTEGER NOT NULL DEFAULT 1,"
      "created_at INTEGER NOT NULL,"
      "last_seen INTEGER NOT NULL DEFAULT 0,"
      "revoked INTEGER NOT NULL DEFAULT 0);");
  exec(
      "CREATE UNIQUE INDEX IF NOT EXISTS idx_devices_token "
      "ON devices(token_hash);");

  Statement stmt(db_,
                 "INSERT INTO schema_meta(key, value) VALUES('schema_version', ?) "
                 "ON CONFLICT(key) DO UPDATE SET value=excluded.value;");
  stmt.bind_text(1, kSchemaVersion);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to write schema version: ") +
                    sqlite3_errmsg(db_));
  }
}

void Storage::upsert_instance(const Instance& instance) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "INSERT INTO instances("
      "id, name, root_dir, jar, java_path, java_args, command, memory_mb, port, "
      "tags, autostart, status, created_at, deleted_at, pid, last_exit_code, "
      "crash_count, last_started_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
      "ON CONFLICT(id) DO UPDATE SET "
      "name=excluded.name, root_dir=excluded.root_dir, jar=excluded.jar, "
      "java_path=excluded.java_path, java_args=excluded.java_args, "
      "command=excluded.command, memory_mb=excluded.memory_mb, "
      "port=excluded.port, tags=excluded.tags, autostart=excluded.autostart, "
      "status=excluded.status, deleted_at=excluded.deleted_at, "
      "pid=excluded.pid, last_exit_code=excluded.last_exit_code, "
      "crash_count=excluded.crash_count, "
      "last_started_at=excluded.last_started_at;");
  stmt.bind_text(1, instance.id);
  stmt.bind_text(2, instance.name);
  stmt.bind_text(3, instance.root_dir);
  stmt.bind_text(4, instance.jar);
  stmt.bind_text(5, instance.java_path);
  stmt.bind_text(6, encode_string_array(instance.java_args));
  stmt.bind_text(7, encode_string_array(instance.command));
  stmt.bind_int(8, instance.memory_mb);
  stmt.bind_int(9, instance.port);
  stmt.bind_text(10, encode_string_array(instance.tags));
  stmt.bind_int(11, instance.autostart ? 1 : 0);
  stmt.bind_text(12, instance.status);
  stmt.bind_int64(13, instance.created_at);
  stmt.bind_int64(14, instance.deleted_at);
  stmt.bind_int64(15, instance.pid);
  stmt.bind_int(16, instance.last_exit_code);
  stmt.bind_int(17, instance.crash_count);
  stmt.bind_int64(18, instance.last_started_at);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to persist instance: ") +
                    sqlite3_errmsg(db_));
  }
}

void Storage::get_instance_locked(const std::string& id, bool include_deleted,
                                  std::optional<Instance>* out) {
  const std::string sql =
      std::string("SELECT ") + kInstanceColumns +
      " FROM instances WHERE id=?" +
      (include_deleted ? "" : " AND deleted_at=0") + " LIMIT 1;";
  Statement stmt(db_, sql);
  stmt.bind_text(1, id);
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_ROW) {
    *out = read_instance(stmt.get());
  } else if (rc != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to read instance: ") + sqlite3_errmsg(db_));
  }
}

std::optional<Instance> Storage::get_instance(const std::string& id,
                                              bool include_deleted) {
  std::lock_guard<std::mutex> lock(mu_);
  std::optional<Instance> out;
  get_instance_locked(id, include_deleted, &out);
  return out;
}

std::vector<Instance> Storage::list_instances(bool include_deleted) {
  std::lock_guard<std::mutex> lock(mu_);
  const std::string sql =
      std::string("SELECT ") + kInstanceColumns + " FROM instances" +
      (include_deleted ? "" : " WHERE deleted_at=0") +
      " ORDER BY created_at ASC;";
  Statement stmt(db_, sql);
  std::vector<Instance> out;
  int rc = SQLITE_ROW;
  while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
    out.push_back(read_instance(stmt.get()));
  }
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to list instances: ") + sqlite3_errmsg(db_));
  }
  return out;
}

bool Storage::instance_name_exists(const std::string& name,
                                   const std::string& except_id) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "SELECT 1 FROM instances WHERE name=? AND deleted_at=0 AND id<>? LIMIT 1;");
  stmt.bind_text(1, name);
  stmt.bind_text(2, except_id);
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_ROW) return true;
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to check instance name: ") +
                    sqlite3_errmsg(db_));
  }
  return false;
}

void Storage::soft_delete_instance(const std::string& id, int64_t deleted_at) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "UPDATE instances SET deleted_at=?, status='stopped', pid=0 "
      "WHERE id=? AND deleted_at=0;");
  stmt.bind_int64(1, deleted_at);
  stmt.bind_text(2, id);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to delete instance: ") +
                    sqlite3_errmsg(db_));
  }
  if (sqlite3_changes(db_) == 0) {
    throw_error(kErrNotFound, "instance not found: " + id);
  }
}

int Storage::max_active_port() {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_, "SELECT COALESCE(MAX(port), 0) FROM instances WHERE deleted_at=0;");
  if (sqlite3_step(stmt.get()) != SQLITE_ROW) return 0;
  return sqlite3_column_int(stmt.get(), 0);
}

void Storage::audit(const std::string& actor, const std::string& action,
                    const std::string& target, const std::string& result,
                    const std::string& detail) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "INSERT INTO audit_log(ts, actor, action, target, result, detail) "
      "VALUES(?,?,?,?,?,?);");
  stmt.bind_int64(1, now_ms());
  stmt.bind_text(2, actor);
  stmt.bind_text(3, action);
  stmt.bind_text(4, target);
  stmt.bind_text(5, result);
  stmt.bind_text(6, detail);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to write audit log: ") +
                    sqlite3_errmsg(db_));
  }
}

void Storage::save_job(const std::string& id, const std::string& type,
                       const std::string& target, const std::string& status,
                       const std::string& idempotency_key,
                       const json::Value& data) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "INSERT INTO jobs(id, type, target, status, idempotency_key, created_at, "
      "data) VALUES(?,?,?,?,?,?,?) "
      "ON CONFLICT(id) DO UPDATE SET type=excluded.type, "
      "target=excluded.target, status=excluded.status, "
      "idempotency_key=excluded.idempotency_key, data=excluded.data;");
  stmt.bind_text(1, id);
  stmt.bind_text(2, type);
  stmt.bind_text(3, target);
  stmt.bind_text(4, status);
  stmt.bind_text(5, idempotency_key);
  stmt.bind_int64(6, data.get_int("created_at", now_ms()));
  stmt.bind_text(7, data.dump());
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to persist job: ") + sqlite3_errmsg(db_));
  }
}

std::optional<json::Value> Storage::get_job(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_, "SELECT data FROM jobs WHERE id=? LIMIT 1;");
  stmt.bind_text(1, id);
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_ROW) {
    return json::Value::parse(column_text(stmt.get(), 0));
  }
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to read job: ") + sqlite3_errmsg(db_));
  }
  return std::nullopt;
}

std::vector<json::Value> Storage::list_jobs(int limit) {
  std::lock_guard<std::mutex> lock(mu_);
  if (limit <= 0) limit = 100;
  Statement stmt(db_, "SELECT data FROM jobs ORDER BY created_at DESC LIMIT ?;");
  stmt.bind_int(1, limit);
  std::vector<json::Value> out;
  int rc = SQLITE_ROW;
  while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
    try {
      out.push_back(json::Value::parse(column_text(stmt.get(), 0)));
    } catch (const std::exception&) {
      // 损坏记录跳过，不阻塞任务列表。
    }
  }
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to list jobs: ") + sqlite3_errmsg(db_));
  }
  return out;
}

std::optional<json::Value> Storage::find_job_by_idempotency(
    const std::string& key) {
  if (key.empty()) return std::nullopt;
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "SELECT data FROM jobs WHERE idempotency_key=? ORDER BY created_at DESC "
      "LIMIT 1;");
  stmt.bind_text(1, key);
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_ROW) {
    return json::Value::parse(column_text(stmt.get(), 0));
  }
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage, std::string("failed to lookup job: ") +
                                 sqlite3_errmsg(db_));
  }
  return std::nullopt;
}

void Storage::mark_interrupted_jobs(const std::string& reason) {
  std::lock_guard<std::mutex> lock(mu_);
  struct Row {
    std::string id;
    std::string data;
  };
  std::vector<Row> rows;
  {
    Statement select(
        db_,
        "SELECT id, data FROM jobs WHERE status IN ('queued', 'running');");
    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(select.get())) == SQLITE_ROW) {
      rows.push_back({column_text(select.get(), 0),
                      column_text(select.get(), 1)});
    }
    if (rc != SQLITE_DONE) {
      throw Error(kErrStorage, std::string("failed to scan jobs: ") +
                                   sqlite3_errmsg(db_));
    }
  }
  if (rows.empty()) return;
  Statement update(
      db_,
      "UPDATE jobs SET status='failed', data=? WHERE id=?;");
  const int64_t finished_at = now_ms();
  for (const auto& row : rows) {
    json::Value data;
    try {
      data = json::Value::parse(row.data);
    } catch (const std::exception&) {
      data = json::Value::object();
    }
    data.set("status", json::Value("failed"));
    data.set("error", json::Value(reason));
    data.set("finished_at", json::Value(finished_at));
    update.bind_text(1, data.dump());
    update.bind_text(2, row.id);
    if (sqlite3_step(update.get()) != SQLITE_DONE) {
      throw Error(kErrStorage, std::string("failed to update job: ") +
                                   sqlite3_errmsg(db_));
    }
    sqlite3_reset(update.get());
    sqlite3_clear_bindings(update.get());
  }
}

void Storage::save_backup(const std::string& id,
                          const std::string& instance_id, int64_t created_at,
                          const json::Value& data) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "INSERT INTO backups(id, instance_id, created_at, data) VALUES(?,?,?,?) "
      "ON CONFLICT(id) DO UPDATE SET instance_id=excluded.instance_id, "
      "created_at=excluded.created_at, data=excluded.data;");
  stmt.bind_text(1, id);
  stmt.bind_text(2, instance_id);
  stmt.bind_int64(3, created_at);
  stmt.bind_text(4, data.dump());
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to persist backup: ") +
                    sqlite3_errmsg(db_));
  }
}

std::vector<json::Value> Storage::list_backups(const std::string& instance_id,
                                               int limit) {
  std::lock_guard<std::mutex> lock(mu_);
  if (limit <= 0) limit = 100;
  Statement stmt(
      db_,
      "SELECT data FROM backups WHERE instance_id=? "
      "ORDER BY created_at DESC LIMIT ?;");
  stmt.bind_text(1, instance_id);
  stmt.bind_int(2, limit);
  std::vector<json::Value> out;
  int rc = SQLITE_ROW;
  while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
    try {
      out.push_back(json::Value::parse(column_text(stmt.get(), 0)));
    } catch (const std::exception&) {
    }
  }
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to list backups: ") + sqlite3_errmsg(db_));
  }
  return out;
}

void Storage::save_java_runtime(const std::string& id, int major,
                                const std::string& version,
                                const std::string& path, int64_t created_at,
                                const json::Value& data) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "INSERT INTO java_runtimes(id, major, version, path, created_at, data) "
      "VALUES(?,?,?,?,?,?) "
      "ON CONFLICT(id) DO UPDATE SET major=excluded.major, "
      "version=excluded.version, path=excluded.path, "
      "created_at=excluded.created_at, data=excluded.data;");
  stmt.bind_text(1, id);
  stmt.bind_int(2, major);
  stmt.bind_text(3, version);
  stmt.bind_text(4, path);
  stmt.bind_int64(5, created_at);
  stmt.bind_text(6, data.dump());
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to persist java runtime: ") +
                    sqlite3_errmsg(db_));
  }
}

std::vector<json::Value> Storage::list_java_runtimes(int limit) {
  std::lock_guard<std::mutex> lock(mu_);
  if (limit <= 0) limit = 100;
  Statement stmt(
      db_,
      "SELECT data FROM java_runtimes ORDER BY created_at DESC LIMIT ?;");
  stmt.bind_int(1, limit);
  std::vector<json::Value> out;
  int rc = SQLITE_ROW;
  while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
    try {
      out.push_back(json::Value::parse(column_text(stmt.get(), 0)));
    } catch (const std::exception&) {
    }
  }
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage, std::string("failed to list java runtimes: ") +
                                 sqlite3_errmsg(db_));
  }
  return out;
}

void Storage::save_pairing(const std::string& code_hash,
                           const std::string& device_name, int64_t created_at,
                           int64_t expires_at) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "INSERT OR REPLACE INTO pairings(code_hash, device_name, created_at, "
      "expires_at, status, consumed_at, device_id) "
      "VALUES(?,?,?,?,'pending',0,'');");
  stmt.bind_text(1, code_hash);
  stmt.bind_text(2, device_name);
  stmt.bind_int64(3, created_at);
  stmt.bind_int64(4, expires_at);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to save pairing: ") + sqlite3_errmsg(db_));
  }
}

std::optional<json::Value> Storage::get_pairing(
    const std::string& code_hash) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_,
                 "SELECT device_name, created_at, expires_at, status, "
                 "consumed_at, device_id FROM pairings WHERE code_hash=? "
                 "LIMIT 1;");
  stmt.bind_text(1, code_hash);
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_DONE) return std::nullopt;
  if (rc != SQLITE_ROW) {
    throw Error(kErrStorage,
                std::string("failed to read pairing: ") + sqlite3_errmsg(db_));
  }
  json::Value value = json::Value::object();
  value.set("device_name", json::Value(column_text(stmt.get(), 0)));
  value.set("created_at", json::Value(static_cast<int64_t>(sqlite3_column_int64(stmt.get(), 1))));
  value.set("expires_at", json::Value(static_cast<int64_t>(sqlite3_column_int64(stmt.get(), 2))));
  value.set("status", json::Value(column_text(stmt.get(), 3)));
  value.set("consumed_at", json::Value(static_cast<int64_t>(sqlite3_column_int64(stmt.get(), 4))));
  value.set("device_id", json::Value(column_text(stmt.get(), 5)));
  return value;
}

void Storage::consume_pairing(const std::string& code_hash,
                              const std::string& device_id,
                              int64_t consumed_at) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_,
                 "UPDATE pairings SET status='consumed', consumed_at=?, "
                 "device_id=? WHERE code_hash=?;");
  stmt.bind_int64(1, consumed_at);
  stmt.bind_text(2, device_id);
  stmt.bind_text(3, code_hash);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage, std::string("failed to consume pairing: ") +
                                 sqlite3_errmsg(db_));
  }
}

void Storage::purge_expired_pairings(int64_t now) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_,
                 "DELETE FROM pairings WHERE status='pending' AND "
                 "expires_at<?;");
  stmt.bind_int64(1, now);
  sqlite3_step(stmt.get());
}

void Storage::save_device(const std::string& device_id,
                          const std::string& name,
                          const std::string& token_hash, int64_t created_at) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(
      db_,
      "INSERT OR REPLACE INTO devices(device_id, name, token_hash, trusted, "
      "created_at, last_seen, revoked) VALUES(?,?,?,1,?,0,0);");
  stmt.bind_text(1, device_id);
  stmt.bind_text(2, name);
  stmt.bind_text(3, token_hash);
  stmt.bind_int64(4, created_at);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to save device: ") + sqlite3_errmsg(db_));
  }
}

std::optional<json::Value> Storage::get_device_by_token_hash(
    const std::string& token_hash) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_,
                 "SELECT device_id, name, trusted, created_at, last_seen, "
                 "revoked FROM devices WHERE token_hash=? LIMIT 1;");
  stmt.bind_text(1, token_hash);
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_DONE) return std::nullopt;
  if (rc != SQLITE_ROW) {
    throw Error(kErrStorage,
                std::string("failed to read device: ") + sqlite3_errmsg(db_));
  }
  json::Value value = json::Value::object();
  value.set("device_id", json::Value(column_text(stmt.get(), 0)));
  value.set("name", json::Value(column_text(stmt.get(), 1)));
  value.set("trusted", json::Value(sqlite3_column_int(stmt.get(), 2) != 0));
  value.set("created_at", json::Value(static_cast<int64_t>(sqlite3_column_int64(stmt.get(), 3))));
  value.set("last_seen", json::Value(static_cast<int64_t>(sqlite3_column_int64(stmt.get(), 4))));
  value.set("revoked", json::Value(sqlite3_column_int(stmt.get(), 5) != 0));
  return value;
}

std::vector<json::Value> Storage::list_devices() {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_,
                 "SELECT device_id, name, trusted, created_at, last_seen, "
                 "revoked FROM devices ORDER BY created_at ASC;");
  std::vector<json::Value> out;
  int rc = SQLITE_ROW;
  while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
    json::Value value = json::Value::object();
    value.set("device_id", json::Value(column_text(stmt.get(), 0)));
    value.set("name", json::Value(column_text(stmt.get(), 1)));
    value.set("trusted",
              json::Value(sqlite3_column_int(stmt.get(), 2) != 0));
    value.set("created_at", json::Value(static_cast<int64_t>(sqlite3_column_int64(stmt.get(), 3))));
    value.set("last_seen", json::Value(static_cast<int64_t>(sqlite3_column_int64(stmt.get(), 4))));
    value.set("revoked", json::Value(sqlite3_column_int(stmt.get(), 5) != 0));
    out.push_back(std::move(value));
  }
  if (rc != SQLITE_DONE) {
    throw Error(kErrStorage, std::string("failed to list devices: ") +
                                 sqlite3_errmsg(db_));
  }
  return out;
}

void Storage::revoke_device(const std::string& device_id, int64_t at) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_,
                 "UPDATE devices SET revoked=1, trusted=0, last_seen=? "
                 "WHERE device_id=?;");
  stmt.bind_int64(1, at);
  stmt.bind_text(2, device_id);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    throw Error(kErrStorage,
                std::string("failed to revoke device: ") + sqlite3_errmsg(db_));
  }
}

void Storage::touch_device(const std::string& device_id, int64_t at) {
  std::lock_guard<std::mutex> lock(mu_);
  Statement stmt(db_, "UPDATE devices SET last_seen=? WHERE device_id=?;");
  stmt.bind_int64(1, at);
  stmt.bind_text(2, device_id);
  sqlite3_step(stmt.get());
}

}  // namespace hmcsm
