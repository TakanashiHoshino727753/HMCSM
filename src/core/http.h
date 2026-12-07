#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hmcsm {

struct HttpResponse {
  long status = 0;
  std::string body;
  std::string effective_url;
};

// 同步 HTTP 客户端（libcurl）：支持重定向、TLS、超时与下载进度/取消。
class HttpClient {
 public:
  HttpClient() = default;
  HttpClient(const HttpClient&) = delete;
  HttpClient& operator=(const HttpClient&) = delete;

  HttpResponse get(const std::string& url,
                   const std::vector<std::string>& headers = {},
                   int timeout_seconds = 30);

  // 通用 JSON / REST 请求；非 2xx 不抛错，由调用方检查 status。
  HttpResponse request(const std::string& method, const std::string& url,
                       const std::string& body = {},
                       const std::vector<std::string>& headers = {},
                       int timeout_seconds = 30);

  // 下载到指定文件（覆盖写）。进度回调返回 false 时中止并抛出 Canceled。
  void download(const std::string& url, const std::string& file_path,
                const std::function<bool(int64_t, int64_t)>& on_progress,
                int timeout_seconds = 0);
};

}  // namespace hmcsm
