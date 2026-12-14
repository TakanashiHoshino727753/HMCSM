#include <filesystem>
#include <string>

#include "core/common.h"
#include "core/event_bus.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/management.h"
#include "core/player_manager.h"
#include "core/storage.h"
#include "test_framework.h"

namespace {

struct Fixture {
  explicit Fixture(const std::string& directory)
      : dir(directory),
        logger(dir + "/logs", hmcsm::LogLevel::Error),
        storage(dir + "/hmcsm.db"),
        bus(),
        registry(storage, logger),
        management(storage, logger, bus),
        players(registry, management, logger, bus) {}

  std::string create_instance(const std::string& name) {
    hmcsm::json::Value spec = hmcsm::json::Value::object();
    spec.set("name", hmcsm::json::Value(name));
    spec.set("root_dir", hmcsm::json::Value(dir + "/" + name));
    return registry.create(spec).id;
  }

  std::string dir;
  hmcsm::Logger logger;
  hmcsm::Storage storage;
  hmcsm::EventBus bus;
  hmcsm::InstanceRegistry registry;
  hmcsm::Management management;
  hmcsm::PlayerManager players;
};

}  // namespace

TEST(player_whitelist_roundtrip) {
  const std::string dir = test::make_temp_dir("hmcsm-player-wl");
  Fixture fixture(dir);
  const std::string id = fixture.create_instance("srv");
  const std::string root = dir + "/srv";

  CHECK_EQ(fixture.players.list(id, "whitelist").as_array().size(),
           static_cast<size_t>(0));

  hmcsm::json::Value add = hmcsm::json::Value::object();
  add.set("action", hmcsm::json::Value("whitelist_add"));
  add.set("uuid", hmcsm::json::Value("069a79f4-44e9-4726-a5be-fca90e38aaf5"));
  add.set("name", hmcsm::json::Value("Notch"));
  const auto after = fixture.players.update(id, add);
  CHECK_EQ(after.as_array().size(), static_cast<size_t>(1));
  CHECK_EQ(after.as_array()[0].get_string("name"), std::string("Notch"));
  CHECK(std::filesystem::exists(root + "/whitelist.json"));

  // 重复添加同一 uuid 应更新名字而非新增。
  add.set("name", hmcsm::json::Value("NotchRenamed"));
  const auto updated = fixture.players.update(id, add);
  CHECK_EQ(updated.as_array().size(), static_cast<size_t>(1));
  CHECK_EQ(updated.as_array()[0].get_string("name"),
           std::string("NotchRenamed"));

  hmcsm::json::Value remove = hmcsm::json::Value::object();
  remove.set("action", hmcsm::json::Value("whitelist_remove"));
  remove.set("uuid", hmcsm::json::Value("069a79f4-44e9-4726-a5be-fca90e38aaf5"));
  CHECK_EQ(fixture.players.update(id, remove).as_array().size(),
           static_cast<size_t>(0));

  test::remove_tree(dir);
}

TEST(player_ops_level_validation) {
  const std::string dir = test::make_temp_dir("hmcsm-player-ops");
  Fixture fixture(dir);
  const std::string id = fixture.create_instance("srv");

  hmcsm::json::Value add = hmcsm::json::Value::object();
  add.set("action", hmcsm::json::Value("op_add"));
  add.set("uuid", hmcsm::json::Value("069a79f4-44e9-4726-a5be-fca90e38aaf5"));
  add.set("name", hmcsm::json::Value("Admin"));
  add.set("level", hmcsm::json::Value(static_cast<int64_t>(2)));
  const auto result = fixture.players.update(id, add);
  CHECK_EQ(result.as_array().size(), static_cast<size_t>(1));
  CHECK_EQ(result.as_array()[0].get_int("level", 4), static_cast<int64_t>(2));
  CHECK(!result.as_array()[0].get_bool("bypassesPlayerLimit", true));

  add.set("level", hmcsm::json::Value(static_cast<int64_t>(5)));
  CHECK_THROWS_AS(fixture.players.update(id, add), hmcsm::Error);

  // 未指定 level 时默认 4。
  hmcsm::json::Value add2 = hmcsm::json::Value::object();
  add2.set("action", hmcsm::json::Value("op_add"));
  add2.set("uuid", hmcsm::json::Value("11111111-2222-3333-4444-555555555555"));
  add2.set("name", hmcsm::json::Value("Default"));
  const auto def = fixture.players.update(id, add2);
  CHECK_EQ(def.as_array().back().get_int("level", 0), static_cast<int64_t>(4));

  test::remove_tree(dir);
}

TEST(player_bans_and_ipbans) {
  const std::string dir = test::make_temp_dir("hmcsm-player-ban");
  Fixture fixture(dir);
  const std::string id = fixture.create_instance("srv");

  hmcsm::json::Value ban = hmcsm::json::Value::object();
  ban.set("action", hmcsm::json::Value("ban_player"));
  ban.set("uuid", hmcsm::json::Value("069a79f4-44e9-4726-a5be-fca90e38aaf5"));
  ban.set("name", hmcsm::json::Value("Griefer"));
  ban.set("reason", hmcsm::json::Value("griefing"));
  const auto banned = fixture.players.update(id, ban);
  CHECK_EQ(banned.as_array().size(), static_cast<size_t>(1));
  CHECK_EQ(banned.as_array()[0].get_string("expires"), std::string("forever"));
  CHECK_EQ(banned.as_array()[0].get_string("source"), std::string("HMCSM"));

  hmcsm::json::Value banip = hmcsm::json::Value::object();
  banip.set("action", hmcsm::json::Value("ban_ip"));
  banip.set("ip", hmcsm::json::Value("203.0.113.5"));
  banip.set("expires", hmcsm::json::Value("2099-01-01 00:00:00 +0000"));
  const auto ipbanned = fixture.players.update(id, banip);
  CHECK_EQ(ipbanned.as_array().size(), static_cast<size_t>(1));
  CHECK_EQ(ipbanned.as_array()[0].get_string("ip"), std::string("203.0.113.5"));
  CHECK(ipbanned.as_array()[0].get_string("expires") !=
        std::string("forever"));

  hmcsm::json::Value unban = hmcsm::json::Value::object();
  unban.set("action", hmcsm::json::Value("unban_player"));
  unban.set("uuid", hmcsm::json::Value("069a79f4-44e9-4726-a5be-fca90e38aaf5"));
  CHECK_EQ(fixture.players.update(id, unban).as_array().size(),
           static_cast<size_t>(0));

  hmcsm::json::Value unbanip = hmcsm::json::Value::object();
  unbanip.set("action", hmcsm::json::Value("unban_ip"));
  unbanip.set("ip", hmcsm::json::Value("203.0.113.5"));
  CHECK_EQ(fixture.players.update(id, unbanip).as_array().size(),
           static_cast<size_t>(0));

  test::remove_tree(dir);
}

TEST(usercache_readonly_and_existing_file_preserved) {
  const std::string dir = test::make_temp_dir("hmcsm-player-cache");
  Fixture fixture(dir);
  const std::string id = fixture.create_instance("srv");
  const std::string root = dir + "/srv";

  hmcsm::write_file_atomic(
      root + "/usercache.json",
      R"([{"uuid":"069a79f4-44e9-4726-a5be-fca90e38aaf5","name":"Notch",)"
      R"("expiresOn":"2099-01-01 00:00:00 +0000"}])");
  const auto cache = fixture.players.list(id, "usercache");
  CHECK_EQ(cache.as_array().size(), static_cast<size_t>(1));
  CHECK_EQ(cache.as_array()[0].get_string("name"), std::string("Notch"));

  // 缺失文件时列表为空，不抛错。
  CHECK_EQ(fixture.players.list(id, "banned_ips").as_array().size(),
           static_cast<size_t>(0));

  // 未知 category 抛错。
  CHECK_THROWS_AS(fixture.players.list(id, "nope"), hmcsm::Error);
  // 非法 uuid 抛错。
  hmcsm::json::Value bad = hmcsm::json::Value::object();
  bad.set("action", hmcsm::json::Value("whitelist_add"));
  bad.set("uuid", hmcsm::json::Value("../escape"));
  bad.set("name", hmcsm::json::Value("x"));
  CHECK_THROWS_AS(fixture.players.update(id, bad), hmcsm::Error);

  test::remove_tree(dir);
}
