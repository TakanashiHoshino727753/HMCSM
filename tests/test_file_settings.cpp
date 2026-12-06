#include <filesystem>
#include <fstream>
#include <string>

#include "core/common.h"
#include "core/event_bus.h"
#include "core/file_service.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/management.h"
#include "core/settings_editor.h"
#include "core/storage.h"
#include "test_framework.h"

namespace {

struct Fixture {
  explicit Fixture(const std::string& dir)
      : logger(dir + "/logs", hmcsm::LogLevel::Error),
        storage(dir + "/hmcsm.db"),
        bus(),
        registry(storage, logger),
        management(storage, logger, bus),
        files(registry, management, logger),
        settings(registry, management, logger) {}

  hmcsm::json::Value create(const std::string& name, const std::string& root) {
    hmcsm::json::Value spec = hmcsm::json::Value::object();
    spec.set("name", hmcsm::json::Value(name));
    spec.set("root_dir", hmcsm::json::Value(root));
    return registry.create(spec).to_json();
  }

  hmcsm::Logger logger;
  hmcsm::Storage storage;
  hmcsm::EventBus bus;
  hmcsm::InstanceRegistry registry;
  hmcsm::Management management;
  hmcsm::FileService files;
  hmcsm::SettingsEditor settings;
};

}  // namespace

TEST(file_service_respects_path_guard) {
  const std::string dir = test::make_temp_dir("hmcsm-files");
  Fixture fixture(dir);
  const std::string root = dir + "/instance";
  const auto instance = fixture.create("files", root);
  const std::string id = instance.get_string("id");

  hmcsm::write_file_atomic(root + "/hello.txt", "hello");
  {
    std::ofstream out(root + "/server.properties");
    out << "# keep this comment\nmotd=Old\n";
  }

  const auto entries = fixture.files.list(id, "");
  CHECK_EQ(entries.as_array().size(), static_cast<size_t>(2));
  CHECK_EQ(fixture.files.read(id, "hello.txt"), std::string("hello"));

  fixture.files.write(id, "nested/new.txt", "nested-content");
  CHECK_EQ(fixture.files.read(id, "nested/new.txt"),
           std::string("nested-content"));

  CHECK_THROWS_AS(fixture.files.read(id, "../outside.txt"), hmcsm::Error);
  CHECK_THROWS_AS(fixture.files.read(id, "/etc/passwd"), hmcsm::Error);

  const std::string outside = dir + "/outside";
  std::filesystem::create_directories(outside);
  hmcsm::write_file_atomic(outside + "/secret.txt", "secret");
  std::error_code ec;
  std::filesystem::create_directory_symlink(outside, root + "/link", ec);
  if (!ec) {
    CHECK_THROWS_AS(fixture.files.read(id, "link/secret.txt"), hmcsm::Error);
  }

  fixture.files.remove(id, "hello.txt");
  CHECK(!std::filesystem::exists(root + "/hello.txt"));

  CHECK_THROWS_AS(fixture.management.authorize("backup.restore", id),
                  hmcsm::Error);
  test::remove_tree(dir);
}

TEST(settings_editor_preserves_comments_and_updates_keys) {
  const std::string dir = test::make_temp_dir("hmcsm-settings");
  Fixture fixture(dir);
  const std::string root = dir + "/instance";
  const auto instance = fixture.create("settings", root);
  const std::string id = instance.get_string("id");

  {
    std::ofstream out(root + "/server.properties");
    out << "# keep this comment\nmotd=Old\nmax-players=10\n";
  }

  const auto initial = fixture.settings.get(id);
  CHECK_EQ(initial.get_string("motd"), std::string("Old"));

  hmcsm::json::Value updates = hmcsm::json::Value::object();
  updates.set("motd", hmcsm::json::Value("New"));
  updates.set("online-mode", hmcsm::json::Value(false));
  const auto updated = fixture.settings.set(id, updates);
  CHECK_EQ(updated.get_string("motd"), std::string("New"));
  CHECK_EQ(updated.get_string("online-mode"), std::string("false"));
  CHECK_EQ(updated.get_string("max-players"), std::string("10"));

  const std::string text = hmcsm::read_file_contents(root + "/server.properties");
  CHECK(text.find("# keep this comment") != std::string::npos);
  CHECK(text.find("motd=New") != std::string::npos);
  CHECK(text.find("online-mode=false") != std::string::npos);
  test::remove_tree(dir);
}
