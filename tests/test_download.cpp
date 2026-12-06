#include <filesystem>
#include <fstream>
#include <string>

#include "core/common.h"
#include "core/crypto.h"
#include "core/download.h"
#include "core/event_bus.h"
#include "core/http.h"
#include "core/logging.h"
#include "test_framework.h"

TEST(download_copies_with_checksum_and_cache) {
  const std::string dir = test::make_temp_dir("hmcsm-download");
  const std::string source_path = dir + "/source.bin";
  const std::string content = "hello-from-hmcsm-download";
  {
    std::ofstream out(source_path, std::ios::binary);
    out << content;
  }
  const std::string sha = hmcsm::sha256_bytes(content);

  hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
  hmcsm::EventBus bus;
  hmcsm::HttpClient http;
  hmcsm::DownloadManager manager(dir + "/cache/downloads", http, logger, bus);

  hmcsm::DownloadSpec spec;
  spec.url = "file://" + source_path;
  spec.dest_path = dir + "/out/download.bin";
  spec.sha256 = sha;

  bool saw_progress = false;
  int64_t last_total = 0;
  const std::string path = manager.download(
      spec,
      [&](int64_t now, int64_t total) {
        saw_progress = true;
        last_total = total;
        CHECK(now >= 0);
      },
      [] { return false; });

  CHECK_EQ(path, spec.dest_path);
  CHECK(saw_progress);
  CHECK_EQ(last_total, static_cast<int64_t>(content.size()));
  CHECK_EQ(hmcsm::read_file_contents(path), content);
  CHECK_EQ(hmcsm::sha256_file(path), sha);
  CHECK(std::filesystem::exists(dir + "/cache/downloads/" + sha));

  // 删除目标文件后再次下载，应命中缓存并恢复内容。
  std::filesystem::remove(spec.dest_path);
  const std::string second = manager.download(spec, {}, [] { return false; });
  CHECK_EQ(second, spec.dest_path);
  CHECK_EQ(hmcsm::read_file_contents(second), content);
  test::remove_tree(dir);
}

TEST(download_rejects_checksum_mismatch) {
  const std::string dir = test::make_temp_dir("hmcsm-download-bad");
  const std::string source_path = dir + "/source.bin";
  {
    std::ofstream out(source_path, std::ios::binary);
    out << "bad-checksum";
  }

  hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
  hmcsm::EventBus bus;
  hmcsm::HttpClient http;
  hmcsm::DownloadManager manager(dir + "/cache/downloads", http, logger, bus);

  hmcsm::DownloadSpec spec;
  spec.url = "file://" + source_path;
  spec.dest_path = dir + "/out/bad.bin";
  spec.sha256 = std::string(64, '0');

  CHECK_THROWS_AS(manager.download(spec, {}, [] { return false; }),
                  hmcsm::Error);
  CHECK(!std::filesystem::exists(spec.dest_path));
  CHECK(!std::filesystem::exists(spec.dest_path + ".part"));
  test::remove_tree(dir);
}
