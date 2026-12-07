#include <zlib.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/common.h"
#include "core/download.h"
#include "core/event_bus.h"
#include "core/http.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/management.h"
#include "core/mod_manager.h"
#include "core/storage.h"
#include "test_framework.h"

namespace {

void put16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xFF));
  out.push_back(static_cast<char>((value >> 8) & 0xFF));
}

void put32(std::string& out, uint32_t value) {
  out.push_back(static_cast<char>(value & 0xFF));
  out.push_back(static_cast<char>((value >> 8) & 0xFF));
  out.push_back(static_cast<char>((value >> 16) & 0xFF));
  out.push_back(static_cast<char>((value >> 24) & 0xFF));
}

void write_zip(const std::string& path,
               const std::vector<std::pair<std::string, std::string>>& entries) {
  std::string out;
  struct Central {
    std::string name;
    uint32_t crc;
    uint32_t size;
    uint32_t offset;
  };
  std::vector<Central> central;
  for (const auto& [name, data] : entries) {
    const uLong crc = crc32(0L, reinterpret_cast<const Bytef*>(data.data()),
                            static_cast<uInt>(data.size()));
    Central item{name, static_cast<uint32_t>(crc),
                 static_cast<uint32_t>(data.size()),
                 static_cast<uint32_t>(out.size())};
    put32(out, 0x04034b50u);
    put16(out, 20);
    put16(out, 0x0800);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put32(out, item.crc);
    put32(out, item.size);
    put32(out, item.size);
    put16(out, static_cast<uint16_t>(name.size()));
    put16(out, 0);
    out += name;
    out += data;
    central.push_back(std::move(item));
  }
  const uint32_t central_offset = static_cast<uint32_t>(out.size());
  for (const auto& item : central) {
    put32(out, 0x02014b50u);
    put16(out, 20);
    put16(out, 20);
    put16(out, 0x0800);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put32(out, item.crc);
    put32(out, item.size);
    put32(out, item.size);
    put16(out, static_cast<uint16_t>(item.name.size()));
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put32(out, 0);
    put32(out, item.offset);
    out += item.name;
  }
  const uint32_t central_size = static_cast<uint32_t>(out.size()) - central_offset;
  put32(out, 0x06054b50u);
  put16(out, 0);
  put16(out, 0);
  put16(out, static_cast<uint16_t>(central.size()));
  put16(out, static_cast<uint16_t>(central.size()));
  put32(out, central_size);
  put32(out, central_offset);
  put16(out, 0);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(out.data(), static_cast<std::streamsize>(out.size()));
}

struct Fixture {
  explicit Fixture(const std::string& directory)
      : dir(directory),
        logger(dir + "/logs", hmcsm::LogLevel::Error),
        storage(dir + "/hmcsm.db"),
        bus(),
        registry(storage, logger),
        management(storage, logger, bus),
        http(),
        downloader(dir + "/cache/downloads", http, logger, bus),
        mods(registry, management, downloader, logger, bus) {}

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
  hmcsm::HttpClient http;
  hmcsm::DownloadManager downloader;
  hmcsm::ModManager mods;
};

}  // namespace

TEST(mod_metadata_parsers) {
  const auto fabric = hmcsm::ModManager::parse_fabric_json(
      R"({"id":"sodium","name":"Sodium","version":"0.6.0","environment":"client",)"
      R"("authors":["jellysquid3"],"depends":{"minecraft":"1.21","fabricloader":">=0.15","fabric-api":"*"}})");
  CHECK_EQ(fabric.loader, std::string("fabric"));
  CHECK_EQ(fabric.name, std::string("Sodium"));
  CHECK_EQ(fabric.side, std::string("client"));
  CHECK_EQ(fabric.dependencies.size(), static_cast<size_t>(1));

  const auto plugin = hmcsm::ModManager::parse_plugin_yaml(
      "name: EssentialsX\nversion: 2.20.1\nmain: com.example.Main\n"
      "api-version: '1.21'\ndepend: [Vault]\nsoftdepend:\n  - WorldEdit\n"
      "authors: [test]\n");
  CHECK_EQ(plugin.loader, std::string("paper"));
  CHECK_EQ(plugin.name, std::string("EssentialsX"));
  CHECK_EQ(plugin.version, std::string("2.20.1"));
  CHECK_EQ(plugin.side, std::string("server"));
  CHECK_EQ(plugin.dependencies.size(), static_cast<size_t>(2));

  const auto forge = hmcsm::ModManager::parse_mods_toml(
      "modLoader=\"javafml\"\n[[mods]]\nmodId=\"example\"\n"
      "displayName=\"Example Mod\"\nversion=\"1.2.3\"\nside=\"SERVER\"\n"
      "[[dependencies.example]]\nmodId=\"forge\"\n", false);
  CHECK_EQ(forge.loader, std::string("forge"));
  CHECK_EQ(forge.mod_id, std::string("example"));
  CHECK_EQ(forge.name, std::string("Example Mod"));
  CHECK_EQ(forge.side, std::string("server"));
}

TEST(mod_manager_lists_toggles_and_deletes) {
  const std::string dir = test::make_temp_dir("hmcsm-mods");
  Fixture fixture(dir);
  const std::string id = fixture.create_instance("mods");
  const std::string root = dir + "/mods";

  std::filesystem::create_directories(root + "/mods");
  std::filesystem::create_directories(root + "/plugins");
  write_zip(root + "/mods/sodium.jar",
            {{"fabric.mod.json",
              R"({"id":"sodium","name":"Sodium","version":"0.6.0","environment":"client"})"}});
  write_zip(root + "/plugins/essentials.jar",
            {{"plugin.yml", "name: Essentials\nversion: 1.0\nmain: a.B\n"}});
  hmcsm::write_file_atomic(root + "/mods/notes.txt", "ignored");

  const auto list = fixture.mods.list(id);
  CHECK_EQ(list.as_array().size(), static_cast<size_t>(2));
  bool saw_mod = false;
  bool saw_plugin = false;
  for (const auto& item : list.as_array()) {
    if (item.get_string("file_name") == "sodium.jar") {
      saw_mod = true;
      CHECK_EQ(item.get_string("kind"), std::string("mod"));
      CHECK(item.get_bool("enabled"));
      const auto* meta = item.find("metadata");
      CHECK(meta != nullptr);
      if (meta != nullptr) {
        CHECK_EQ(meta->get_string("name"), std::string("Sodium"));
        CHECK_EQ(meta->get_string("loader"), std::string("fabric"));
      }
      CHECK_EQ(item.get_string("sha256").size(), static_cast<size_t>(64));
    }
    if (item.get_string("file_name") == "essentials.jar") {
      saw_plugin = true;
      CHECK_EQ(item.get_string("kind"), std::string("plugin"));
    }
  }
  CHECK(saw_mod);
  CHECK(saw_plugin);

  const auto disabled = fixture.mods.toggle(id, "sodium.jar", false);
  CHECK(!disabled.get_bool("enabled"));
  CHECK_EQ(disabled.get_string("file_name"), std::string("sodium.jar.disabled"));
  CHECK(std::filesystem::exists(root + "/mods/sodium.jar.disabled"));
  const auto enabled = fixture.mods.toggle(id, "sodium.jar.disabled", true);
  CHECK(enabled.get_bool("enabled"));
  CHECK(std::filesystem::exists(root + "/mods/sodium.jar"));

  CHECK_THROWS_AS(fixture.mods.toggle(id, "../secret.jar", false), hmcsm::Error);
  fixture.mods.remove(id, "essentials.jar");
  CHECK(!std::filesystem::exists(root + "/plugins/essentials.jar"));
  test::remove_tree(dir);
}

TEST(mod_manager_install_from_file_url) {
  const std::string dir = test::make_temp_dir("hmcsm-mod-install");
  Fixture fixture(dir);
  const std::string id = fixture.create_instance("install");
  const std::string source = dir + "/source.jar";
  write_zip(source, {{"fabric.mod.json",
                      R"({"id":"lithium","name":"Lithium","version":"0.13"})"}});

  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("url", hmcsm::json::Value("file://" + source));
  spec.set("filename", hmcsm::json::Value("lithium.jar"));
  spec.set("kind", hmcsm::json::Value("mod"));
  const auto installed =
      fixture.mods.install(id, spec, nullptr, nullptr);
  CHECK_EQ(installed.get_string("file_name"), std::string("lithium.jar"));
  CHECK(installed.get_bool("enabled"));
  CHECK(std::filesystem::exists(dir + "/install/mods/lithium.jar"));
  const auto* meta = installed.find("metadata");
  CHECK(meta != nullptr && meta->get_string("name") == "Lithium");

  CHECK_THROWS_AS(fixture.mods.install(id, spec, nullptr, nullptr),
                  hmcsm::Error);
  spec.set("overwrite", hmcsm::json::Value(true));
  const auto replaced = fixture.mods.install(id, spec, nullptr, nullptr);
  CHECK_EQ(replaced.get_string("file_name"), std::string("lithium.jar"));
  test::remove_tree(dir);
}
