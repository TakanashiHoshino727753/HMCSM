#include "core/ws_transport.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>

namespace hmcsm {
namespace {

std::string base64_encode(const std::string& in) {
  static const char* table =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  for (size_t i = 0; i < in.size(); i += 3) {
    uint32_t triple = static_cast<uint32_t>(static_cast<unsigned char>(in[i]))
                      << 16;
    if (i + 1 < in.size())
      triple |= static_cast<uint32_t>(static_cast<unsigned char>(in[i + 1]))
                << 8;
    if (i + 2 < in.size())
      triple |= static_cast<uint32_t>(static_cast<unsigned char>(in[i + 2]));
    out.push_back(table[(triple >> 18) & 0x3f]);
    out.push_back(table[(triple >> 12) & 0x3f]);
    out.push_back(i + 1 < in.size() ? table[(triple >> 6) & 0x3f] : '=');
    out.push_back(i + 2 < in.size() ? table[triple & 0x3f] : '=');
  }
  return out;
}

std::string sha1_bytes(const std::string& in) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr);
  EVP_DigestUpdate(ctx, in.data(), in.size());
  EVP_DigestFinal_ex(ctx, digest, &digest_len);
  EVP_MD_CTX_free(ctx);
  return std::string(reinterpret_cast<char*>(digest), digest_len);
}

bool header_contains_token(const std::string& header, const std::string& token) {
  size_t pos = 0;
  while (pos <= header.size()) {
    const auto comma = header.find(',', pos);
    std::string part = header.substr(pos, comma == std::string::npos
                                              ? std::string::npos
                                              : comma - pos);
    while (!part.empty() && (part.front() == ' ' || part.front() == '\t'))
      part.erase(part.begin());
    while (!part.empty() && (part.back() == ' ' || part.back() == '\t'))
      part.pop_back();
    std::string lower;
    lower.reserve(part.size());
    for (char ch : part) lower.push_back(static_cast<char>(std::tolower(ch)));
    if (lower == token) return true;
    if (comma == std::string::npos) break;
    pos = comma + 1;
  }
  return false;
}

}  // namespace

Channel::Channel(int fd, std::shared_ptr<SSL_CTX> ctx)
    : fd_(fd), ctx_(std::move(ctx)) {
  if (ctx_) {
    ssl_ = SSL_new(ctx_.get());
    if (ssl_ != nullptr) {
      SSL_set_fd(ssl_, fd_);
      if (SSL_accept(ssl_) == 1) tls_ok_ = true;
    }
  } else {
    tls_ok_ = true;
  }
}

Channel::~Channel() { close(); }

ssize_t Channel::read(void* buf, size_t n) {
  if (ssl_ != nullptr) {
    const int r = SSL_read(ssl_, buf, static_cast<int>(n));
    if (r > 0) return r;
    const int err = SSL_get_error(ssl_, r);
    if (err == SSL_ERROR_ZERO_RETURN) return 0;
    return -1;
  }
  for (;;) {
    const ssize_t r = ::recv(fd_, buf, n, 0);
    if (r < 0 && errno == EINTR) continue;
    return r;
  }
}

bool Channel::write_all(const std::string& data) {
  size_t sent = 0;
  while (sent < data.size()) {
    ssize_t written;
    if (ssl_ != nullptr) {
      written = SSL_write(ssl_, data.data() + sent,
                          static_cast<int>(data.size() - sent));
    } else {
      written = ::send(fd_, data.data() + sent, data.size() - sent,
                       MSG_NOSIGNAL);
    }
    if (written <= 0) {
      if (ssl_ == nullptr && errno == EINTR) continue;
      return false;
    }
    sent += static_cast<size_t>(written);
  }
  return true;
}

void Channel::close() {
  if (ssl_ != nullptr) {
    SSL_shutdown(ssl_);
    SSL_free(ssl_);
    ssl_ = nullptr;
  }
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

bool read_exact(Channel& ch, void* buf, size_t size) {
  size_t got = 0;
  char* ptr = static_cast<char*>(buf);
  while (got < size) {
    const ssize_t n = ch.read(ptr + got, size - got);
    if (n <= 0) return false;
    got += static_cast<size_t>(n);
  }
  return true;
}

bool ws_is_upgrade(const std::map<std::string, std::string>& headers) {
  auto connection = headers.find("connection");
  auto upgrade = headers.find("upgrade");
  if (connection == headers.end() || upgrade == headers.end()) return false;
  if (!header_contains_token(connection->second, "upgrade")) return false;
  std::string lower;
  lower.reserve(upgrade->second.size());
  for (char ch : upgrade->second) lower.push_back(static_cast<char>(std::tolower(ch)));
  return lower == "websocket";
}

std::string ws_compute_accept(const std::string& key) {
  static const char* kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  return base64_encode(sha1_bytes(key + kGuid));
}

std::string ws_handshake_response(const std::string& key) {
  return "HTTP/1.1 101 Switching Protocols\r\n"
         "Upgrade: websocket\r\n"
         "Connection: Upgrade\r\n"
         "Sec-WebSocket-Accept: " +
         ws_compute_accept(key) + "\r\n\r\n";
}

std::string ws_build_frame(int opcode, const std::string& payload) {
  std::string out;
  out.push_back(static_cast<char>(0x80 | (opcode & 0x0f)));
  const uint64_t len = payload.size();
  if (len < 126) {
    out.push_back(static_cast<char>(len));
  } else if (len <= 0xffff) {
    out.push_back(static_cast<char>(126));
    out.push_back(static_cast<char>((len >> 8) & 0xff));
    out.push_back(static_cast<char>(len & 0xff));
  } else {
    out.push_back(static_cast<char>(127));
    for (int i = 7; i >= 0; --i) {
      out.push_back(static_cast<char>((len >> (8 * i)) & 0xff));
    }
  }
  out += payload;
  return out;
}

bool ws_read_frame(Channel& ch, WsFrame* out, size_t max_payload) {
  unsigned char head[2];
  if (!read_exact(ch, head, 2)) return false;
  const bool fin = (head[0] & 0x80) != 0;
  const int opcode = head[0] & 0x0f;
  const bool masked = (head[1] & 0x80) != 0;
  uint64_t len = head[1] & 0x7f;
  if (len == 126) {
    unsigned char ext[2];
    if (!read_exact(ch, ext, 2)) return false;
    len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
  } else if (len == 127) {
    unsigned char ext[8];
    if (!read_exact(ch, ext, 8)) return false;
    len = 0;
    for (int i = 0; i < 8; ++i) len = (len << 8) | ext[i];
  }
  unsigned char mask_key[4] = {0, 0, 0, 0};
  if (masked && !read_exact(ch, mask_key, 4)) return false;
  if (len > max_payload) return false;
  std::string payload;
  if (len > 0) {
    payload.resize(static_cast<size_t>(len));
    if (!read_exact(ch, payload.data(), static_cast<size_t>(len))) return false;
    if (masked) {
      for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<char>(payload[i] ^ mask_key[i % 4]);
      }
    }
  }
  out->opcode = opcode;
  out->payload = std::move(payload);
  out->fin = fin;
  return true;
}

}  // namespace hmcsm
