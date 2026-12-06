#include "core/crypto.h"

#include <openssl/evp.h>

#include <cstdio>
#include <memory>

#include "core/common.h"

namespace hmcsm {
namespace {

std::string to_hex(const unsigned char* data, unsigned int size) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2);
  for (unsigned int i = 0; i < size; ++i) {
    out.push_back(kHex[data[i] >> 4]);
    out.push_back(kHex[data[i] & 0x0f]);
  }
  return out;
}

struct MdCtxDeleter {
  void operator()(EVP_MD_CTX* ctx) const { EVP_MD_CTX_free(ctx); }
};

}  // namespace

std::string sha256_bytes(const std::string& data) {
  std::unique_ptr<EVP_MD_CTX, MdCtxDeleter> ctx(EVP_MD_CTX_new());
  if (!ctx) throw Error(kErrInternal, "failed to allocate digest context");
  if (EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1 ||
      EVP_DigestUpdate(ctx.get(), data.data(), data.size()) != 1) {
    throw Error(kErrInternal, "failed to compute sha256");
  }
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int size = 0;
  if (EVP_DigestFinal_ex(ctx.get(), digest, &size) != 1) {
    throw Error(kErrInternal, "failed to finalize sha256");
  }
  return to_hex(digest, size);
}

std::string sha256_file(const std::string& path) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    throw Error(kErrNotFound, "failed to open file for hashing: " + path);
  }
  std::unique_ptr<EVP_MD_CTX, MdCtxDeleter> ctx(EVP_MD_CTX_new());
  if (!ctx) {
    std::fclose(file);
    throw Error(kErrInternal, "failed to allocate digest context");
  }
  if (EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
    std::fclose(file);
    throw Error(kErrInternal, "failed to initialize sha256");
  }
  unsigned char buffer[64 * 1024];
  while (true) {
    const size_t read = std::fread(buffer, 1, sizeof(buffer), file);
    if (read > 0 &&
        EVP_DigestUpdate(ctx.get(), buffer, read) != 1) {
      std::fclose(file);
      throw Error(kErrInternal, "failed to update sha256");
    }
    if (read < sizeof(buffer)) {
      if (std::ferror(file) != 0) {
        std::fclose(file);
        throw Error(kErrStorage, "failed to read file for hashing: " + path);
      }
      break;
    }
  }
  std::fclose(file);
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int size = 0;
  if (EVP_DigestFinal_ex(ctx.get(), digest, &size) != 1) {
    throw Error(kErrInternal, "failed to finalize sha256");
  }
  return to_hex(digest, size);
}

}  // namespace hmcsm
