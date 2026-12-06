#include "core/common.h"
#include "core/source.h"
#include "test_framework.h"

TEST(source_parses_paper_builds) {
  const std::string json = R"({
    "builds": [
      {"build": 10, "downloads": {"application":
        {"name": "paper-1.20.4-10.jar", "sha256": "aa", "size": 10}}},
      {"build": 12, "downloads": {"application":
        {"name": "paper-1.20.4-12.jar", "sha256": "bb", "size": 12}}}
    ]
  })";
  const auto latest =
      hmcsm::SourceRegistry::parse_paper_builds(json, "1.20.4", "");
  CHECK_EQ(latest.build, std::string("12"));
  CHECK_EQ(latest.file_name, std::string("paper-1.20.4-12.jar"));
  CHECK_EQ(latest.sha256, std::string("bb"));
  CHECK_EQ(latest.size, static_cast<int64_t>(12));
  CHECK_EQ(latest.url,
           std::string("https://api.papermc.io/v2/projects/paper/versions/"
                       "1.20.4/builds/12/downloads/paper-1.20.4-12.jar"));

  const auto pinned =
      hmcsm::SourceRegistry::parse_paper_builds(json, "1.20.4", "10");
  CHECK_EQ(pinned.build, std::string("10"));
  CHECK_EQ(pinned.sha256, std::string("aa"));

  CHECK_THROWS_AS(
      (hmcsm::SourceRegistry::parse_paper_builds(json, "1.20.4", "99")),
      hmcsm::Error);
}

TEST(source_parses_paper_fill_v3) {
  const std::string json = R"([
    {"id": 231, "channel": "STABLE", "downloads": {"server:default": {
      "name": "paper-1.21.4-231.jar",
      "size": 100,
      "url": "https://fill-data.example/231.jar",
      "checksums": {"sha256": "11"}}}},
    {"id": 232, "channel": "STABLE", "downloads": {"server:default": {
      "name": "paper-1.21.4-232.jar",
      "size": 200,
      "url": "https://fill-data.example/232.jar",
      "checksums": {"sha256": "22"}}}}
  ])";
  const auto latest =
      hmcsm::SourceRegistry::parse_paper_builds(json, "1.21.4", "");
  CHECK_EQ(latest.build, std::string("232"));
  CHECK_EQ(latest.url, std::string("https://fill-data.example/232.jar"));
  CHECK_EQ(latest.sha256, std::string("22"));
  CHECK_EQ(latest.size, static_cast<int64_t>(200));

  const auto pinned =
      hmcsm::SourceRegistry::parse_paper_builds(json, "1.21.4", "231");
  CHECK_EQ(pinned.build, std::string("231"));
  CHECK_EQ(pinned.file_name, std::string("paper-1.21.4-231.jar"));

  const auto project = hmcsm::SourceRegistry::parse_paper_project(
      R"({"versions": [{"version": {"id": "26.3"}}, {"version": {"id": "26.2"}}]})");
  CHECK_EQ(project.version, std::string("26.3"));
}

TEST(source_parses_paper_project_and_adoptium) {
  const auto project = hmcsm::SourceRegistry::parse_paper_project(
      R"({"versions": ["1.20.4", "1.21.1"]})");
  CHECK_EQ(project.version, std::string("1.21.1"));

  const std::string json = R"([
    {"binary": {"package": {
       "name": "OpenJDK21U-jdk_x64_linux_hotspot_21.0.5_11.tar.gz",
       "link": "https://example.com/jdk.tar.gz",
       "size": 123,
       "checksum": "cc"}},
     "release": {"version": "21.0.5+11"}}
  ])";
  const auto adoptium =
      hmcsm::SourceRegistry::parse_adoptium_assets(json, 21);
  CHECK_EQ(adoptium.source, std::string("adoptium"));
  CHECK_EQ(adoptium.version, std::string("21.0.5+11"));
  CHECK_EQ(adoptium.url, std::string("https://example.com/jdk.tar.gz"));
  CHECK_EQ(adoptium.sha256, std::string("cc"));

  CHECK_THROWS_AS(
      hmcsm::SourceRegistry::parse_adoptium_assets("[]", 21), hmcsm::Error);
}
