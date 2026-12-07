#include "core/mod_manager.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "core/common.h"
#include "core/crypto.h"
#include "core/file_service.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

constexpr uint32_t kCentralHeaderSig = 0x02014b50u;
constexpr uint32_t kEndOfCentralSig = 0x06054b50u;
constexpr uint32_t kLocalHeaderSig = 0x04034b50u;

uint16_t read_u16(const char* data) {
  return static_cast<uint16_t>(static_cast<unsigned char>(data[0]) |
                               (static_cast<unsigned char>(data[1]) << 8));
}

uint32_t read_u32(const char* data) {
  return static_cast<uint32_t>(static_cast<unsigned char>(data[0])) |
         (static_cast<uint32_t>(static_cast<unsigned char>(data[1])) << 8) |
         (static_cast<uint32_t>(static_cast<unsigned char>(data[2])) << 16) |
         (static_cast<uint32_t>(static_cast<unsigned char>(data[3])) << 24);
}

std::string trim(std::string text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const auto last = text.find_last_not_of(" \t\r\n");
  return text.substr(first, last - first + 1);
}

std::string strip_quotes(std::string text) {
  text = trim(std::move(text));
  if (text.size() >= 2 &&
      ((text.front() == '"' && text.back() == '"') ||
       (text.front() == '\'' && text.back() == '\''))) {
    text = text.substr(1, text.size() - 2);
  }
  return text;
}

bool ends_with_icase(const std::string& text, const std::string& suffix) {
  if (text.size() < suffix.size()) return false;
  const size_t offset = text.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(text[offset + i])) !=
        std::tolower(static_cast<unsigned char>(suffix[i]))) {
      return false;
    }
  }
  return true;
}

std::string file_stem(const std::string& file_name) {
  std::string name = file_name;
  if (ends_with_icase(name, ".disabled")) name.resize(name.size() - 9);
  if (ends_with_icase(name, ".jar")) name.resize(name.size() - 4);
  return name;
}

std::string basename_of_url(const std::string& url) {
  std::string path = url;
  const auto query = path.find_first_of("?#");
  if (query != std::string::npos) path.resize(query);
  const auto slash = path.find_last_of('/');
  if (slash != std::string::npos) path = path.substr(slash + 1);
  return path;
}

int64_t mtime_ms(const fs::path& path) {
  std::error_code ec;
  const auto time = fs::last_write_time(path, ec);
  if (ec) return 0;
  const auto system_time =
      std::chrono::time_point_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now() +
          (time - fs::file_time_type::clock::now()));
  return system_time.time_since_epoch().count();
}

std::vector<std::string> split_inline_list(const std::string& value) {
  std::vector<std::string> out;
  std::string text = trim(value);
  if (text.size() >= 2 && text.front() == '[' && text.back() == ']') {
    text = text.substr(1, text.size() - 2);
  }
  for (const auto& part : split_string(text, ',')) {
    const std::string item = strip_quotes(part);
    if (!item.empty()) out.push_back(item);
  }
  return out;
}

std::string normalize_side(std::string side) {
  std::transform(side.begin(), side.end(), side.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  if (side == "client" || side == "client_only") return "client";
  if (side == "server" || side == "server_only") return "server";
  return "both";
}

}  // namespace

json::Value ModMetadata::to_json() const {
  json::Value value = json::Value::object();
  value.set("mod_id", json::Value(mod_id));
  value.set("name", json::Value(name));
  value.set("version", json::Value(version));
  value.set("loader", json::Value(loader));
  value.set("side", json::Value(side));
  json::Value authors_json = json::Value::array();
  for (const auto& author : authors) authors_json.push_back(json::Value(author));
  value.set("authors", std::move(authors_json));
  json::Value dependencies_json = json::Value::array();
  for (const auto& dependency : dependencies) {
    dependencies_json.push_back(json::Value(dependency));
  }
  value.set("dependencies", std::move(dependencies_json));
  value.set("source", json::Value(source));
  return value;
}

json::Value ModEntry::to_json() const {
  json::Value value = json::Value::object();
  value.set("file_name", json::Value(file_name));
  value.set("path", json::Value(path));
  value.set("kind", json::Value(kind));
  value.set("enabled", json::Value(enabled));
  value.set("size", json::Value(size));
  value.set("mtime", json::Value(mtime));
  value.set("sha256", json::Value(sha256));
  value.set("metadata", metadata.to_json());
  return value;
}

JarInspector::JarInspector(std::string path) : path_(std::move(path)) {
  try {
    parse();
  } catch (const std::exception&) {
    valid_ = false;
    entries_.clear();
    entry_names_.clear();
  }
}

void JarInspector::parse() {
  std::ifstream in(path_, std::ios::binary);
  if (!in.is_open()) return;
  in.seekg(0, std::ios::end);
  const auto end = in.tellg();
  if (end < 22) return;
  const uint64_t file_size = static_cast<uint64_t>(end);
  const size_t tail_size =
      static_cast<size_t>(std::min<uint64_t>(file_size, 22 + 65535));
  std::string tail(tail_size, '\0');
  in.seekg(static_cast<std::streamoff>(file_size - tail_size));
  in.read(tail.data(), static_cast<std::streamsize>(tail.size()));
  if (!in) return;

  size_t eocd = std::string::npos;
  for (size_t i = tail.size(); i >= 22; --i) {
    const size_t pos = i - 22;
    if (read_u32(tail.data() + pos) == kEndOfCentralSig) {
      eocd = pos;
      break;
    }
  }
  if (eocd == std::string::npos) return;

  const uint16_t total = read_u16(tail.data() + eocd + 10);
  const uint32_t central_size = read_u32(tail.data() + eocd + 12);
  const uint32_t central_offset = read_u32(tail.data() + eocd + 16);
  // ZIP64 需要额外的定位器与扩展字段，M1.5 暂不解析，按无元数据处理。
  if (total == 0xFFFF || central_size == 0xFFFFFFFFu ||
      central_offset == 0xFFFFFFFFu) {
    return;
  }
  if (static_cast<uint64_t>(central_offset) + central_size > file_size) return;

  in.clear();
  in.seekg(central_offset);
  for (uint16_t i = 0; i < total; ++i) {
    char header[46];
    in.read(header, sizeof(header));
    if (!in || read_u32(header) != kCentralHeaderSig) return;
    const uint16_t name_length = read_u16(header + 28);
    const uint16_t extra_length = read_u16(header + 30);
    const uint16_t comment_length = read_u16(header + 32);
    Entry entry;
    entry.method = read_u16(header + 10);
    entry.compressed_size = read_u32(header + 20);
    entry.uncompressed_size = read_u32(header + 24);
    entry.local_offset = read_u32(header + 42);
    if (entry.compressed_size == 0xFFFFFFFFu ||
        entry.uncompressed_size == 0xFFFFFFFFu ||
        entry.local_offset == 0xFFFFFFFFu) {
      in.seekg(name_length + extra_length + comment_length, std::ios::cur);
      continue;
    }
    entry.name.resize(name_length);
    if (name_length > 0) {
      in.read(entry.name.data(), name_length);
      if (!in) return;
    }
    in.seekg(extra_length + comment_length, std::ios::cur);
    if (!in) return;
    entry_names_.push_back(entry.name);
    entries_.push_back(std::move(entry));
  }
  valid_ = true;
}

std::optional<std::string> JarInspector::read_entry(const std::string& name,
                                                    size_t max_bytes) const {
  if (!valid_) return std::nullopt;
  const Entry* found = nullptr;
  for (const auto& entry : entries_) {
    if (entry.name == name) {
      found = &entry;
      break;
    }
  }
  if (found == nullptr) return std::nullopt;
  if (found->method != 0 && found->method != 8) return std::nullopt;
  if (found->uncompressed_size > max_bytes) return std::nullopt;

  std::ifstream in(path_, std::ios::binary);
  if (!in.is_open()) return std::nullopt;
  in.seekg(static_cast<std::streamoff>(found->local_offset));
  char header[30];
  in.read(header, sizeof(header));
  if (!in || read_u32(header) != kLocalHeaderSig) return std::nullopt;
  const uint16_t name_length = read_u16(header + 26);
  const uint16_t extra_length = read_u16(header + 28);
  in.seekg(name_length + extra_length, std::ios::cur);
  if (!in) return std::nullopt;

  std::string compressed(found->compressed_size, '\0');
  if (!compressed.empty()) {
    in.read(compressed.data(), static_cast<std::streamsize>(compressed.size()));
    if (!in) return std::nullopt;
  }
  if (found->method == 0) {
    if (compressed.size() > max_bytes) return std::nullopt;
    return compressed;
  }

  z_stream stream{};
  if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return std::nullopt;
  std::string output(found->uncompressed_size, '\0');
  if (output.empty()) output.resize(1);
  stream.next_in =
      reinterpret_cast<Bytef*>(const_cast<char*>(compressed.data()));
  stream.avail_in = static_cast<uInt>(compressed.size());
  stream.next_out = reinterpret_cast<Bytef*>(output.data());
  stream.avail_out = static_cast<uInt>(output.size());
  const int rc = inflate(&stream, Z_FINISH);
  const uLong produced = stream.total_out;
  inflateEnd(&stream);
  if (rc != Z_STREAM_END && rc != Z_OK && rc != Z_BUF_ERROR) {
    return std::nullopt;
  }
  if (produced > max_bytes) return std::nullopt;
  output.resize(produced);
  return output;
}

ModMetadata ModManager::parse_fabric_json(const std::string& text) {
  const json::Value value = json::Value::parse(text);
  if (!value.is_object()) {
    throw_error(kErrInvalidArgument, "fabric.mod.json is not an object");
  }
  ModMetadata metadata;
  metadata.loader = "fabric";
  metadata.source = "fabric.mod.json";
  metadata.mod_id = value.get_string("id");
  metadata.name = value.get_string("name", metadata.mod_id);
  metadata.version = value.get_string("version");
  metadata.side = normalize_side(value.get_string("environment", "both"));
  const json::Value* authors = value.find("authors");
  if (authors != nullptr && authors->is_array()) {
    for (const auto& author : authors->as_array()) {
      if (author.is_string()) {
        metadata.authors.push_back(author.as_string());
      } else if (author.is_object()) {
        const std::string name = author.get_string("name");
        if (!name.empty()) metadata.authors.push_back(name);
      }
    }
  }
  const json::Value* depends = value.find("depends");
  if (depends != nullptr && depends->is_object()) {
    for (const auto& [key, ignored] : depends->as_object()) {
      (void)ignored;
      if (key != "minecraft" && key != "java" && key != "fabricloader") {
        metadata.dependencies.push_back(key);
      }
    }
  }
  return metadata;
}

ModMetadata ModManager::parse_quilt_json(const std::string& text) {
  const json::Value value = json::Value::parse(text);
  const json::Value* loader = value.find("quilt_loader");
  if (loader == nullptr || !loader->is_object()) {
    throw_error(kErrInvalidArgument, "quilt.mod.json has no quilt_loader");
  }
  ModMetadata metadata;
  metadata.loader = "quilt";
  metadata.source = "quilt.mod.json";
  metadata.mod_id = loader->get_string("id");
  metadata.version = loader->get_string("version");
  const json::Value* meta = loader->find("metadata");
  metadata.name = meta != nullptr ? meta->get_string("name", metadata.mod_id)
                                  : metadata.mod_id;
  const json::Value* minecraft = value.find("minecraft");
  if (minecraft != nullptr) {
    metadata.side = normalize_side(minecraft->get_string("environment", "both"));
  }
  const json::Value* depends = loader->find("depends");
  if (depends != nullptr && depends->is_array()) {
    for (const auto& entry : depends->as_array()) {
      if (!entry.is_object()) continue;
      const std::string id = entry.get_string("id");
      if (!id.empty() && id != "minecraft" && id != "java" &&
          id != "quilt_loader") {
        metadata.dependencies.push_back(id);
      }
    }
  }
  return metadata;
}

ModMetadata ModManager::parse_plugin_yaml(const std::string& text) {
  ModMetadata metadata;
  metadata.loader = "bukkit";
  metadata.source = "plugin.yml";
  metadata.side = "server";
  std::string current_list;
  std::string api_version;
  size_t pos = 0;
  while (pos <= text.size()) {
    const auto end = text.find('\n', pos);
    const std::string raw =
        text.substr(pos, end == std::string::npos ? std::string::npos
                                                  : end - pos);
    pos = end == std::string::npos ? text.size() + 1 : end + 1;
    if (raw.empty() || raw[0] == '#') continue;
    const bool nested = raw[0] == ' ' || raw[0] == '\t';
    const std::string line = trim(raw);
    if (line.empty() || line[0] == '#') continue;
    if (nested) {
      if (!current_list.empty() && line.rfind("- ", 0) == 0) {
        const std::string item = strip_quotes(line.substr(2));
        if (current_list == "depend" || current_list == "softdepend") {
          if (!item.empty()) metadata.dependencies.push_back(item);
        } else if (current_list == "authors") {
          if (!item.empty()) metadata.authors.push_back(item);
        }
      }
      continue;
    }
    const auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = trim(line.substr(0, colon));
    const std::string value = strip_quotes(line.substr(colon + 1));
    current_list.clear();
    if (key == "name") {
      metadata.name = value;
    } else if (key == "version") {
      metadata.version = value;
    } else if (key == "main") {
      metadata.mod_id = value;
    } else if (key == "api-version") {
      api_version = value;
    } else if (key == "depend" || key == "softdepend") {
      for (const auto& item : split_inline_list(value)) {
        metadata.dependencies.push_back(item);
      }
      current_list = key;
    } else if (key == "authors" || key == "author") {
      for (const auto& item : split_inline_list(value)) {
        metadata.authors.push_back(item);
      }
      current_list = key == "authors" ? "authors" : "";
    }
  }
  if (!api_version.empty()) metadata.loader = "paper";
  if (metadata.name.empty()) metadata.name = metadata.mod_id;
  return metadata;
}

ModMetadata ModManager::parse_mods_toml(const std::string& text, bool neoforge) {
  ModMetadata metadata;
  metadata.loader = neoforge ? "neoforge" : "forge";
  metadata.source =
      neoforge ? "META-INF/neoforge.mods.toml" : "META-INF/mods.toml";
  bool in_mods = false;
  bool mods_done = false;
  bool in_dependencies = false;
  size_t pos = 0;
  while (pos <= text.size()) {
    const auto end = text.find('\n', pos);
    const std::string raw =
        text.substr(pos, end == std::string::npos ? std::string::npos
                                                  : end - pos);
    pos = end == std::string::npos ? text.size() + 1 : end + 1;
    const std::string line = trim(raw);
    if (line.empty() || line[0] == '#') continue;
    if (line.rfind("[[", 0) == 0) {
      if (line == "[[mods]]") {
        if (!mods_done) in_mods = true;
      } else {
        if (in_mods) mods_done = true;
        in_mods = false;
      }
      in_dependencies = line.rfind("[[dependencies", 0) == 0;
      continue;
    }
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = trim(line.substr(0, eq));
    const std::string value = strip_quotes(line.substr(eq + 1));
    if (in_mods) {
      if (key == "modId") {
        metadata.mod_id = value;
      } else if (key == "displayName") {
        metadata.name = value;
      } else if (key == "version") {
        metadata.version = value;
      } else if (key == "side") {
        metadata.side = normalize_side(value);
      }
    } else if (in_dependencies && key == "modId") {
      if (!value.empty() && value != "minecraft" && value != "neoforge" &&
          value != "forge" && value != "java") {
        metadata.dependencies.push_back(value);
      }
    }
  }
  if (metadata.name.empty()) metadata.name = metadata.mod_id;
  return metadata;
}

ModMetadata ModManager::inspect(const std::string& jar_path,
                                const std::string& kind_hint) {
  ModMetadata metadata;
  JarInspector jar(jar_path);
  if (jar.valid()) {
    struct Candidate {
      const char* entry;
      int kind;  // 0 fabric, 1 quilt, 2 neoforge, 3 forge, 4 plugin
    };
    const Candidate candidates[] = {
        {"fabric.mod.json", 0}, {"quilt.mod.json", 1},
        {"META-INF/neoforge.mods.toml", 2}, {"META-INF/mods.toml", 3},
        {"paper-plugin.yml", 4}, {"plugin.yml", 4}};
    for (const auto& candidate : candidates) {
      const auto content = jar.read_entry(candidate.entry);
      if (!content.has_value()) continue;
      try {
        ModMetadata parsed;
        switch (candidate.kind) {
          case 0: parsed = parse_fabric_json(*content); break;
          case 1: parsed = parse_quilt_json(*content); break;
          case 2: parsed = parse_mods_toml(*content, true); break;
          case 3: parsed = parse_mods_toml(*content, false); break;
          default: parsed = parse_plugin_yaml(*content); break;
        }
        if (!parsed.name.empty() || !parsed.mod_id.empty()) return parsed;
      } catch (const std::exception&) {
        // 元数据损坏时继续尝试下一个描述文件。
      }
    }
    const auto manifest = jar.read_entry("META-INF/MANIFEST.MF");
    if (manifest.has_value()) {
      ModMetadata parsed;
      parsed.source = "META-INF/MANIFEST.MF";
      size_t pos = 0;
      while (pos <= manifest->size()) {
        const auto end = manifest->find('\n', pos);
        const std::string line = trim(manifest->substr(
            pos, end == std::string::npos ? std::string::npos : end - pos));
        pos = end == std::string::npos ? manifest->size() + 1 : end + 1;
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = trim(line.substr(0, colon));
        const std::string value = strip_quotes(line.substr(colon + 1));
        if (key == "Implementation-Title") parsed.name = value;
        if (key == "Implementation-Version") parsed.version = value;
      }
      if (!parsed.name.empty() || !parsed.version.empty()) {
        parsed.loader = "unknown";
        parsed.side = kind_hint == "plugin" ? "server" : "both";
        return parsed;
      }
    }
  }

  metadata.loader = kind_hint == "plugin" ? "bukkit" : "unknown";
  metadata.side = kind_hint == "plugin" ? "server" : "both";
  metadata.source = "filename";
  return metadata;
}

std::string ModManager::normalize_file_name(const std::string& name) {
  if (name.empty()) {
    throw_error(kErrInvalidArgument, "mod file name is required");
  }
  if (name.find('\0') != std::string::npos ||
      name.find('/') != std::string::npos ||
      name.find('\\') != std::string::npos || name == "." || name == "..") {
    throw_error(kErrInvalidArgument, "invalid mod file name: " + name);
  }
  return name;
}

ModManager::ModManager(InstanceRegistry& registry, Management& management,
                       DownloadManager& downloader, Logger& logger,
                       EventBus& bus)
    : registry_(registry),
      management_(management),
      downloader_(downloader),
      logger_(logger),
      bus_(bus) {}

ModEntry ModManager::describe(const std::string& instance_id,
                              const Located& located) {
  (void)instance_id;
  ModEntry entry;
  entry.file_name = located.file_name;
  entry.kind = located.kind;
  entry.enabled = located.enabled;
  entry.path = located.kind + "s/" + located.file_name;
  const fs::path path = fs::path(located.directory) / located.file_name;
  std::error_code ec;
  entry.size = static_cast<int64_t>(fs::file_size(path, ec));
  if (ec) entry.size = 0;
  entry.mtime = mtime_ms(path);
  try {
    entry.sha256 = sha256_file(path.string());
  } catch (const std::exception&) {
    entry.sha256.clear();
  }
  entry.metadata = inspect(path.string(), located.kind);
  if (entry.metadata.name.empty()) {
    entry.metadata.name = file_stem(located.file_name);
  }
  if (entry.metadata.mod_id.empty()) entry.metadata.mod_id = entry.metadata.name;
  return entry;
}

json::Value ModManager::list(const std::string& instance_id) {
  const Instance instance = registry_.require(instance_id);
  json::Value entries = json::Value::array();
  for (const std::string kind : {"mod", "plugin"}) {
    const fs::path directory =
        fs::path(instance.root_dir) / (kind == "mod" ? "mods" : "plugins");
    std::error_code ec;
    const auto directory_status = fs::symlink_status(directory, ec);
    if (ec || fs::is_symlink(directory_status) ||
        !fs::is_directory(directory_status)) {
      continue;
    }
    for (const auto& item : fs::directory_iterator(directory, ec)) {
      if (ec) break;
      const auto status = item.symlink_status(ec);
      if (ec || fs::is_symlink(status) || !fs::is_regular_file(status)) continue;
      const std::string name = item.path().filename().string();
      const bool enabled = ends_with_icase(name, ".jar");
      if (!enabled && !ends_with_icase(name, ".jar.disabled")) continue;
      Located located;
      located.directory = directory.string();
      located.kind = kind;
      located.file_name = name;
      located.enabled = enabled;
      entries.push_back(describe(instance_id, located).to_json());
    }
  }
  return entries;
}

std::optional<ModManager::Located> ModManager::locate(
    const std::string& instance_id, const std::string& file_name,
    const Instance& instance) {
  const std::string normalized = normalize_file_name(file_name);
  for (const std::string kind : {"mod", "plugin"}) {
    const fs::path directory =
        fs::path(instance.root_dir) / (kind == "mod" ? "mods" : "plugins");
    const fs::path path = directory / normalized;
    std::error_code ec;
    const auto directory_status = fs::symlink_status(directory, ec);
    if (ec || fs::is_symlink(directory_status) ||
        !fs::is_directory(directory_status)) {
      continue;
    }
    if (!fs::is_regular_file(path, ec) || ec) continue;
    if (fs::is_symlink(fs::symlink_status(path, ec)) || ec) continue;
    Located located;
    located.directory = directory.string();
    located.kind = kind;
    located.file_name = normalized;
    located.enabled = ends_with_icase(normalized, ".jar");
    return located;
  }
  (void)instance_id;
  return std::nullopt;
}

json::Value ModManager::install(const std::string& instance_id,
                                const json::Value& spec,
                                const DownloadProgressFn& progress,
                                const DownloadCancelFn& canceled) {
  if (!spec.is_object()) {
    throw_error(kErrInvalidArgument, "mod install spec must be an object");
  }
  const Instance instance = registry_.require(instance_id);
  std::string kind = spec.get_string("kind", "mod");
  if (kind == "auto" || kind.empty()) kind = "mod";
  if (kind != "mod" && kind != "plugin") {
    throw_error(kErrInvalidArgument, "mod kind must be 'mod' or 'plugin'");
  }
  const std::string url = spec.get_string("url");
  if (url.empty()) {
    throw_error(kErrInvalidArgument, "mod install requires url");
  }
  std::string file_name = spec.get_string("filename");
  if (file_name.empty()) file_name = basename_of_url(url);
  file_name = normalize_file_name(file_name);
  if (!ends_with_icase(file_name, ".jar")) {
    throw_error(kErrInvalidArgument,
                "mod file name must end with .jar: " + file_name);
  }

  management_.authorize("mod.install", instance_id, kind + " " + file_name);

  const fs::path directory =
      fs::path(instance.root_dir) / (kind == "mod" ? "mods" : "plugins");
  std::error_code ec;
  fs::create_directories(directory, ec);
  if (ec) {
    throw Error(kErrStorage,
                "failed to create mod directory: " + ec.message());
  }
  const auto directory_status = fs::symlink_status(directory, ec);
  if (ec || fs::is_symlink(directory_status)) {
    throw Error(kErrConflict,
                "mod directory may not be a symlink: " + directory.string());
  }
  const fs::path destination = PathGuard::resolve(
      instance.root_dir, (kind == "mod" ? "mods/" : "plugins/") + file_name,
      false);
  if (fs::exists(destination, ec) && !spec.get_bool("overwrite", false)) {
    throw_error(kErrConflict, "mod already exists: " + file_name);
  }
  if (fs::is_symlink(fs::symlink_status(destination, ec)) && !ec) {
    throw_error(kErrInvalidArgument, "refusing to overwrite a symlink");
  }

  DownloadSpec download;
  download.url = url;
  download.dest_path = destination.string();
  download.sha256 = spec.get_string("sha256", spec.get_string("checksum"));
  download.expected_size = spec.get_int("size", 0);
  const std::string path = downloader_.download(download, progress, canceled);

  // 新安装的启用 jar 会取代同名的 disabled 文件，避免重复加载。
  const fs::path disabled = destination.string() + ".disabled";
  if (fs::exists(disabled, ec) && !ec) fs::remove(disabled, ec);

  Located located;
  located.directory = directory.string();
  located.kind = kind;
  located.file_name = file_name;
  located.enabled = true;
  ModEntry entry = describe(instance_id, located);
  entry.path = (kind == "mod" ? "mods/" : "plugins/") + file_name;
  (void)path;

  Event event;
  event.type = "mod.installed";
  event.instance_id = instance_id;
  event.level = "info";
  event.payload = json::Value::object();
  event.payload.set("file_name", json::Value(file_name));
  event.payload.set("kind", json::Value(kind));
  event.payload.set("sha256", json::Value(entry.sha256));
  bus_.publish(std::move(event));

  logger_.log(LogLevel::Info, "mod", "mod installed", [&] {
    json::Value fields = json::Value::object();
    fields.set("instance_id", json::Value(instance_id));
    fields.set("file_name", json::Value(file_name));
    fields.set("kind", json::Value(kind));
    return fields;
  }());
  return entry.to_json();
}

json::Value ModManager::toggle(const std::string& instance_id,
                               const std::string& file_name, bool enabled) {
  const Instance instance = registry_.require(instance_id);
  const auto located = locate(instance_id, file_name, instance);
  if (!located.has_value()) {
    throw_error(kErrNotFound, "mod not found: " + file_name);
  }
  if (located->enabled == enabled) {
    return describe(instance_id, *located).to_json();
  }
  management_.authorize("mod.toggle", instance_id, file_name);

  const fs::path source =
      fs::path(located->directory) / located->file_name;
  std::string target_name = located->file_name;
  if (enabled) {
    target_name.resize(target_name.size() - 9);  // 去掉 .disabled
  } else {
    target_name += ".disabled";
  }
  const fs::path target = fs::path(located->directory) / target_name;
  std::error_code ec;
  if (fs::exists(target, ec) && !ec) {
    throw_error(kErrConflict, "target mod already exists: " + target_name);
  }
  fs::rename(source, target, ec);
  if (ec) {
    throw Error(kErrStorage, "failed to rename mod: " + ec.message());
  }

  Located updated;
  updated.directory = located->directory;
  updated.kind = located->kind;
  updated.file_name = target_name;
  updated.enabled = enabled;

  Event event;
  event.type = enabled ? "mod.enabled" : "mod.disabled";
  event.instance_id = instance_id;
  event.level = "info";
  event.payload = json::Value::object();
  event.payload.set("file_name", json::Value(target_name));
  bus_.publish(std::move(event));
  return describe(instance_id, updated).to_json();
}

void ModManager::remove(const std::string& instance_id,
                        const std::string& file_name) {
  const Instance instance = registry_.require(instance_id);
  const auto located = locate(instance_id, file_name, instance);
  if (!located.has_value()) {
    throw_error(kErrNotFound, "mod not found: " + file_name);
  }
  management_.authorize("mod.delete", instance_id, file_name);
  std::error_code ec;
  if (!fs::remove(fs::path(located->directory) / located->file_name, ec) ||
      ec) {
    throw Error(kErrStorage,
                "failed to delete mod: " + (ec ? ec.message() : "unknown"));
  }
  Event event;
  event.type = "mod.deleted";
  event.instance_id = instance_id;
  event.level = "info";
  event.payload = json::Value::object();
  event.payload.set("file_name", json::Value(file_name));
  event.payload.set("kind", json::Value(located->kind));
  bus_.publish(std::move(event));
}

}  // namespace hmcsm
