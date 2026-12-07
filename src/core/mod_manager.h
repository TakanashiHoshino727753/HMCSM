#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/download.h"
#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/management.h"

namespace hmcsm {

// 从 JAR 中解析出的 Mod / 插件元数据。
struct ModMetadata {
  std::string mod_id;
  std::string name;
  std::string version;
  std::string loader;  // fabric / quilt / forge / neoforge / paper / bukkit / unknown
  std::string side = "both";  // client / server / both
  std::vector<std::string> authors;
  std::vector<std::string> dependencies;
  std::string source;  // 元数据文件，例如 fabric.mod.json

  json::Value to_json() const;
};

// 只读取 ZIP 中央目录与指定条目，避免整包载入内存。
class JarInspector {
 public:
  explicit JarInspector(std::string path);

  bool valid() const { return valid_; }
  const std::vector<std::string>& entry_names() const { return entry_names_; }
  // 读取条目内容；不存在、压缩方式不支持或超出上限时返回空。
  std::optional<std::string> read_entry(const std::string& name,
                                        size_t max_bytes = 1024 * 1024) const;

 private:
  struct Entry {
    std::string name;
    uint16_t method = 0;
    uint64_t compressed_size = 0;
    uint64_t uncompressed_size = 0;
    uint64_t local_offset = 0;
  };

  void parse();

  std::string path_;
  bool valid_ = false;
  std::vector<Entry> entries_;
  std::vector<std::string> entry_names_;
};

struct ModEntry {
  std::string file_name;  // 含 .jar 或 .jar.disabled
  std::string path;       // 相对实例根目录
  std::string kind;       // mod / plugin
  bool enabled = true;
  int64_t size = 0;
  int64_t mtime = 0;
  std::string sha256;
  ModMetadata metadata;

  json::Value to_json() const;
};

// Mod / 插件管理：目录发现、JAR 元数据、安装、启用 / 停用与删除。
// 目录内部内容不做强 schema，所有操作都限制在实例根目录内。
class ModManager {
 public:
  ModManager(InstanceRegistry& registry, Management& management,
             DownloadManager& downloader, Logger& logger, EventBus& bus);

  json::Value list(const std::string& instance_id);

  // 安装：spec 支持 url、filename、kind(mod/plugin)、sha256、overwrite。
  // 下载与校验由 Download Manager 完成，成功后返回条目描述。
  json::Value install(const std::string& instance_id, const json::Value& spec,
                      const DownloadProgressFn& progress,
                      const DownloadCancelFn& canceled);

  json::Value toggle(const std::string& instance_id,
                     const std::string& file_name, bool enabled);
  void remove(const std::string& instance_id, const std::string& file_name);

  // 纯解析函数，便于离线单元测试。
  static ModMetadata parse_fabric_json(const std::string& text);
  static ModMetadata parse_quilt_json(const std::string& text);
  static ModMetadata parse_plugin_yaml(const std::string& text);
  static ModMetadata parse_mods_toml(const std::string& text, bool neoforge);
  static ModMetadata inspect(const std::string& jar_path,
                             const std::string& kind_hint);
  static std::string normalize_file_name(const std::string& name);

 private:
  struct Located {
    std::string directory;  // 绝对目录
    std::string kind;
    std::string file_name;
    bool enabled = true;
  };

  std::optional<Located> locate(const std::string& instance_id,
                                const std::string& file_name,
                                const Instance& instance);
  ModEntry describe(const std::string& instance_id, const Located& located);

  InstanceRegistry& registry_;
  Management& management_;
  DownloadManager& downloader_;
  Logger& logger_;
  EventBus& bus_;
};

}  // namespace hmcsm
