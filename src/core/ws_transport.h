#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;

namespace hmcsm {

// 在普通 socket 或 TLS 包裹的 socket 上提供统一的阻塞读写接口。
class Channel {
 public:
  // ctx 非空时对 fd 执行 TLS 服务端握手；握手失败后 tls_ok() 为 false。
  Channel(int fd, std::shared_ptr<SSL_CTX> ctx);
  ~Channel();

  Channel(const Channel&) = delete;
  Channel& operator=(const Channel&) = delete;

  bool tls() const { return ssl_ != nullptr; }
  bool tls_ok() const { return tls_ok_; }
  int fd() const { return fd_; }

  // 读取最多 n 字节；返回读到的字节数，0 表示对端关闭，-1 表示错误。
  ssize_t read(void* buf, size_t n);
  // 循环写入全部数据；失败返回 false。
  bool write_all(const std::string& data);
  void close();

 private:
  int fd_ = -1;
  SSL* ssl_ = nullptr;
  std::shared_ptr<SSL_CTX> ctx_;
  bool tls_ok_ = false;
};

// 恰好读满 size 字节；EOF/错误返回 false。
bool read_exact(Channel& ch, void* buf, size_t size);

// ---- WebSocket (RFC 6455) ----
bool ws_is_upgrade(const std::map<std::string, std::string>& headers);
std::string ws_compute_accept(const std::string& key);
std::string ws_handshake_response(const std::string& key);

// 构造一个完整的 WebSocket 帧（fin=1，服务端→客户端不掩码）。
// opcode: 0x1 text, 0x2 binary, 0x9 ping, 0xA pong, 0x8 close。
std::string ws_build_frame(int opcode, const std::string& payload);

struct WsFrame {
  int opcode = 0;
  std::string payload;
  bool fin = true;
};

// 读取一帧（自动处理掩码与扩展长度）。超过 max_payload 或协议错误返回 false。
bool ws_read_frame(Channel& ch, WsFrame* out, size_t max_payload = 16 * 1024 * 1024);

}  // namespace hmcsm
