#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <string>
#include <thread>

#include <openssl/ssl.h>

#include "core/common.h"
#include "core/tls_manager.h"
#include "core/ws_transport.h"
#include "test_framework.h"

namespace {
namespace fs = std::filesystem;

bool file_mode_is_0600(const std::string& path) {
  struct stat st {};
  if (stat(path.c_str(), &st) != 0) return false;
  return (st.st_mode & 0777) == 0600;
}
}  // namespace

TEST(tls_ensure_generates_cert_and_key) {
  const std::string dir = test::make_temp_dir("hmcsm-tls");
  hmcsm::TlsManager tls(dir);
  const auto paths = tls.ensure("hmcsm-test");
  CHECK(!paths.cert.empty());
  CHECK(!paths.key.empty());
  CHECK(fs::exists(paths.cert));
  CHECK(fs::exists(paths.key));
  CHECK(file_mode_is_0600(paths.cert));
  CHECK(file_mode_is_0600(paths.key));

  const std::string cert_pem = hmcsm::read_file_contents(paths.cert);
  CHECK(cert_pem.find("BEGIN CERTIFICATE") != std::string::npos);
  const std::string key_pem = hmcsm::read_file_contents(paths.key);
  CHECK(key_pem.find("BEGIN") != std::string::npos &&
        key_pem.find("PRIVATE KEY") != std::string::npos);

  // 幂等：再次 ensure 不应重新生成（文件仍存在）。
  const auto again = tls.ensure("hmcsm-test");
  CHECK_EQ(again.cert, paths.cert);
  CHECK_EQ(again.key, paths.key);

  const std::string fp = hmcsm::TlsManager::fingerprint(paths.cert);
  CHECK_EQ(fp.size(), static_cast<size_t>(64));
  for (char ch : fp) {
    CHECK((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'));
  }

  test::remove_tree(dir);
}

TEST(tls_generate_self_signed_pem_shape) {
  std::string cert, key;
  hmcsm::generate_self_signed_pem("hmcsm-unit", 1, &cert, &key);
  CHECK(cert.find("-----BEGIN CERTIFICATE-----") != std::string::npos);
  CHECK(key.find("PRIVATE KEY-----") != std::string::npos);
}

TEST(tls_make_server_ctx_succeeds) {
  const std::string dir = test::make_temp_dir("hmcsm-tls-ctx");
  hmcsm::TlsManager tls(dir);
  const auto paths = tls.ensure();
  auto ctx = hmcsm::TlsManager::make_server_ctx(paths);
  CHECK(ctx != nullptr);
  test::remove_tree(dir);
}

TEST(tls_handshake_roundtrip_over_socketpair) {
  int fds[2] = {-1, -1};
  CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);

  const std::string dir = test::make_temp_dir("hmcsm-tls-rt");
  hmcsm::TlsManager tls(dir);
  const auto paths = tls.ensure();
  auto srv_ctx = hmcsm::TlsManager::make_server_ctx(paths);
  CHECK(srv_ctx != nullptr);

  std::thread server([&] {
    hmcsm::Channel ch(fds[0], srv_ctx);
    if (!ch.tls_ok()) return;
    char buf[8] = {0};
    if (ch.read(buf, 5) != 5) return;
    if (std::string(buf, 5) != "hello") return;
    ch.write_all("world");
  });

  SSL_CTX* client_ctx = SSL_CTX_new(TLS_client_method());
  CHECK(client_ctx != nullptr);
  SSL_CTX_set_verify(client_ctx, SSL_VERIFY_NONE, nullptr);
  SSL* ssl = SSL_new(client_ctx);
  CHECK(ssl != nullptr);
  SSL_set_fd(ssl, fds[1]);
  CHECK_EQ(SSL_connect(ssl), 1);

  CHECK_EQ(SSL_write(ssl, "hello", 5), 5);
  char buf[8] = {0};
  int got = 0;
  while (got < 5) {
    const int n = SSL_read(ssl, buf + got, 5 - got);
    CHECK(n > 0);
    if (n <= 0) break;
    got += n;
  }
  CHECK_EQ(std::string(buf, 5), std::string("world"));

  SSL_shutdown(ssl);
  SSL_free(ssl);
  SSL_CTX_free(client_ctx);
  close(fds[1]);
  server.join();

  test::remove_tree(dir);
}
