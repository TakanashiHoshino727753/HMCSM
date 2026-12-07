#include "core/tls_manager.h"

#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <sys/stat.h>

#include <cstring>
#include <filesystem>
#include <memory>

#include "core/common.h"
#include "core/crypto.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

std::string openssl_error() {
  unsigned long code = ERR_get_error();
  if (code == 0) return "unknown openssl error";
  char buf[256];
  ERR_error_string_n(code, buf, sizeof(buf));
  return std::string(buf);
}

std::string to_hex(const unsigned char* data, size_t len) {
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(hex[data[i] >> 4]);
    out.push_back(hex[data[i] & 0x0f]);
  }
  return out;
}

void restrict_perms(const std::string& path) {
  chmod(path.c_str(), S_IRUSR | S_IWUSR);
}

}  // namespace

void generate_self_signed_pem(const std::string& common_name, int days_valid,
                              std::string* cert_pem, std::string* key_pem) {
  EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
  if (pctx == nullptr) {
    throw_error(kErrInternal, "failed to alloc EC key ctx: " + openssl_error());
  }
  EVP_PKEY* pkey = nullptr;
  if (EVP_PKEY_keygen_init(pctx) <= 0 ||
      EVP_PKEY_CTX_set_ec_paramgen_curve_nid(pctx, NID_X9_62_prime256v1) <= 0 ||
      EVP_PKEY_keygen(pctx, &pkey) <= 0) {
    EVP_PKEY_CTX_free(pctx);
    throw_error(kErrInternal, "failed to generate EC key: " + openssl_error());
  }
  EVP_PKEY_CTX_free(pctx);

  X509* x509 = X509_new();
  if (x509 == nullptr) {
    EVP_PKEY_free(pkey);
    throw_error(kErrInternal, "failed to alloc X509: " + openssl_error());
  }
  X509_set_version(x509, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(x509),
                   static_cast<long>(now_ms() & 0x7fffffff));
  X509_gmtime_adj(X509_getm_notBefore(x509), 0);
  X509_gmtime_adj(X509_getm_notAfter(x509), days_valid * 86400);
  X509_set_pubkey(x509, pkey);
  X509_NAME* name = X509_get_subject_name(x509);
  X509_NAME_add_entry_by_txt(
      name, "CN", MBSTRING_ASC,
      reinterpret_cast<const unsigned char*>(
          common_name.empty() ? "hmcsm" : common_name.c_str()),
      -1, -1, 0);
  X509_set_issuer_name(x509, name);
  if (X509_sign(x509, pkey, EVP_sha256()) <= 0) {
    X509_free(x509);
    EVP_PKEY_free(pkey);
    throw_error(kErrInternal, "failed to sign cert: " + openssl_error());
  }

  auto read_bio = [](BIO* bio) -> std::string {
    BUF_MEM* mem = nullptr;
    BIO_get_mem_ptr(bio, &mem);
    if (mem == nullptr || mem->data == nullptr) return {};
    return std::string(mem->data, mem->length);
  };

  BIO* cert_bio = BIO_new(BIO_s_mem());
  PEM_write_bio_X509(cert_bio, x509);
  *cert_pem = read_bio(cert_bio);
  BIO_free(cert_bio);

  BIO* key_bio = BIO_new(BIO_s_mem());
  PEM_write_bio_PrivateKey(key_bio, pkey, nullptr, nullptr, 0, nullptr, nullptr);
  *key_pem = read_bio(key_bio);
  BIO_free(key_bio);

  X509_free(x509);
  EVP_PKEY_free(pkey);

  if (cert_pem->empty() || key_pem->empty()) {
    throw_error(kErrInternal, "failed to emit PEM certificate/key");
  }
}

TlsManager::TlsManager(std::string data_dir) : data_dir_(std::move(data_dir)) {}

TlsCertPaths TlsManager::paths() const {
  TlsCertPaths out;
  const fs::path dir = fs::path(data_dir_) / "certs";
  out.cert = (dir / "server.crt").string();
  out.key = (dir / "server.key").string();
  return out;
}

TlsCertPaths TlsManager::ensure(const std::string& common_name) {
  const TlsCertPaths target = paths();
  std::error_code ec;
  if (fs::exists(target.cert, ec) && fs::exists(target.key, ec) && !ec) {
    restrict_perms(target.cert);
    restrict_perms(target.key);
    return target;
  }
  return rotate(common_name);
}

TlsCertPaths TlsManager::import_pem(const std::string& cert_pem,
                                    const std::string& key_pem) {
  const TlsCertPaths target = paths();
  if (cert_pem.empty() || key_pem.empty()) {
    throw_error(kErrInvalidArgument, "cert and key PEM are required");
  }
  std::error_code ec;
  fs::create_directories(fs::path(target.cert).parent_path(), ec);
  write_file_atomic(target.cert, cert_pem);
  write_file_atomic(target.key, key_pem);
  restrict_perms(target.cert);
  restrict_perms(target.key);
  return target;
}

TlsCertPaths TlsManager::rotate(const std::string& common_name) {
  std::string cert_pem;
  std::string key_pem;
  generate_self_signed_pem(common_name, 3650, &cert_pem, &key_pem);
  return import_pem(cert_pem, key_pem);
}

std::string TlsManager::fingerprint(const std::string& cert_path) {
  BIO* bio = BIO_new_file(cert_path.c_str(), "r");
  if (bio == nullptr) {
    throw_error(kErrNotFound, "failed to open cert: " + cert_path);
  }
  X509* x509 = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);
  if (x509 == nullptr) {
    throw_error(kErrInternal, "failed to parse cert: " + openssl_error());
  }
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;
  const int rc = X509_digest(x509, EVP_sha256(), digest, &digest_len);
  X509_free(x509);
  if (rc != 1) {
    throw_error(kErrInternal, "failed to digest cert: " + openssl_error());
  }
  return to_hex(digest, digest_len);
}

std::shared_ptr<SSL_CTX> TlsManager::make_server_ctx(
    const TlsCertPaths& paths) {
  SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
  if (ctx == nullptr) {
    throw_error(kErrInternal, "failed to create SSL_CTX: " + openssl_error());
  }
  std::shared_ptr<SSL_CTX> guard(ctx, [](SSL_CTX* p) { SSL_CTX_free(p); });
  SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
  SSL_CTX_set_options(ctx, SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3 |
                                SSL_OP_NO_TLSv1 | SSL_OP_NO_TLSv1_1);
  if (SSL_CTX_use_certificate_chain_file(ctx, paths.cert.c_str()) != 1) {
    throw_error(kErrInternal,
                "failed to load cert chain: " + openssl_error());
  }
  if (SSL_CTX_use_PrivateKey_file(ctx, paths.key.c_str(),
                                  SSL_FILETYPE_PEM) != 1) {
    throw_error(kErrInternal, "failed to load private key: " + openssl_error());
  }
  if (SSL_CTX_check_private_key(ctx) != 1) {
    throw_error(kErrInternal, "private key does not match cert");
  }
  SSL_CTX_set_mode(ctx, SSL_MODE_AUTO_RETRY);
  return guard;
}

}  // namespace hmcsm
