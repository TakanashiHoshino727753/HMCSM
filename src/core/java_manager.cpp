#include "core/java_manager.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#include "core/common.h"
#include "hmcsm/version.h"

namespace hmcsm {
namespace fs = std::filesystem;
namespace {

bool read_exact(gzFile file, char* data, size_t size) {
  size_t got = 0;
  while (got < size) {
    const int read = gzread(file, data + got, static_cast<unsigned>(size - got));
    if (read <= 0) break;
    got += static_cast<size_t>(read);
  }
  return got == size;
}

bool skip_bytes(gzFile file, uint64_t size) {
  char scratch[8192];
  while (size > 0) {
    const size_t chunk =
        static_cast<size_t>(std::min<uint64_t>(size, sizeof(scratch)));
    if (!read_exact(file, scratch, chunk)) return false;
    size -= chunk;
  }
  return true;
}

uint64_t parse_octal(const char* field, size_t length) {
  size_t index = 0;
  while (index < length && (field[index] == ' ' || field[index] == '\0')) {
    ++index;
  }
  uint64_t value = 0;
  while (index < length && field[index] >= '0' && field[index] <= '7') {
    value = value * 8 + static_cast<uint64_t>(field[index] - '0');
    ++index;
  }
  return value;
}

std::string field_string(const char* field, size_t length) {
  size_t size = 0;
  while (size < length && field[size] != '\0') ++size;
  return std::string(field, size);
}

fs::path safe_relative_path(const std::string& name) {
  if (name.empty()) {
    throw_error(kErrInvalidArgument, "archive contains an empty path");
  }
  const fs::path path(name);
  if (path.is_absolute()) {
    throw Error(kErrInvalidArgument,
                "archive entry uses an absolute path: " + name);
  }
  for (const auto& part : path) {
    if (part == "..") {
      throw Error(kErrInvalidArgument,
                  "archive entry attempts path traversal: " + name);
    }
  }
  return path;
}

void skip_padding(gzFile file, uint64_t size) {
  const uint64_t padding = (512 - (size % 512)) % 512;
  if (padding > 0 && !skip_bytes(file, padding)) {
    throw Error(kErrStorage, "truncated tar archive padding");
  }
}

std::string trim_nul(std::string value) {
  const auto nul = value.find('\0');
  if (nul != std::string::npos) value.resize(nul);
  return value;
}

std::string run_java_version(const std::string& java_bin) {
  std::string quoted = "'";
  for (char ch : java_bin) {
    if (ch == '\'') {
      quoted += "'\\''";
    } else {
      quoted.push_back(ch);
    }
  }
  quoted += "'";
  const std::string command = quoted + " -version 2>&1";
  std::FILE* pipe = popen(command.c_str(), "r");
  if (pipe == nullptr) return {};
  std::string output;
  char buffer[512];
  while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
    output += buffer;
  }
  const int status = pclose(pipe);
  if (status != 0 && output.empty()) return {};
  return output;
}

std::string parse_java_version(const std::string& version_output) {
  const auto marker = version_output.find("version \"");
  if (marker == std::string::npos) return {};
  const auto begin = marker + std::strlen("version \"");
  const auto end = version_output.find('"', begin);
  if (end == std::string::npos) return {};
  return version_output.substr(begin, end - begin);
}

}  // namespace

JavaManager::JavaManager(std::string data_dir, Storage& storage,
                         SourceRegistry& sources, DownloadManager& downloader,
                         Logger& logger, EventBus& bus)
    : data_dir_(std::move(data_dir)),
      storage_(storage),
      sources_(sources),
      downloader_(downloader),
      logger_(logger),
      bus_(bus) {}

void JavaManager::extract_tar_gz(const std::string& archive,
                                 const std::string& dest_dir) {
  std::error_code ec;
  fs::create_directories(dest_dir, ec);
  if (ec) {
    throw Error(kErrStorage,
                "failed to create extraction directory: " + ec.message());
  }
  const fs::path dest = fs::weakly_canonical(dest_dir, ec);
  if (ec) {
    throw Error(kErrStorage, "failed to resolve extraction directory");
  }

  gzFile file = gzopen(archive.c_str(), "rb");
  if (file == nullptr) {
    throw Error(kErrStorage, "failed to open java archive: " + archive);
  }

  std::vector<char> header(512);
  std::string long_name;
  try {
    while (true) {
      if (!read_exact(file, header.data(), header.size())) break;
      bool all_zero = true;
      for (char value : header) {
        if (value != 0) {
          all_zero = false;
          break;
        }
      }
      if (all_zero) break;

      std::string name = field_string(header.data(), 100);
      if (std::memcmp(header.data() + 257, "ustar", 5) == 0) {
        const std::string prefix = field_string(header.data() + 345, 155);
        if (!prefix.empty()) name = prefix + "/" + name;
      }
      const uint64_t size = parse_octal(header.data() + 124, 12);
      const uint64_t mode = parse_octal(header.data() + 100, 8);
      const char type = header[156];

      if (type == 'L') {
        std::string value(static_cast<size_t>(size), '\0');
        if (!read_exact(file, value.data(), value.size())) {
          throw Error(kErrStorage, "truncated GNU long name entry");
        }
        skip_padding(file, size);
        long_name = trim_nul(std::move(value));
        continue;
      }
      if (type == 'x' || type == 'g') {
        if (!skip_bytes(file, size)) {
          throw Error(kErrStorage, "truncated pax extended header");
        }
        skip_padding(file, size);
        continue;
      }

      const std::string entry_name =
          !long_name.empty() ? long_name : name;
      long_name.clear();
      const fs::path relative = safe_relative_path(entry_name);
      const fs::path target = dest / relative;
      const fs::path relative_check = target.lexically_relative(dest);
      for (const auto& part : relative_check) {
        if (part == "..") {
          throw Error(kErrInvalidArgument,
                      "archive entry escapes destination: " + entry_name);
        }
      }

      if (type == '5') {
        fs::create_directories(target, ec);
        if (ec) {
          throw Error(kErrStorage,
                      "failed to create archive directory: " + ec.message());
        }
        if (!skip_bytes(file, size)) {
          throw Error(kErrStorage, "truncated tar directory entry");
        }
        skip_padding(file, size);
        continue;
      }

      if (type == '0' || type == '\0' || type == '7') {
        if (target.has_parent_path()) {
          fs::create_directories(target.parent_path(), ec);
          if (ec) {
            throw Error(kErrStorage,
                        "failed to create archive subdirectory: " + ec.message());
          }
        }
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
          throw Error(kErrStorage,
                      "failed to extract archive file: " + target.string());
        }
        uint64_t remaining = size;
        char buffer[64 * 1024];
        while (remaining > 0) {
          const size_t chunk =
              static_cast<size_t>(std::min<uint64_t>(remaining, sizeof(buffer)));
          if (!read_exact(file, buffer, chunk)) {
            throw Error(kErrStorage, "truncated tar file entry: " + entry_name);
          }
          out.write(buffer, static_cast<std::streamsize>(chunk));
          remaining -= chunk;
        }
        out.close();
        if (!out.good()) {
          throw Error(kErrStorage,
                      "failed to write extracted file: " + target.string());
        }
        const fs::perms permissions =
            static_cast<fs::perms>((mode & 0777) == 0 ? 0644 : (mode & 0777));
        fs::permissions(target, permissions, fs::perm_options::replace, ec);
        skip_padding(file, size);
        continue;
      }

      // 符号链接、硬链接、设备文件等一律跳过，避免逃逸与非普通文件。
      if (!skip_bytes(file, size)) {
        throw Error(kErrStorage, "truncated tar entry");
      }
      skip_padding(file, size);
    }
  } catch (...) {
    gzclose(file);
    throw;
  }
  if (gzclose(file) != Z_OK) {
    throw Error(kErrStorage, "failed to close java archive");
  }
}

std::string JavaManager::find_java_home(const std::string& root) {
  std::error_code ec;
  fs::recursive_directory_iterator it(
      root, fs::directory_options::skip_permission_denied, ec);
  if (ec) {
    throw Error(kErrStorage, "failed to scan extracted java runtime: " +
                                 ec.message());
  }
  for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    const std::string name = it->path().filename().string();
    if (name != "java" && name != "java.exe") continue;
    const fs::path bin = it->path().parent_path();
    if (bin.filename() != "bin") continue;
    return bin.parent_path().string();
  }
  throw_error(kErrNotFound, "java executable not found in extracted archive");
}

json::Value JavaManager::install(const JavaInstallSpec& spec,
                                 const JavaInstallProgress& progress,
                                 const DownloadCancelFn& canceled) {
  if (spec.major < 8 || spec.major > 99) {
    throw_error(kErrInvalidArgument, "java major version is out of range");
  }
  SourceQuery query;
  query.source = "adoptium";
  query.java_major = spec.major;
  query.os = spec.os;
  query.arch = spec.arch;

  if (progress) progress(0.02, "resolving java runtime");
  const ResolvedSource resolved = sources_.resolve(query);
  if (resolved.url.empty()) {
    throw_error(kErrNetwork, "adoptium returned an empty download url");
  }
  if (canceled && canceled()) throw Canceled();

  const std::string id = generate_id("java");
  const fs::path runtime_root = fs::path(data_dir_) / "java";
  const fs::path temp_dir = runtime_root / (".tmp-" + id);
  const fs::path final_dir = runtime_root / id;
  std::error_code ec;
  fs::create_directories(temp_dir, ec);
  if (ec) {
    throw Error(kErrStorage,
                "failed to create java install directory: " + ec.message());
  }

  std::string archive_name = fs::path(resolved.file_name).filename().string();
  if (archive_name.empty()) archive_name = id + ".tar.gz";
  const fs::path archive_path =
      fs::path(data_dir_) / "cache" / "java" / archive_name;

  bool moved = false;
  try {
    DownloadSpec download;
    download.url = resolved.url;
    download.dest_path = archive_path.string();
    download.sha256 = resolved.sha256;
    download.expected_size = resolved.size;

    if (progress) progress(0.08, "downloading java runtime");
    downloader_.download(
        download,
        [&](int64_t now, int64_t total) {
          const int64_t base = total > 0 ? total : resolved.size;
          if (base > 0 && progress) {
            progress(0.08 + 0.62 * (static_cast<double>(now) / base),
                     "downloading java runtime");
          }
        },
        canceled);

    if (canceled && canceled()) throw Canceled();
    if (progress) progress(0.72, "extracting java runtime");
    extract_tar_gz(archive_path.string(), temp_dir.string());
    if (canceled && canceled()) throw Canceled();

    const std::string temp_home = find_java_home(temp_dir.string());
    const fs::path home_relative = fs::relative(temp_home, temp_dir, ec);
    if (ec || home_relative.empty()) {
      throw Error(kErrStorage, "failed to locate java home in archive");
    }

    fs::rename(temp_dir, final_dir, ec);
    if (ec) {
      throw Error(kErrStorage, "failed to finalize java runtime: " + ec.message());
    }
    moved = true;

    const fs::path java_home = final_dir / home_relative;
    const fs::path java_bin = java_home / "bin" / "java";
    if (!fs::exists(java_bin, ec) || ec) {
      throw Error(kErrStorage,
                  "java executable is missing after extraction: " +
                      java_bin.string());
    }

    if (progress) progress(0.92, "verifying java runtime");
    const std::string version_output = run_java_version(java_bin.string());
    if (version_output.empty() ||
        version_output.find("version") == std::string::npos) {
      throw Error(kErrInvalidArgument,
                  "extracted java runtime failed verification: " +
                      version_output);
    }
    if (canceled && canceled()) throw Canceled();

    const std::string parsed_version = parse_java_version(version_output);
    const std::string installed_version =
        parsed_version.empty() ? resolved.version : parsed_version;

    json::Value manifest = json::Value::object();
    manifest.set("id", json::Value(id));
    manifest.set("major", json::Value(spec.major));
    manifest.set("version", json::Value(installed_version));
    manifest.set("vendor", json::Value(spec.vendor));
    manifest.set("source", json::Value("adoptium"));
    manifest.set("os", json::Value(spec.os));
    manifest.set("arch", json::Value(spec.arch));
    manifest.set("path", json::Value(java_home.string()));
    manifest.set("java_bin", json::Value(java_bin.string()));
    manifest.set("archive", json::Value(archive_path.string()));
    manifest.set("sha256", json::Value(resolved.sha256));
    manifest.set("created_at", json::Value(now_ms()));
    manifest.set("version_output", json::Value(version_output));

    storage_.save_java_runtime(id, spec.major, installed_version,
                               java_home.string(), now_ms(), manifest);

    Event event;
    event.type = "java.installed";
    event.level = "info";
    event.payload = json::Value::object();
    event.payload.set("runtime_id", json::Value(id));
    event.payload.set("major", json::Value(spec.major));
    event.payload.set("version", json::Value(installed_version));
    event.payload.set("path", json::Value(java_home.string()));
    bus_.publish(std::move(event));

    logger_.log(LogLevel::Info, "java", "java runtime installed", [&] {
      json::Value fields = json::Value::object();
      fields.set("runtime_id", json::Value(id));
      fields.set("major", json::Value(spec.major));
      fields.set("version", json::Value(installed_version));
      fields.set("path", json::Value(java_home.string()));
      return fields;
    }());

    if (progress) progress(1.0, "done");
    return manifest;
  } catch (...) {
    if (!moved) fs::remove_all(temp_dir, ec);
    if (moved) fs::remove_all(final_dir, ec);
    throw;
  }
}

json::Value JavaManager::list() {
  json::Value array = json::Value::array();
  for (auto& runtime : storage_.list_java_runtimes(200)) {
    array.push_back(std::move(runtime));
  }
  return array;
}

std::optional<json::Value> JavaManager::find_for_major(int major) {
  std::optional<json::Value> higher;
  int higher_major = 0;
  for (auto& runtime : storage_.list_java_runtimes(200)) {
    const int runtime_major = static_cast<int>(runtime.get_int("major", 0));
    const std::string java_bin = runtime.get_string("java_bin");
    std::error_code ec;
    if (java_bin.empty() || !fs::exists(java_bin, ec) || ec) continue;
    if (runtime_major == major) return runtime;
    if (runtime_major >= major &&
        (higher_major == 0 || runtime_major < higher_major)) {
      higher = runtime;
      higher_major = runtime_major;
    }
  }
  return higher;
}

}  // namespace hmcsm
