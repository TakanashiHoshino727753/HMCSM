#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <openssl/ssl.h>

#include "core/common.h"
#include "core/json.h"
#include "core/kernel.h"
#include "core/ws_transport.h"
#include "test_framework.h"

namespace {

int tcp_connect(const std::string& host, int port) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct timeval tv {};
  tv.tv_sec = 4;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

// 客户端帧必须掩码（RFC 6455）。
std::string build_masked_frame(int opcode, const std::string& payload) {
  static const unsigned char kMask[4] = {0x12, 0x34, 0x56, 0x78};
  std::string out;
  out.push_back(static_cast<char>(0x80 | (opcode & 0x0f)));
  const uint64_t len = payload.size();
  if (len < 126) {
    out.push_back(static_cast<char>(0x80 | static_cast<unsigned char>(len)));
  } else if (len <= 0xffff) {
    out.push_back(static_cast<char>(0x80 | 126));
    out.push_back(static_cast<char>((len >> 8) & 0xff));
    out.push_back(static_cast<char>(len & 0xff));
  } else {
    out.push_back(static_cast<char>(0x80 | 127));
    for (int i = 7; i >= 0; --i) {
      out.push_back(static_cast<char>((len >> (8 * i)) & 0xff));
    }
  }
  out.append(reinterpret_cast<const char*>(kMask), 4);
  for (size_t i = 0; i < payload.size(); ++i) {
    out.push_back(static_cast<char>(payload[i] ^ kMask[i % 4]));
  }
  return out;
}

struct ClientConn {
  int fd = -1;
  SSL_CTX* ctx = nullptr;
  SSL* ssl = nullptr;
  std::string leftover_;  // 普通 socket 多读的字节（TLS 由 SSL 层缓冲）

  ~ClientConn() { close(); }

  void close() {
    if (ssl) {
      SSL_shutdown(ssl);
      SSL_free(ssl);
      ssl = nullptr;
    }
    if (ctx) {
      SSL_CTX_free(ctx);
      ctx = nullptr;
    }
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
  }

  bool write_all(const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
      ssize_t n;
      if (ssl) {
        n = SSL_write(ssl, data.data() + sent,
                      static_cast<int>(data.size() - sent));
      } else {
        n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
      }
      if (n <= 0) return false;
      sent += static_cast<size_t>(n);
    }
    return true;
  }

  bool read_exact(void* buf, size_t n) {
    size_t got = 0;
    char* ptr = static_cast<char*>(buf);
    while (got < n) {
      if (!leftover_.empty()) {
        const size_t take = std::min(leftover_.size(), n - got);
        std::memcpy(ptr + got, leftover_.data(), take);
        leftover_.erase(0, take);
        got += take;
        continue;
      }
      ssize_t r;
      if (ssl) {
        r = SSL_read(ssl, ptr + got, static_cast<int>(n - got));
      } else {
        r = ::recv(fd, ptr + got, n - got, 0);
      }
      if (r <= 0) return false;
      got += static_cast<size_t>(r);
    }
    return true;
  }

  std::string read_http_head() {
    std::string data;
    char buf[1024];
    while (data.find("\r\n\r\n") == std::string::npos) {
      ssize_t r;
      if (ssl) {
        r = SSL_read(ssl, buf, sizeof(buf));
      } else {
        r = ::recv(fd, buf, sizeof(buf), 0);
      }
      if (r <= 0) break;
      data.append(buf, static_cast<size_t>(r));
    }
    const auto end = data.find("\r\n\r\n");
    if (end != std::string::npos && !ssl) {
      // 普通 socket 一次 recv 可能把 HTTP 头和紧随其后的 WS 帧一起读入；
      // 把多余字节留给 read_exact 继续消费（TLS 由 SSL 层缓冲，无需处理）。
      leftover_ = data.substr(end + 4);
      data.resize(end + 4);
    }
    return data;
  }

  bool read_frame(hmcsm::WsFrame* out) {
    unsigned char head[2];
    if (!read_exact(head, 2)) return false;
    const bool masked = (head[1] & 0x80) != 0;
    uint64_t len = head[1] & 0x7f;
    if (len == 126) {
      unsigned char ext[2];
      if (!read_exact(ext, 2)) return false;
      len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
    } else if (len == 127) {
      unsigned char ext[8];
      if (!read_exact(ext, 8)) return false;
      len = 0;
      for (int i = 0; i < 8; ++i) len = (len << 8) | ext[i];
    }
    unsigned char mask[4] = {0, 0, 0, 0};
    if (masked && !read_exact(mask, 4)) return false;
    std::string payload;
    if (len > 0) {
      payload.resize(static_cast<size_t>(len));
      if (!read_exact(payload.data(), static_cast<size_t>(len))) return false;
      if (masked) {
        for (size_t i = 0; i < payload.size(); ++i) {
          payload[i] = static_cast<char>(payload[i] ^ mask[i % 4]);
        }
      }
    }
    out->opcode = head[0] & 0x0f;
    out->payload = std::move(payload);
    return true;
  }
};

bool upgrade(ClientConn& c, const std::string& token, const std::string& key) {
  const std::string req =
      "GET /api/v1/ws?token=" + token + " HTTP/1.1\r\n"
      "Host: localhost\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Key: " + key + "\r\n"
      "Sec-WebSocket-Version: 13\r\n\r\n";
  if (!c.write_all(req)) return false;
  const std::string head = c.read_http_head();
  return head.find("101") != std::string::npos &&
         head.find("Switching Protocols") != std::string::npos;
}

}  // namespace

TEST(ws_accept_key_rfc_example) {
  // RFC 6455 附录中的已知样例。
  CHECK_EQ(hmcsm::ws_compute_accept("dGhlIHNhbXBsZSBub25jZQ=="),
           std::string("s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));
}

TEST(ws_frame_roundtrip_over_socketpair) {
  int fds[2] = {-1, -1};
  CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);

  // 客户端掩码帧 → 服务端 ws_read_frame 解析。
  const std::string masked = build_masked_frame(0x1, "hello-world");
  ClientConn writer;
  writer.fd = fds[1];
  CHECK(writer.write_all(masked));

  hmcsm::Channel reader(fds[0], nullptr);
  hmcsm::WsFrame frame;
  CHECK(reader.tls_ok());
  CHECK(hmcsm::ws_read_frame(reader, &frame));
  CHECK_EQ(frame.opcode, 0x1);
  CHECK_EQ(frame.payload, std::string("hello-world"));

  // 服务端非掩码帧 → ws_build_frame 再读回。
  writer.close();
  int fds2[2] = {-1, -1};
  CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds2), 0);
  hmcsm::Channel server(fds2[0], nullptr);
  CHECK(server.write_all(hmcsm::ws_build_frame(0x1, "pong-data")));
  ClientConn plain;
  plain.fd = fds2[1];
  hmcsm::WsFrame back;
  CHECK(plain.read_frame(&back));
  CHECK_EQ(back.opcode, 0x1);
  CHECK_EQ(back.payload, std::string("pong-data"));
}

namespace {
void run_ws_session(bool use_tls) {
  const std::string dir = test::make_temp_dir("hmcsm-ws");
  hmcsm::Kernel kernel(dir);
  kernel.set_console_log_level(hmcsm::LogLevel::Warn);

  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("listen", hmcsm::json::Value("127.0.0.1:0"));
  spec.set("token", hmcsm::json::Value("ws-token"));
  spec.set("static", hmcsm::json::Value(false));
  spec.set("tls", hmcsm::json::Value(use_tls));
  const auto started = kernel.start_remote(spec);
  const int port = static_cast<int>(started.get_int("port"));
  CHECK(port > 0);
  CHECK_EQ(started.get_bool("tls"), use_tls);

  ClientConn client;
  client.fd = tcp_connect("127.0.0.1", port);
  CHECK(client.fd >= 0);
  if (use_tls) {
    client.ctx = SSL_CTX_new(TLS_client_method());
    CHECK(client.ctx != nullptr);
    SSL_CTX_set_verify(client.ctx, SSL_VERIFY_NONE, nullptr);
    client.ssl = SSL_new(client.ctx);
    CHECK(client.ssl != nullptr);
    SSL_set_fd(client.ssl, client.fd);
    CHECK_EQ(SSL_connect(client.ssl), 1);
  }
  CHECK(upgrade(client, "ws-token", "dGhlIHNhbXBsZSBub25jZQ=="));

  // 首帧应为 hello。
  hmcsm::WsFrame hello;
  CHECK(client.read_frame(&hello));
  CHECK_EQ(hello.opcode, 0x1);
  {
    const auto hello_json = hmcsm::json::Value::parse(hello.payload);
    CHECK_EQ(hello_json.get_string("type"), std::string("hello"));
    CHECK(!hello_json.get_string("version").empty());
  }

  // 通过 WSS 调用 /api/v1/health。
  hmcsm::json::Value health_msg = hmcsm::json::Value::object();
  health_msg.set("id", hmcsm::json::Value("1"));
  health_msg.set("method", hmcsm::json::Value("GET"));
  health_msg.set("path", hmcsm::json::Value("/api/v1/health"));
  health_msg.set("body", hmcsm::json::Value(""));
  CHECK(client.write_all(build_masked_frame(0x1, health_msg.dump())));

  int health_status = 0;
  bool got_event = false;
  for (int i = 0; i < 8 && (health_status == 0 || !got_event); ++i) {
    hmcsm::WsFrame frame;
    if (!client.read_frame(&frame)) break;
    if (frame.opcode != 0x1) continue;
    const auto msg = hmcsm::json::Value::parse(frame.payload);
    if (msg.get_string("type") == "event") {
      got_event = true;
      continue;
    }
    if (msg.contains("id") && msg.get_string("id") == "1") {
      health_status = static_cast<int>(msg.get_int("status"));
    }
  }
  CHECK_EQ(health_status, 200);

  // 触发一次事件：通过 WSS 创建实例，应收到 instance.created 事件推送。
  hmcsm::json::Value spec2 = hmcsm::json::Value::object();
  spec2.set("name", hmcsm::json::Value("wsinst"));
  spec2.set("root_dir", hmcsm::json::Value(dir + "/wsinst"));
  hmcsm::json::Value cmd = hmcsm::json::Value::array();
  cmd.push_back(hmcsm::json::Value("/bin/sh"));
  cmd.push_back(hmcsm::json::Value("-c"));
  cmd.push_back(hmcsm::json::Value("sleep 30"));
  spec2.set("command", std::move(cmd));

  hmcsm::json::Value create_msg = hmcsm::json::Value::object();
  create_msg.set("id", hmcsm::json::Value("2"));
  create_msg.set("method", hmcsm::json::Value("POST"));
  create_msg.set("path", hmcsm::json::Value("/api/v1/instances"));
  create_msg.set("body", hmcsm::json::Value(spec2.dump()));
  CHECK(client.write_all(build_masked_frame(0x1, create_msg.dump())));

  bool create_ok = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (std::chrono::steady_clock::now() < deadline &&
         (!create_ok || !got_event)) {
    hmcsm::WsFrame frame;
    if (!client.read_frame(&frame)) break;
    if (frame.opcode != 0x1) continue;
    const auto msg = hmcsm::json::Value::parse(frame.payload);
    if (msg.get_string("type") == "event") {
      got_event = true;
      continue;
    }
    if (msg.contains("id") && msg.get_string("id") == "2") {
      create_ok = (msg.get_int("status") == 201);
    }
  }
  CHECK(create_ok);
  CHECK(got_event);

  client.close();
  kernel.stop_remote();
  test::remove_tree(dir);
}
}  // namespace

TEST(remote_ws_plain_request_reply_and_events) { run_ws_session(false); }

TEST(remote_wss_tls_request_reply_and_events) { run_ws_session(true); }
