#include <filesystem>
#include <fstream>
#include <string>

#include "core/backup.h"
#include "core/common.h"
#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/storage.h"
#include "test_framework.h"

TEST(backup_creates_zip_and_manifest) {
  const std::string dir = test::make_temp_dir("hmcsm-backup");
  hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
  hmcsm::Storage storage(dir + "/hmcsm.db");
  hmcsm::EventBus bus;
  hmcsm::InstanceRegistry registry(storage, logger);
  hmcsm::BackupManager backups(dir, storage, registry, logger, bus);

  const std::string root = dir + "/instance";
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("name", hmcsm::json::Value("backup-test"));
  spec.set("root_dir", hmcsm::json::Value(root));
  const std::string id = registry.create(spec).id;

  hmcsm::write_file_atomic(root + "/a.txt", "alpha");
  hmcsm::write_file_atomic(root + "/sub/b.txt", "beta");

  const auto manifest = backups.create(id);
  CHECK_EQ(manifest.get_string("instance_id"), id);
  CHECK_EQ(manifest.get_string("type"), std::string("full"));
  CHECK_EQ(manifest.get_string("format"), std::string("zip"));
  CHECK_EQ(manifest.get_string("zip_sha256").size(), static_cast<size_t>(64));
  CHECK(manifest.get_int("zip_size") > 0);

  const std::string zip_path = manifest.get_string("zip_path");
  CHECK(std::filesystem::exists(zip_path));
  CHECK(std::filesystem::exists(manifest.get_string("manifest_path")));
  {
    std::ifstream in(zip_path, std::ios::binary);
    char magic[4] = {};
    in.read(magic, 4);
    CHECK(magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4);
  }

  const auto* entries = manifest.find("entries");
  CHECK(entries != nullptr && entries->is_array());
  if (entries != nullptr && entries->is_array()) {
    CHECK_EQ(entries->as_array().size(), static_cast<size_t>(2));
  }

  const auto list = backups.list(id);
  CHECK_EQ(list.as_array().size(), static_cast<size_t>(1));
  if (!list.as_array().empty()) {
    CHECK_EQ(list.as_array()[0].get_int("entries"), static_cast<int64_t>(2));
  }
  test::remove_tree(dir);
}
