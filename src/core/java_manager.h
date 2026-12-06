#pragma once

#include <functional>
#include <string>

#include "core/download.h"
#include "core/event_bus.h"
#include "core/json.h"
#include "core/logging.h"
#include "core/source.h"
#include "core/storage.h"

namespace hmcsm {

struct JavaInstallSpec {
  int major = 21;
  std::string os = "linux";
  std::string arch = "x64";
  std::string vendor = "eclipse";
};

using JavaInstallProgress = std::function<void(double, const std::string&)>;

// Java 运行时管理：Adoptium 解析、下载、tar.gz 安全解压、探测与持久化。
class JavaManager {
 public:
  JavaManager(std::string data_dir, Storage& storage, SourceRegistry& sources,
              DownloadManager& downloader, Logger& logger, EventBus& bus);

  json::Value install(const JavaInstallSpec& spec,
                      const JavaInstallProgress& progress,
                      const DownloadCancelFn& canceled);
  json::Value list();
  // 优先精确匹配大版本，其次选择不小于要求的最小已安装版本。
  std::optional<json::Value> find_for_major(int major);

  // 安全解压 tar.gz：拒绝绝对路径与 .. 逃逸；返回解压根目录内的 java home。
  static void extract_tar_gz(const std::string& archive,
                             const std::string& dest_dir);
  static std::string find_java_home(const std::string& root);

 private:
  std::string data_dir_;
  Storage& storage_;
  SourceRegistry& sources_;
  DownloadManager& downloader_;
  Logger& logger_;
  EventBus& bus_;
};

}  // namespace hmcsm
