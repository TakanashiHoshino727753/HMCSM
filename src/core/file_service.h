#pragma once

#include <filesystem>
#include <string>

#include "core/instance_registry.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/management.h"

namespace hmcsm {

// 路径守卫：把用户提供的相对路径解析到实例根目录内，拒绝 ..、绝对路径与符号链接逃逸。
class PathGuard {
 public:
  static std::filesystem::path resolve(const std::string& root,
                                       const std::string& relative,
                                       bool must_exist = false);
};

// 文件服务：受 Path Guard 约束的浏览、读取、写入与删除。
class FileService {
 public:
  FileService(InstanceRegistry& registry, Management& management,
              Logger& logger);

  json::Value list(const std::string& instance_id,
                   const std::string& relative_path);
  std::string read(const std::string& instance_id,
                   const std::string& relative_path);
  void write(const std::string& instance_id, const std::string& relative_path,
             const std::string& content);
  void remove(const std::string& instance_id,
              const std::string& relative_path);

  static constexpr int64_t kMaxReadBytes = 16 * 1024 * 1024;

 private:
  InstanceRegistry& registry_;
  Management& management_;
  Logger& logger_;
};

}  // namespace hmcsm
