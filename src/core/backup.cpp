#include "core/backup.h"

#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#include "core/common.h"
#include "core/crypto.h"
#include "hmcsm/version.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

constexpr uint32_t kLocalHeaderSig = 0x04034b50u;
constexpr uint32_t kCentralHeaderSig = 0x02014b50u;
constexpr uint32_t kEndOfCentralSig = 0x06054b50u;
constexpr uint64_t kMaxZip32 = 0xFFFFFFFFull;

struct PendingEntry {
  std::string name;
  fs::path absolute;
  uint64_t size = 0;
  uint32_t crc = 0;
};

struct CentralEntry {
  std::string name;
  uint32_t crc = 0;
  uint32_t size = 0;
  uint32_t offset = 0;
  uint16_t dos_date = 0;
  uint16_t dos_time = 0;
};

void put16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xFF));
  out.push_back(static_cast<char>((value >> 8) & 0xFF));
}

void put32(std::string& out, uint32_t value) {
  out.push_back(static_cast<char>(value & 0xFF));
  out.push_back(static_cast<char>((value >> 8) & 0xFF));
  out.push_back(static_cast<char>((value >> 16) & 0xFF));
  out.push_back(static_cast<char>((value >> 24) & 0xFF));
}

void dos_datetime(std::time_t when, uint16_t* dos_date, uint16_t* dos_time) {
  std::tm value{};
  localtime_r(&when, &value);
  const int year = value.tm_year + 1900;
  *dos_date = static_cast<uint16_t>(((year - 1980) << 9) |
                                    ((value.tm_mon + 1) << 5) | value.tm_mday);
  *dos_time = static_cast<uint16_t>((value.tm_hour << 11) |
                                    (value.tm_min << 5) | (value.tm_sec / 2));
}

uint32_t crc_of_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    throw Error(kErrStorage, "failed to open file for backup: " + path.string());
  }
  uLong crc = crc32(0L, Z_NULL, 0);
  char buffer[64 * 1024];
  while (in) {
    in.read(buffer, sizeof(buffer));
    const auto read = in.gcount();
    if (read > 0) {
      crc = crc32(crc, reinterpret_cast<const Bytef*>(buffer),
                  static_cast<uInt>(read));
    }
  }
  if (in.bad()) {
    throw Error(kErrStorage, "failed to read file for backup: " + path.string());
  }
  return static_cast<uint32_t>(crc);
}

bool path_is_within(const fs::path& child, const fs::path& parent) {
  const fs::path relative = child.lexically_relative(parent);
  if (relative.empty()) return false;
  for (const auto& part : relative) {
    if (part == "..") return false;
  }
  return true;
}

std::vector<PendingEntry> collect_entries(const fs::path& root,
                                          const fs::path& exclude) {
  std::vector<PendingEntry> entries;
  std::error_code ec;
  fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied,
                                      ec);
  if (ec) {
    throw Error(kErrStorage, "failed to scan instance directory: " + ec.message());
  }
  for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    const fs::path path = it->path();
    const auto status = it->symlink_status(ec);
    if (ec || fs::is_symlink(status)) continue;
    if (!fs::is_regular_file(status)) continue;
    if (!exclude.empty() && path_is_within(path, exclude)) {
      if (fs::is_directory(status)) it.disable_recursion_pending();
      continue;
    }
    PendingEntry entry;
    entry.absolute = path;
    entry.name = fs::relative(path, root, ec).generic_string();
    if (ec || entry.name.empty()) continue;
    entry.size = static_cast<uint64_t>(fs::file_size(path, ec));
    if (ec) continue;
    entries.push_back(std::move(entry));
  }
  std::sort(entries.begin(), entries.end(),
            [](const PendingEntry& a, const PendingEntry& b) {
              return a.name < b.name;
            });
  for (auto& entry : entries) entry.crc = crc_of_file(entry.absolute);
  return entries;
}

std::vector<CentralEntry> write_zip(const std::vector<PendingEntry>& entries,
                                    const fs::path& zip_path) {
  std::ofstream out(zip_path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    throw Error(kErrStorage, "failed to create backup archive: " +
                                 zip_path.string());
  }

  std::vector<CentralEntry> central;
  central.reserve(entries.size());
  uint64_t offset = 0;
  uint16_t dos_date = 0;
  uint16_t dos_time = 0;
  dos_datetime(std::time(nullptr), &dos_date, &dos_time);

  for (const auto& entry : entries) {
    if (entry.size > kMaxZip32 || entry.name.size() > 0xFFFF) {
      throw Error(kErrInvalidArgument,
                  "file is too large for the M1 zip writer: " + entry.name);
    }
    std::string header;
    put32(header, kLocalHeaderSig);
    put16(header, 20);
    put16(header, 0x0800);
    put16(header, 0);
    put16(header, dos_time);
    put16(header, dos_date);
    put32(header, entry.crc);
    put32(header, static_cast<uint32_t>(entry.size));
    put32(header, static_cast<uint32_t>(entry.size));
    put16(header, static_cast<uint16_t>(entry.name.size()));
    put16(header, 0);
    header += entry.name;

    CentralEntry item;
    item.name = entry.name;
    item.crc = entry.crc;
    item.size = static_cast<uint32_t>(entry.size);
    item.offset = static_cast<uint32_t>(offset);
    item.dos_date = dos_date;
    item.dos_time = dos_time;
    central.push_back(item);

    out.write(header.data(), static_cast<std::streamsize>(header.size()));
    offset += header.size();

    std::ifstream in(entry.absolute, std::ios::binary);
    if (!in.is_open()) {
      throw Error(kErrStorage,
                  "failed to open file during backup: " + entry.name);
    }
    char buffer[64 * 1024];
    uint64_t written = 0;
    while (in) {
      in.read(buffer, sizeof(buffer));
      const auto read = in.gcount();
      if (read > 0) {
        out.write(buffer, read);
        written += static_cast<uint64_t>(read);
      }
    }
    if (written != entry.size || in.bad()) {
      throw Error(kErrStorage,
                  "file changed while backing up: " + entry.name);
    }
    offset += written;
    if (offset > kMaxZip32) {
      throw Error(kErrInvalidArgument,
                  "backup exceeds 4 GiB; ZIP64 is required for this instance");
    }
  }

  const uint64_t central_offset = offset;
  for (const auto& item : central) {
    std::string header;
    put32(header, kCentralHeaderSig);
    put16(header, 20);
    put16(header, 20);
    put16(header, 0x0800);
    put16(header, 0);
    put16(header, item.dos_time);
    put16(header, item.dos_date);
    put32(header, item.crc);
    put32(header, item.size);
    put32(header, item.size);
    put16(header, static_cast<uint16_t>(item.name.size()));
    put16(header, 0);
    put16(header, 0);
    put16(header, 0);
    put16(header, 0);
    put32(header, 0);
    put32(header, item.offset);
    header += item.name;
    out.write(header.data(), static_cast<std::streamsize>(header.size()));
    offset += header.size();
  }

  if (central.size() > 0xFFFF || offset > kMaxZip32) {
    throw Error(kErrInvalidArgument,
                "backup exceeds ZIP32 limits; ZIP64 is required");
  }

  std::string end;
  put32(end, kEndOfCentralSig);
  put16(end, 0);
  put16(end, 0);
  put16(end, static_cast<uint16_t>(central.size()));
  put16(end, static_cast<uint16_t>(central.size()));
  put32(end, static_cast<uint32_t>(offset - central_offset));
  put32(end, static_cast<uint32_t>(central_offset));
  put16(end, 0);
  out.write(end.data(), static_cast<std::streamsize>(end.size()));
  out.flush();
  if (!out.good()) {
    throw Error(kErrStorage, "failed to finalize backup archive");
  }
  return central;
}

}  // namespace

BackupManager::BackupManager(std::string data_dir, Storage& storage,
                             InstanceRegistry& registry, Logger& logger,
                             EventBus& bus)
    : data_dir_(std::move(data_dir)),
      storage_(storage),
      registry_(registry),
      logger_(logger),
      bus_(bus) {}

json::Value BackupManager::create(const std::string& instance_id) {
  const Instance instance = registry_.require(instance_id);
  std::error_code ec;
  const fs::path root = fs::weakly_canonical(instance.root_dir, ec);
  if (ec || !fs::is_directory(root)) {
    throw_error(kErrInvalidArgument,
                "instance directory is not available: " + instance.root_dir);
  }
  const fs::path backup_dir =
      fs::path(data_dir_) / "backups" / instance_id;
  fs::create_directories(backup_dir, ec);
  if (ec) {
    throw Error(kErrStorage,
                "failed to create backup directory: " + ec.message());
  }
  const std::string id = generate_id("bkp");
  const fs::path zip_path = backup_dir / (id + ".zip");
  const fs::path manifest_path = backup_dir / (id + ".json");

  try {
    const auto entries = collect_entries(root, backup_dir);
    const auto central = write_zip(entries, zip_path);

    json::Value list = json::Value::array();
    for (const auto& item : central) {
      json::Value entry = json::Value::object();
      entry.set("path", json::Value(item.name));
      entry.set("size", json::Value(static_cast<int64_t>(item.size)));
      entry.set("crc32", json::Value(static_cast<int64_t>(item.crc)));
      list.push_back(std::move(entry));
    }

    const auto zip_size = static_cast<int64_t>(fs::file_size(zip_path, ec));
    const std::string zip_sha256 = sha256_file(zip_path.string());
    json::Value manifest = json::Value::object();
    manifest.set("id", json::Value(id));
    manifest.set("instance_id", json::Value(instance_id));
    manifest.set("instance_name", json::Value(instance.name));
    manifest.set("created_at", json::Value(now_ms()));
    manifest.set("type", json::Value("full"));
    manifest.set("format", json::Value("zip"));
    manifest.set("compression", json::Value("stored"));
    manifest.set("zip_path", json::Value(zip_path.string()));
    manifest.set("manifest_path", json::Value(manifest_path.string()));
    manifest.set("zip_size", json::Value(zip_size));
    manifest.set("zip_sha256", json::Value(zip_sha256));
    manifest.set("entries", std::move(list));
    manifest.set("tool_version", json::Value(HMCSM_VERSION_STRING));

    write_file_atomic(manifest_path.string(), manifest.dump());
    storage_.save_backup(id, instance_id, now_ms(), manifest);

    Event event;
    event.type = "backup.created";
    event.instance_id = instance_id;
    event.level = "info";
    event.payload = json::Value::object();
    event.payload.set("backup_id", json::Value(id));
    event.payload.set("zip_path", json::Value(zip_path.string()));
    event.payload.set("zip_size", json::Value(zip_size));
    bus_.publish(std::move(event));

    logger_.log(LogLevel::Info, "backup", "backup created", [&] {
      json::Value fields = json::Value::object();
      fields.set("instance_id", json::Value(instance_id));
      fields.set("backup_id", json::Value(id));
      fields.set("zip_size", json::Value(zip_size));
      return fields;
    }());
    return manifest;
  } catch (...) {
    fs::remove(zip_path, ec);
    throw;
  }
}

json::Value BackupManager::list(const std::string& instance_id) {
  registry_.require(instance_id);
  json::Value array = json::Value::array();
  for (auto& backup : storage_.list_backups(instance_id, 200)) {
    // 列表接口去掉逐文件清单，避免响应过大；完整清单在 .json 与数据库中。
    backup.set("entries", json::Value(static_cast<int64_t>(
                              backup.find("entries") != nullptr &&
                                      backup.find("entries")->is_array()
                                  ? backup.find("entries")->as_array().size()
                                  : 0)));
    array.push_back(std::move(backup));
  }
  return array;
}

}  // namespace hmcsm
