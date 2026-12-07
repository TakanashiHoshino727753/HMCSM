#pragma once

#include <memory>
#include <string>

typedef struct ssl_ctx_st SSL_CTX;

namespace hmcsm {

// M2：TLS 证书与 SSL 上下文管理。
// 默认在 <data_dir>/certs/ 下生成自签 ECDSA 证书，权限 0600；
// 也支持导入用户证书与轮换（原子替换）。
struct TlsCertPaths {
  std::string cert;
  std::string key;
};

class TlsManager {
 public:
  explicit TlsManager(std::string data_dir);

  // 确保证书存在；缺失时生成自签证书。返回证书/私钥路径。
  TlsCertPaths ensure(const std::string& common_name = "hmcsm");
  // 写入用户提供的 PEM 证书与私钥（原子替换）。
  TlsCertPaths import_pem(const std::string& cert_pem,
                          const std::string& key_pem);
  // 生成一对新证书并原子替换旧证书。
  TlsCertPaths rotate(const std::string& common_name = "hmcsm");

  // 证书 DER 的 SHA-256 十六进制指纹（用于展示 / 证书钉扎）。
  static std::string fingerprint(const std::string& cert_path);
  // 基于证书/私钥构造服务端 SSL_CTX（TLS 1.2+）。失败抛 Error。
  static std::shared_ptr<SSL_CTX> make_server_ctx(const TlsCertPaths& paths);

 private:
  TlsCertPaths paths() const;
  std::string data_dir_;
};

// 生成自签 ECDSA P-256 证书与私钥（PEM）。暴露给测试与轮换复用。
void generate_self_signed_pem(const std::string& common_name, int days_valid,
                              std::string* cert_pem, std::string* key_pem);

}  // namespace hmcsm
