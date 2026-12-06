#include "core/download.h"

#include <chrono>
#include <filesystem>
#include <system_error>
#include <thread>

#include "core/common.h"
#include "core/crypto.h"

namespace hmcsm {
namespace fs = std::filesystem;

DownloadManager::DownloadManager(std::string cache_dir, HttpClient& http,
                                 Logger& logger, EventBus& bus)
    : cache_dir_(std::move(cache_dir)),
      http_(http),
      logger_(logger),
      bus_(bus) {
  std::error_code ec;
  fs::create_directories(cache_dir_, ec);
}

std::string DownloadManager::cache_path_for(const std::string& sha256) const {
  return (fs::path(cache_dir_) / sha256).string();
}

bool DownloadManager::cancellation_requested(
    const DownloadCancelFn& canceled) const {
  return canceled && canceled();
}

void DownloadManager::sleep_interruptible(
    int total_ms, const DownloadCancelFn& canceled) const {
  const int step = 100;
  for (int slept = 0; slept < total_ms; slept += step) {
    if (cancellation_requested(canceled)) throw Canceled();
    std::this_thread::sleep_for(std::chrono::milliseconds(step));
  }
}

void DownloadManager::store_cache(const std::string& source,
                                  const std::string& sha256) {
  try {
    const fs::path target(cache_path_for(sha256));
    const fs::path temp = target.string() + ".tmp";
    std::error_code ec;
    fs::copy_file(source, temp, fs::copy_options::overwrite_existing, ec);
    if (ec) return;
    fs::rename(temp, target, ec);
    if (ec) {
      fs::remove(temp, ec);
    }
  } catch (const std::exception& error) {
    logger_.log(LogLevel::Warn, "download", "failed to update cache", [&] {
      json::Value fields = json::Value::object();
      fields.set("sha256", json::Value(sha256));
      fields.set("error", json::Value(error.what()));
      return fields;
    }());
  }
}

std::string DownloadManager::download(const DownloadSpec& spec,
                                      const DownloadProgressFn& on_progress,
                                      const DownloadCancelFn& canceled) {
  if (spec.url.empty()) {
    throw_error(kErrInvalidArgument, "download url is required");
  }
  if (spec.dest_path.empty()) {
    throw_error(kErrInvalidArgument, "download destination is required");
  }
  const fs::path dest(spec.dest_path);
  std::error_code ec;
  if (dest.has_parent_path()) {
    fs::create_directories(dest.parent_path(), ec);
    if (ec) {
      throw Error(kErrStorage, "failed to create download directory: " +
                                   ec.message());
    }
  }

  // 缓存命中：校验后直接复制，避免重复下载。
  if (!spec.sha256.empty()) {
    const fs::path cached(cache_path_for(spec.sha256));
    if (fs::exists(cached, ec) && !ec) {
      try {
        if (sha256_file(cached.string()) == spec.sha256) {
          const fs::path temp = dest.string() + ".cache-tmp";
          fs::copy_file(cached, temp, fs::copy_options::overwrite_existing, ec);
          if (!ec) {
            fs::rename(temp, dest, ec);
          }
          if (ec) {
            fs::remove(temp, ec);
            ec.clear();
          } else {
            const auto size = fs::file_size(dest, ec);
            if (on_progress) {
              on_progress(static_cast<int64_t>(ec ? 0 : size),
                          static_cast<int64_t>(ec ? 0 : size));
            }
            logger_.log(LogLevel::Info, "download", "cache hit", [&] {
              json::Value fields = json::Value::object();
              fields.set("url", json::Value(spec.url));
              fields.set("dest", json::Value(spec.dest_path));
              return fields;
            }());
            return dest.string();
          }
        }
      } catch (const std::exception&) {
        // 缓存损坏时继续走网络下载。
      }
    }
  }

  const std::string part = spec.dest_path + ".part";
  std::string last_error;
  for (int attempt = 1; attempt <= 3; ++attempt) {
    if (cancellation_requested(canceled)) throw Canceled();
    fs::remove(part, ec);
    try {
      http_.download(
          spec.url, part,
          [&](int64_t now, int64_t total) {
            if (cancellation_requested(canceled)) return false;
            if (on_progress) {
              on_progress(now, total > 0 ? total : spec.expected_size);
            }
            return true;
          },
          0);
    } catch (const Canceled&) {
      fs::remove(part, ec);
      throw;
    } catch (const std::exception& failure) {
      last_error = failure.what();
      fs::remove(part, ec);
      if (attempt < 3) {
        sleep_interruptible(400 * attempt, canceled);
        continue;
      }
      break;
    }

    if (!spec.sha256.empty()) {
      std::string actual;
      try {
        actual = sha256_file(part);
      } catch (const std::exception& failure) {
        last_error = failure.what();
        fs::remove(part, ec);
        break;
      }
      if (actual != spec.sha256) {
        last_error = "checksum mismatch: expected " + spec.sha256 + ", got " +
                     actual;
        fs::remove(part, ec);
        if (attempt < 3) {
          sleep_interruptible(200, canceled);
          continue;
        }
        break;
      }
    }

    fs::rename(part, dest, ec);
    if (ec) {
      fs::remove(part, ec);
      throw Error(kErrStorage, "failed to finalize download: " + ec.message());
    }

    if (!spec.sha256.empty()) store_cache(dest.string(), spec.sha256);

    const auto size = fs::file_size(dest, ec);
    Event event;
    event.type = "download.completed";
    event.level = "info";
    event.payload = json::Value::object();
    event.payload.set("url", json::Value(spec.url));
    event.payload.set("path", json::Value(dest.string()));
    event.payload.set("sha256", json::Value(spec.sha256));
    event.payload.set("bytes",
                      json::Value(static_cast<int64_t>(ec ? 0 : size)));
    bus_.publish(std::move(event));

    logger_.log(LogLevel::Info, "download", "download completed", [&] {
      json::Value fields = json::Value::object();
      fields.set("url", json::Value(spec.url));
      fields.set("path", json::Value(dest.string()));
      fields.set("bytes", json::Value(static_cast<int64_t>(ec ? 0 : size)));
      return fields;
    }());
    return dest.string();
  }

  throw Error(kErrNetwork, last_error.empty() ? "download failed" : last_error);
}

}  // namespace hmcsm
