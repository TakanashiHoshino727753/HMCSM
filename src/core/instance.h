#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/json.h"

namespace hmcsm {

// 实例 = 一个目录 + 一个服务端 jar + 运行时状态。
// 目录内部内容（世界 / Mod / 插件）不做强 schema，由后续模块动态发现。
struct Instance {
  std::string id;
  std::string name;
  std::string root_dir;
  std::string jar = "server.jar";
  std::string java_path = "java";
  std::vector<std::string> java_args;
  // 非空时优先于「java + java_args + -jar」的默认拼装，允许任意启动命令。
  std::vector<std::string> command;
  int memory_mb = 2048;
  int port = 0;  // 0 表示创建时自动分配
  std::vector<std::string> tags;
  bool autostart = false;

  std::string status = "created";
  int64_t created_at = 0;
  int64_t deleted_at = 0;

  // 运行时字段（持久化用于崩溃后识别与状态恢复）
  int64_t pid = 0;
  int last_exit_code = -1;
  int crash_count = 0;
  int64_t last_started_at = 0;

  json::Value to_json() const;
  // 从创建请求解析；不设置 id / 状态 / 持久化字段。
  static Instance from_create_spec(const json::Value& spec);
  // 构造实际启动命令：优先使用 command，否则使用 java 启动方式。
  std::vector<std::string> build_argv() const;
};

bool is_valid_status(const std::string& status);
bool is_valid_transition(const std::string& from, const std::string& to);

}  // namespace hmcsm
