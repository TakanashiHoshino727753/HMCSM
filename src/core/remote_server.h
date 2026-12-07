#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/json.h"
#include "core/ws_transport.h"

typedef struct ssl_ctx_st SSL_CTX;

namespace hmcsm {

class Kernel;
struct Event;

struct RemoteOptions {
  std::string data_dir;
  std::string listen = "127.0.0.1:8765";
  std::string token;
  std::string webui_dir;
  bool serve_static = true;
  bool tls = false;
  std::string cert_path;
  std::string key_path;
};

// M2：本机 / 受信网络的远程 API。同一端口同时提供 HTTPS JSON API 与 WSS：
// - HTTPS：沿用 M2 切片的 REST 端点；
// - WSS：GET /api/v1/ws 升级后，文本帧为 JSON 请求 {id,method,path,body}，
//   回复 {id,status,body}，并主动推送事件 {type:"event",event:{...}}。
// 鉴权：Bearer API Token 或配对后的设备令牌（X-API-Token / ?token=）。
class RemoteServer {
 public:
  RemoteServer(Kernel& kernel, RemoteOptions options);
  ~RemoteServer();

  RemoteServer(const RemoteServer&) = delete;
  RemoteServer& operator=(const RemoteServer&) = delete;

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
  struct WsClient {
    std::shared_ptr<Channel> channel;
    std::mutex outbox_mu;
    std::deque<std::string> outbox;
  };

  void accept_loop();
  std::shared_ptr<Channel> make_channel(int fd);
  void serve_connection(std::shared_ptr<Channel> ch);
  void serve_websocket(std::shared_ptr<Channel> ch, const Request& request);
  void broadcast_event(const Event& event);
  Response dispatch(const Request& request);
  Response handle_api(const Request& request,
                      const std::vector<std::string>& segments);
  Response handle_static(const std::string& path);
  bool authorized(const Request& request);
  std::string resolve_token();
  void track(int fd);
  void untrack(int fd);

  Kernel& kernel_;
  RemoteOptions options_;
  std::string token_;
  std::shared_ptr<SSL_CTX> ssl_ctx_;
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
  uint64_t event_sub_ = 0;
  std::mutex ws_clients_mu_;
  std::unordered_map<uint64_t, std::shared_ptr<WsClient>> ws_clients_;
  std::atomic<uint64_t> ws_next_id_{1};
};

}  // namespace hmcsm
