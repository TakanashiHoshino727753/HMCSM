#include "core/common.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>

namespace hmcsm {

std::string generate_id(const std::string& prefix) {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  const uint64_t a = rng();
  const uint64_t b = rng();
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                static_cast<unsigned long long>(a),
                static_cast<unsigned long long>(b));
  return prefix + "_" + std::string(buf, 32);
}

std::vector<std::string> split_string(const std::string& input, char sep) {
  std::vector<std::string> out;
  std::string current;
  for (char ch : input) {
    if (ch == sep) {
      out.push_back(current);
      current.clear();
    } else {
      current.push_back(ch);
    }
  }
  out.push_back(current);
  return out;
}

std::string join_strings(const std::vector<std::string>& parts,
                         const std::string& sep) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i != 0) out += sep;
    out += parts[i];
  }
  return out;
}

void write_file_atomic(const std::string& path, const std::string& content) {
  const std::filesystem::path target(path);
  std::error_code ec;
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
      throw Error(kErrStorage, "failed to create directory " +
                                   target.parent_path().string() + ": " +
                                   ec.message());
    }
  }
  const std::filesystem::path temp =
      target.string() + ".tmp-" + std::to_string(now_ms()) + "-" +
      std::to_string(static_cast<unsigned>(std::random_device{}()));
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      throw Error(kErrStorage, "failed to open temporary file: " +
                                   temp.string());
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(temp, ec);
      throw Error(kErrStorage, "failed to write file: " + temp.string());
    }
  }
  std::filesystem::rename(temp, target, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    throw Error(kErrStorage,
                "failed to replace file " + target.string() + ": " +
                    ec.message());
  }
}

std::string read_file_contents(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    throw Error(kErrNotFound, "file not found: " + path);
  }
  std::string content((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  if (in.bad()) {
    throw Error(kErrStorage, "failed to read file: " + path);
  }
  return content;
}

}  // namespace hmcsm
