#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/event_bus.h"
#include "core/http.h"
#include "core/logging.h"

namespace hmcsm {

struct DownloadSpec {
  std::string url;
  std::string dest_path;
  std::string sha256;
  int64_t expected_size = 0;
};

using DownloadProgressFn = std::function<void(int64_t downloaded, int64_t total)>;
using DownloadCancelFn = std::function<bool()>;

// 下载引擎：重定向、重试、进度、原子写入、SHA-256 校验与共享缓存。
class DownloadManager {
 public:
  DownloadManager(std::string cache_dir, HttpClient& http, Logger& logger,
                  EventBus& bus);

  // 返回最终写入的路径；取消时抛出 Canceled，其他失败抛出 Error。
  std::string download(const DownloadSpec& spec,
                       const DownloadProgressFn& on_progress,
                       const DownloadCancelFn& canceled);

  const std::string& cache_dir() const { return cache_dir_; }

 private:
  std::string cache_path_for(const std::string& sha256) const;
  void store_cache(const std::string& source, const std::string& sha256);
  bool cancellation_requested(const DownloadCancelFn& canceled) const;
  void sleep_interruptible(int total_ms, const DownloadCancelFn& canceled) const;

  std::string cache_dir_;
  HttpClient& http_;
  Logger& logger_;
  EventBus& bus_;
};

}  // namespace hmcsm
