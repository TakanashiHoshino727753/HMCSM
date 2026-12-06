#include "core/file_service.h"

#include <algorithm>
#include <chrono>
#include <system_error>

#include "core/common.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

std::string relative_string(const fs::path& root, const fs::path& path) {
  std::error_code ec;
  const auto relative = fs::relative(path, root, ec);
  if (ec) return path.filename().string();
  const std::string text = relative.generic_string();
  return text == "." ? std::string() : text;
}

}  // namespace

fs::path PathGuard::resolve(const std::string& root,
                            const std::string& relative, bool must_exist) {
  if (root.empty()) {
    throw_error(kErrInvalidArgument, "instance root is empty");
  }
  if (relative.find('\0') != std::string::npos) {
    throw_error(kErrInvalidArgument, "path contains NUL byte");
  }
  const fs::path rel(relative);
  if (rel.is_absolute()) {
    throw_error(kErrInvalidArgument, "absolute paths are not allowed");
  }
  for (const auto& part : rel) {
    if (part == "..") {
      throw_error(kErrInvalidArgument, "path traversal is not allowed");
    }
  }

  std::error_code ec;
  fs::path canonical_root = fs::weakly_canonical(root, ec);
  if (ec) canonical_root = fs::absolute(root, ec);
  if (ec) {
    throw Error(kErrStorage, "failed to resolve instance root: " + root);
  }

  const fs::path joined = rel.empty() ? canonical_root : canonical_root / rel;
  fs::path target = fs::weakly_canonical(joined, ec);
  if (ec) {
    // 目标可能尚不存在；退化为对父目录做规范化后再拼接文件名。
    target = fs::weakly_canonical(joined.parent_path(), ec);
    if (ec) {
      throw Error(kErrInvalidArgument, "invalid path: " + relative);
    }
    target /= joined.filename();
  }

  const std::string root_text = canonical_root.string();
  const std::string target_text = target.string();
  const fs::path relative_to_root = target.lexically_relative(canonical_root);
  bool inside = !relative_to_root.empty();
  for (const auto& part : relative_to_root) {
    if (part == "..") {
      inside = false;
      break;
    }
  }
  if (!inside && target_text != root_text) {
    throw_error(kErrInvalidArgument,
                "path escapes instance directory: " + relative);
  }
  if (must_exist && !fs::exists(target, ec)) {
    throw Error(kErrNotFound, "path not found: " + relative);
  }
  return target;
}

FileService::FileService(InstanceRegistry& registry, Management& management,
                         Logger& logger)
    : registry_(registry), management_(management), logger_(logger) {}

json::Value FileService::list(const std::string& instance_id,
                              const std::string& relative_path) {
  const Instance instance = registry_.require(instance_id);
  const fs::path root = fs::weakly_canonical(instance.root_dir);
  const fs::path target = PathGuard::resolve(instance.root_dir, relative_path, true);
  if (!fs::is_directory(target)) {
    throw_error(kErrInvalidArgument, "path is not a directory: " + relative_path);
  }

  json::Value entries = json::Value::array();
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(target, ec)) {
    if (ec) break;
    json::Value item = json::Value::object();
    const auto status = entry.symlink_status(ec);
    std::string type = "file";
    if (fs::is_symlink(status)) {
      type = "symlink";
    } else if (fs::is_directory(status)) {
      type = "directory";
    }
    item.set("name", json::Value(entry.path().filename().string()));
    item.set("path", json::Value(relative_string(root, entry.path())));
    item.set("type", json::Value(type));
    int64_t size = 0;
    if (type == "file") {
      size = static_cast<int64_t>(entry.file_size(ec));
      if (ec) size = 0;
    }
    item.set("size", json::Value(size));
    int64_t mtime = 0;
    const auto time = entry.last_write_time(ec);
    if (!ec) {
      const auto system_time = std::chrono::time_point_cast<
          std::chrono::milliseconds>(
          std::chrono::system_clock::now() +
          (time - fs::file_time_type::clock::now()));
      mtime = system_time.time_since_epoch().count();
    }
    item.set("mtime", json::Value(mtime));
    entries.push_back(std::move(item));
  }
  if (ec) {
    throw Error(kErrStorage, "failed to list directory: " + ec.message());
  }
  return entries;
}

std::string FileService::read(const std::string& instance_id,
                              const std::string& relative_path) {
  const Instance instance = registry_.require(instance_id);
  const fs::path target = PathGuard::resolve(instance.root_dir, relative_path, true);
  std::error_code ec;
  if (!fs::is_regular_file(target, ec)) {
    throw_error(kErrInvalidArgument, "path is not a regular file: " + relative_path);
  }
  const auto size = fs::file_size(target, ec);
  if (ec) {
    throw Error(kErrStorage, "failed to stat file: " + ec.message());
  }
  if (static_cast<int64_t>(size) > kMaxReadBytes) {
    throw_error(kErrInvalidArgument,
                "file is too large to read through the M1 API (limit 16 MiB)");
  }
  return read_file_contents(target.string());
}

void FileService::write(const std::string& instance_id,
                        const std::string& relative_path,
                        const std::string& content) {
  const Instance instance = registry_.require(instance_id);
  const fs::path target = PathGuard::resolve(instance.root_dir, relative_path, false);
  if (fs::is_directory(target)) {
    throw_error(kErrInvalidArgument, "cannot write to a directory");
  }
  management_.authorize("file.write", instance_id,
                        relative_path + " (" + std::to_string(content.size()) +
                            " bytes)");
  write_file_atomic(target.string(), content);
  logger_.log(LogLevel::Info, "file", "file written", [&] {
    json::Value fields = json::Value::object();
    fields.set("instance_id", json::Value(instance_id));
    fields.set("path", json::Value(relative_path));
    fields.set("bytes", json::Value(static_cast<int64_t>(content.size())));
    return fields;
  }());
}

void FileService::remove(const std::string& instance_id,
                         const std::string& relative_path) {
  const Instance instance = registry_.require(instance_id);
  const fs::path target = PathGuard::resolve(instance.root_dir, relative_path, true);
  std::error_code ec;
  if (fs::is_directory(target, ec)) {
    throw_error(kErrInvalidArgument,
                "refusing to remove a directory in M1; remove files individually");
  }
  management_.authorize("file.delete", instance_id, relative_path);
  if (!fs::remove(target, ec) || ec) {
    throw Error(kErrStorage,
                "failed to remove file: " + (ec ? ec.message() : "unknown"));
  }
  logger_.log(LogLevel::Info, "file", "file removed", [&] {
    json::Value fields = json::Value::object();
    fields.set("instance_id", json::Value(instance_id));
    fields.set("path", json::Value(relative_path));
    return fields;
  }());
}

}  // namespace hmcsm
