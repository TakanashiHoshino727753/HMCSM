#include "core/source.h"

#include <algorithm>
#include <cstdlib>

#include "core/common.h"

namespace hmcsm {

json::Value ResolvedSource::to_json() const {
  json::Value value = json::Value::object();
  value.set("source", json::Value(source));
  value.set("version", json::Value(version));
  value.set("build", json::Value(build));
  value.set("file_name", json::Value(file_name));
  value.set("url", json::Value(url));
  value.set("sha256", json::Value(sha256));
  value.set("size", json::Value(size));
  return value;
}

ResolvedSource SourceRegistry::parse_paper_project(const std::string& json) {
  const json::Value value = json::Value::parse(json);
  const json::Value* versions = value.find("versions");
  if (versions == nullptr || !versions->is_array() ||
      versions->as_array().empty()) {
    throw_error(kErrNetwork, "paper project response has no versions");
  }
  ResolvedSource resolved;
  resolved.source = "paper";
  // Fill v3 返回对象数组且最新在前；旧版 v2 返回字符串数组且最新在后。
  const auto& first = versions->as_array().front();
  if (first.is_string()) {
    resolved.version = versions->as_array().back().as_string();
  } else {
    const json::Value* version = first.find("version");
    resolved.version = version != nullptr ? version->get_string("id") : "";
    if (resolved.version.empty()) {
      throw_error(kErrNetwork, "paper version response has no id");
    }
  }
  return resolved;
}

ResolvedSource SourceRegistry::parse_paper_builds(
    const std::string& json, const std::string& mc_version,
    const std::string& requested_build) {
  const json::Value value = json::Value::parse(json);
  int requested = 0;
  if (!requested_build.empty() && requested_build != "latest") {
    try {
      requested = std::stoi(requested_build);
    } catch (const std::exception&) {
      throw Error(kErrInvalidArgument,
                  "invalid paper build number: " + requested_build);
    }
  }

  const json::Value* selected = nullptr;
  int best_build = -1;
  bool best_stable = false;

  if (value.is_array()) {
    // PaperMC Fill v3：数组按构建倒序，downloads 内含 server 构建与校验和。
    for (const auto& item : value.as_array()) {
      if (!item.is_object()) continue;
      const int build = static_cast<int>(item.get_int("id", 0));
      if (build <= 0) continue;
      const json::Value* downloads = item.find("downloads");
      if (downloads == nullptr || !downloads->is_object()) continue;
      const json::Value* artifact = nullptr;
      if (downloads->contains("server:default")) {
        artifact = downloads->find("server:default");
      } else {
        for (const auto& [key, entry] : downloads->as_object()) {
          if (key.rfind("server", 0) == 0) {
            artifact = &entry;
            break;
          }
        }
      }
      if (artifact == nullptr || artifact->get_string("url").empty()) continue;
      if (requested > 0) {
        if (build == requested) {
          selected = &item;
          best_build = build;
          break;
        }
        continue;
      }
      const std::string channel = item.get_string("channel", "STABLE");
      const bool stable = channel == "STABLE" || channel == "DEFAULT";
      if (best_build < 0 || (stable && !best_stable) ||
          (stable == best_stable && build > best_build)) {
        selected = &item;
        best_build = build;
        best_stable = stable;
      }
    }
  } else {
    // 旧版 v2 兼容：{"builds":[{build, downloads.application}]}
    const json::Value* builds = value.find("builds");
    if (builds == nullptr || !builds->is_array() || builds->as_array().empty()) {
      throw_error(kErrNetwork, "paper builds response is empty");
    }
    for (const auto& item : builds->as_array()) {
      if (!item.is_object()) continue;
      const int build = static_cast<int>(item.get_int("build", 0));
      const json::Value* downloads = item.find("downloads");
      const json::Value* application =
          downloads != nullptr ? downloads->find("application") : nullptr;
      if (application == nullptr) continue;
      if (requested > 0) {
        if (build == requested) {
          selected = &item;
          best_build = build;
          break;
        }
        continue;
      }
      if (build > best_build) {
        best_build = build;
        selected = &item;
      }
    }
  }

  if (selected == nullptr) {
    throw_error(kErrNotFound, requested > 0
                                  ? "paper build not found: " +
                                        std::to_string(requested)
                                  : "paper build has no downloadable artifact");
  }

  ResolvedSource resolved;
  resolved.source = "paper";
  resolved.version = mc_version;
  resolved.build = std::to_string(best_build);

  if (value.is_array()) {
    const json::Value* downloads = selected->find("downloads");
    const json::Value* artifact = nullptr;
    if (downloads->contains("server:default")) {
      artifact = downloads->find("server:default");
    } else {
      for (const auto& [key, entry] : downloads->as_object()) {
        if (key.rfind("server", 0) == 0) {
          artifact = &entry;
          break;
        }
      }
    }
    resolved.file_name = artifact->get_string("name");
    resolved.url = artifact->get_string("url");
    resolved.size = artifact->get_int("size", 0);
    const json::Value* checksums = artifact->find("checksums");
    if (checksums != nullptr) {
      resolved.sha256 = checksums->get_string("sha256");
    }
  } else {
    const auto& application = selected->find("downloads")->find("application");
    resolved.file_name = application->get_string("name");
    resolved.sha256 = application->get_string("sha256");
    resolved.size = application->get_int("size", 0);
    resolved.url = "https://api.papermc.io/v2/projects/paper/versions/" +
                   resolved.version + "/builds/" + resolved.build +
                   "/downloads/" + resolved.file_name;
  }

  if (resolved.file_name.empty()) {
    resolved.file_name =
        "paper-" + resolved.version + "-" + resolved.build + ".jar";
  }
  return resolved;
}

ResolvedSource SourceRegistry::parse_adoptium_assets(const std::string& json,
                                                     int java_major) {
  const json::Value value = json::Value::parse(json);
  if (!value.is_array()) {
    throw_error(kErrNetwork, "adoptium response is not an array");
  }
  for (const auto& asset : value.as_array()) {
    if (!asset.is_object()) continue;
    const json::Value* binary = asset.find("binary");
    if (binary == nullptr) continue;
    const json::Value* package = binary->find("package");
    if (package == nullptr) continue;
    const std::string link = package->get_string("link");
    if (link.empty()) continue;
    ResolvedSource resolved;
    resolved.source = "adoptium";
    resolved.version =
        asset.find("release") != nullptr
            ? asset.find("release")->get_string("version")
            : std::to_string(java_major);
    resolved.file_name = package->get_string("name");
    resolved.url = link;
    resolved.sha256 = package->get_string("checksum");
    resolved.size = package->get_int("size", 0);
    return resolved;
  }
  throw_error(kErrNotFound, "adoptium package not found for Java " +
                                std::to_string(java_major));
}

ResolvedSource SourceRegistry::resolve(const SourceQuery& query) {
  if (query.source == "paper" || query.source.empty()) {
    std::string version = query.mc_version;
    if (version.empty()) {
      const auto project =
          http_.get("https://fill.papermc.io/v3/projects/paper/versions");
      version = parse_paper_project(project.body).version;
    }
    const std::string url =
        "https://fill.papermc.io/v3/projects/paper/versions/" + version +
        "/builds";
    const auto response = http_.get(url);
    return parse_paper_builds(response.body, version, query.build);
  }
  if (query.source == "adoptium") {
    const std::string url =
        "https://api.adoptium.net/v3/assets/latest/" +
        std::to_string(query.java_major) + "/hotspot?architecture=" + query.arch +
        "&image_type=jdk&os=" + query.os + "&vendor=eclipse";
    const auto response = http_.get(url);
    return parse_adoptium_assets(response.body, query.java_major);
  }
  throw_error(kErrInvalidArgument, "unknown download source: " + query.source);
}

}  // namespace hmcsm
