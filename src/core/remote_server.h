#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "core/json.h"

namespace hmcsm {

class Kernel;

struct RemoteOptions {
  std::string data_dir;
  std::string listen = "127.0.0.1:8765";
  std::string token;
  std::string webui_dir;
  bool serve_static = true;
};

// M2 切片：面向本机 / 受信网络的 HTTP JSON 远程 API。
// 默认只监听 127.0.0.1，使用 Bearer Token 鉴权；WSS + TLS 1.3 + protobuf、
// 配对与 mTLS 仍属于后续 M2 工作。
class RemoteServer {
 public:
  RemoteServer(Kernel& kernel, RemoteOptions options);
  ~RemoteServer();

  RemoteServer(const RemoteServer&) = delete;
  RemoteServer& operator=(const RemoteServer&) = delete;

  // 绑定端口并启动接收线程；返回 {listen, port, token, webui}。
  json::Value start();
  void stop();
  bool running() const { return running_.load(); }
  json::Value status() const;

 private:
  struct Request {
    std::string method;
    std::string path;
    std::string query;
    std::map<std::string, std::string> headers;
    std::string body;
  };
  struct Response {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
  };

  void accept_loop();
  void serve_connection(int fd);
  Response dispatch(const Request& request);
  Response handle_api(const Request& request,
                      const std::vector<std::string>& segments);
  Response handle_static(const std::string& path);
  bool authorized(const Request& request) const;
  std::string resolve_token();
  void track(int fd);
  void untrack(int fd);

  Kernel& kernel_;
  RemoteOptions options_;
  std::string token_;
  int listen_fd_ = -1;
  int port_ = 0;
  std::string bound_listen_;
  std::atomic<bool> running_{false};
  std::atomic<bool> stopping_{false};
  std::thread accept_thread_;
  std::mutex workers_mu_;
  std::condition_variable workers_cv_;
  std::mutex fds_mu_;
  std::unordered_set<int> connection_fds_;
  std::atomic<int> active_{0};
};

}  // namespace hmcsm
