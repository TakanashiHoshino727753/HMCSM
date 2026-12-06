#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <tuple>

#include "core/common.h"
#include "core/download.h"
#include "core/event_bus.h"
#include "core/http.h"
#include "core/java_manager.h"
#include "core/logging.h"
#include "core/source.h"
#include "core/storage.h"
#include "test_framework.h"

namespace {

void append_tar_entry(std::string& tar, const std::string& name,
                      const std::string& data, char type, uint32_t mode) {
  char header[512] = {};
  std::memcpy(header, name.data(), std::min<size_t>(name.size(), 100));
  std::snprintf(header + 100, 8, "%07o", mode);
  std::snprintf(header + 124, 12, "%011o",
                static_cast<unsigned>(data.size()));
  header[156] = type;
  std::memcpy(header + 257, "ustar", 5);
  header[263] = '0';
  header[264] = '0';
  std::memset(header + 148, ' ', 8);
  unsigned sum = 0;
  for (char value : header) sum += static_cast<unsigned char>(value);
  std::snprintf(header + 148, 8, "%06o ", sum);
  tar.append(header, sizeof(header));
  tar += data;
  const size_t padding = (512 - (data.size() % 512)) % 512;
  tar.append(padding, '\0');
}

std::string gzip_string(const std::string& data, const std::string& path) {
  gzFile file = gzopen(path.c_str(), "wb");
  if (file == nullptr) return {};
  gzwrite(file, data.data(), static_cast<unsigned>(data.size()));
  gzclose(file);
  return path;
}

}  // namespace

TEST(java_extract_tar_gz_safely) {
  const std::string dir = test::make_temp_dir("hmcsm-java-tar");
  std::string tar;
  append_tar_entry(tar, "jdk-test/", "", '5', 0755);
  append_tar_entry(tar, "jdk-test/bin/java",
                   "#!/bin/sh\necho fake-java\n", '0', 0755);
  append_tar_entry(tar, "jdk-test/release", "JAVA_VERSION=21\n", '0', 0644);
  tar.append(1024, '\0');
  const std::string archive = gzip_string(tar, dir + "/jdk.tar.gz");
  CHECK(!archive.empty());

  const std::string dest = dir + "/extract";
  hmcsm::JavaManager::extract_tar_gz(archive, dest);
  CHECK(std::filesystem::exists(dest + "/jdk-test/bin/java"));
  CHECK_EQ(hmcsm::read_file_contents(dest + "/jdk-test/release"),
           std::string("JAVA_VERSION=21\n"));
  const auto permissions =
      std::filesystem::status(dest + "/jdk-test/bin/java").permissions();
  CHECK((permissions & std::filesystem::perms::owner_exec) !=
        std::filesystem::perms::none);

  const std::string home = hmcsm::JavaManager::find_java_home(dest);
  CHECK_EQ(std::filesystem::weakly_canonical(home).string(),
           std::filesystem::weakly_canonical(dest + "/jdk-test").string());
  test::remove_tree(dir);
}

TEST(java_extract_rejects_path_traversal) {
  const std::string dir = test::make_temp_dir("hmcsm-java-tar-bad");
  std::string tar;
  append_tar_entry(tar, "../evil.txt", "evil", '0', 0644);
  tar.append(1024, '\0');
  const std::string archive = gzip_string(tar, dir + "/evil.tar.gz");
  CHECK_THROWS_AS(
      (hmcsm::JavaManager::extract_tar_gz(archive, dir + "/extract")),
      hmcsm::Error);
  CHECK(!std::filesystem::exists(dir + "/evil.txt"));
  test::remove_tree(dir);
}

TEST(java_manager_selects_runtime_by_major) {
  const std::string dir = test::make_temp_dir("hmcsm-java-select");
  hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
  hmcsm::Storage storage(dir + "/hmcsm.db");
  hmcsm::EventBus bus;
  hmcsm::HttpClient http;
  hmcsm::SourceRegistry sources(http);
  hmcsm::DownloadManager downloader(dir + "/cache/downloads", http, logger, bus);
  hmcsm::JavaManager manager(dir, storage, sources, downloader, logger, bus);

  for (const auto& [id, major, version] :
       {std::tuple<std::string, int, std::string>{"java_21", 21, "21.0.5+11"},
        std::tuple<std::string, int, std::string>{"java_17", 17, "17.0.13+11"}}) {
    const std::string home = dir + "/runtimes/" + id;
    std::filesystem::create_directories(home + "/bin");
    hmcsm::write_file_atomic(home + "/bin/java", "#!/bin/sh\n");
    hmcsm::json::Value data = hmcsm::json::Value::object();
    data.set("id", hmcsm::json::Value(id));
    data.set("major", hmcsm::json::Value(major));
    data.set("version", hmcsm::json::Value(version));
    data.set("path", hmcsm::json::Value(home));
    data.set("java_bin", hmcsm::json::Value(home + "/bin/java"));
    storage.save_java_runtime(id, major, version, home, hmcsm::now_ms(), data);
  }

  const auto exact = manager.find_for_major(21);
  CHECK(exact.has_value());
  if (exact.has_value()) CHECK_EQ(exact->get_string("id"), std::string("java_21"));

  const auto nearest = manager.find_for_major(18);
  CHECK(nearest.has_value());
  if (nearest.has_value()) CHECK_EQ(nearest->get_string("id"), std::string("java_21"));

  const auto seventeen = manager.find_for_major(17);
  CHECK(seventeen.has_value());
  if (seventeen.has_value()) {
    CHECK_EQ(seventeen->get_string("id"), std::string("java_17"));
  }

  CHECK(!manager.find_for_major(25).has_value());
  CHECK_EQ(manager.list().as_array().size(), static_cast<size_t>(2));
  test::remove_tree(dir);
}
