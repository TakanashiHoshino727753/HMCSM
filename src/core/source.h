#pragma once

#include <cstdint>
#include <string>

#include "core/http.h"
#include "core/json.h"

namespace hmcsm {

struct SourceQuery {
  std::string source;              // paper / adoptium
  std::string mc_version;          // paper：Minecraft 版本，空表示最新
  std::string build;               // paper：指定构建，空或 latest 表示最新
  int java_major = 21;             // adoptium：Java 大版本
  std::string os = "linux";        // adoptium：linux / windows / mac
  std::string arch = "x64";        // adoptium：x64 / aarch64
};

struct ResolvedSource {
  std::string source;
  std::string version;
  std::string build;
  std::string file_name;
  std::string url;
  std::string sha256;
  int64_t size = 0;

  json::Value to_json() const;
};

// 下载源适配器：M1 先覆盖 PaperMC 与 Adoptium（Java 运行时）。
class SourceRegistry {
 public:
  explicit SourceRegistry(HttpClient& http) : http_(http) {}

  ResolvedSource resolve(const SourceQuery& query);

  // 纯解析函数，便于离线单元测试。
  static ResolvedSource parse_paper_builds(const std::string& json,
                                           const std::string& mc_version,
                                           const std::string& requested_build);
  static ResolvedSource parse_paper_project(const std::string& json);
  static ResolvedSource parse_adoptium_assets(const std::string& json,
                                              int java_major);

 private:
  HttpClient& http_;
};

}  // namespace hmcsm
