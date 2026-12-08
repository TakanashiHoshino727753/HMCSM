#include "core/diagnostics.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <system_error>
#include <vector>

#include "core/common.h"
#include "core/mod_manager.h"
#include "core/run_lock.h"

namespace hmcsm {

namespace fs = std::filesystem;

namespace {

constexpr int kMinMemoryMb = 1024;

std::string to_lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return text;
}

std::string trim(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return text.substr(begin, end - begin);
}

struct ScannedMod {
  std::string dir;
  std::string file_name;
  std::string mod_id;
  int64_t mtime = 0;
};

std::vector<ScannedMod> scan_enabled_mods(const Instance& instance) {
  std::vector<ScannedMod> mods;
  const std::pair<std::string, std::string> dirs[] = {
      {instance.root_dir + "/mods", "mod"},
      {instance.root_dir + "/plugins", "plugin"},
  };
  for (const auto& [directory, kind] : dirs) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) continue;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
      if (ec) break;
      if (!entry.is_regular_file()) continue;
      const std::string name = entry.path().filename().string();
      if (name.size() < 4 || name.compare(name.size() - 4, 4, ".jar") != 0) {
        continue;  // 仅统计启用中的 .jar，忽略 .jar.disabled
      }
      try {
        const ModMetadata meta =
            ModManager::inspect(entry.path().string(), kind);
        if (meta.mod_id.empty()) continue;
        const auto mtime = fs::last_write_time(entry.path(), ec);
        ScannedMod scanned;
        scanned.dir = directory;
        scanned.file_name = name;
        scanned.mod_id = meta.mod_id;
        scanned.mtime = ec ? 0
                           : static_cast<int64_t>(
                                 mtime.time_since_epoch().count());
        mods.push_back(std::move(scanned));
      } catch (const std::exception&) {
        // 损坏或不支持的 JAR 不参与依赖分析，交由用户排查。
      }
    }
  }
  return mods;
}

}  // namespace

json::Value DiagnosticFinding::to_json() const {
  json::Value value = json::Value::object();
  value.set("rule", json::Value(rule));
  value.set("severity", json::Value(severity));
  value.set("message", json::Value(message));
  value.set("fixable", json::Value(fixable));
  value.set("fixed", json::Value(fixed));
  value.set("details", details.is_object() || details.is_array()
                           ? details
                           : json::Value::object());
  return value;
}

Diagnostics::Diagnostics(InstanceRegistry& registry, Management& management,
                         Logger& logger, EventBus& bus, std::string data_dir)
    : registry_(registry),
      management_(management),
      logger_(logger),
      bus_(bus),
      data_dir_(std::move(data_dir)) {}

bool Diagnostics::eula_accepted(const std::string& content) {
  size_t start = 0;
  while (start <= content.size()) {
    const size_t end = content.find('\n', start);
    const std::string line =
        trim(content.substr(start, end == std::string::npos
                                       ? std::string::npos
                                       : end - start));
    if (to_lower(line) == "eula=true") return true;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return false;
}

std::string Diagnostics::run_lock_path(const std::string& instance_id) const {
  return data_dir_ + "/run/" + instance_id + ".lock";
}

std::vector<DiagnosticFinding> Diagnostics::collect(const Instance& instance) {
  std::vector<DiagnosticFinding> findings;

  // 1) EULA
  const std::string eula_path = instance.root_dir + "/eula.txt";
  bool accepted = false;
  std::error_code eula_ec;
  if (fs::exists(eula_path, eula_ec)) {
    try {
      accepted = eula_accepted(read_file_contents(eula_path));
    } catch (const std::exception&) {
      accepted = false;
    }
  }
  if (!accepted) {
    DiagnosticFinding finding;
    finding.rule = "eula_not_accepted";
    finding.severity = "error";
    finding.fixable = true;
    finding.message =
        fs::exists(eula_path, eula_ec)
            ? "eula.txt 存在但未接受 EULA，服务端会拒绝启动"
            : "缺少 eula.txt，服务端会拒绝启动";
    finding.details = json::Value::object();
    finding.details.set("path", json::Value(eula_path));
    findings.push_back(std::move(finding));
  }

  // 2) 堆内存下限
  if (instance.memory_mb < kMinMemoryMb) {
    DiagnosticFinding finding;
    finding.rule = "memory_below_minimum";
    finding.severity = "warning";
    finding.fixable = true;
    finding.message = "堆内存低于建议下限，可能导致 OOM 或启动失败";
    finding.details = json::Value::object();
    finding.details.set("current_mb", json::Value(instance.memory_mb));
    finding.details.set("recommended_mb", json::Value(kMinMemoryMb));
    findings.push_back(std::move(finding));
  }

  // 3) 遗留 PID 租约
  const std::string lock_path = run_lock_path(instance.id);
  std::error_code lock_ec;
  if (fs::exists(lock_path, lock_ec)) {
    const auto info = read_run_lock(lock_path);
    const bool stale = !info.has_value() || !validate_run_lock(*info);
    if (stale) {
      DiagnosticFinding finding;
      finding.rule = "stale_run_lock";
      finding.severity = "warning";
      finding.fixable = true;
      finding.message = "存在失效的 PID 租约，会干扰进程接管";
      finding.details = json::Value::object();
      finding.details.set("path", json::Value(lock_path));
      if (info.has_value()) {
        finding.details.set("pid", json::Value(static_cast<int64_t>(info->pid)));
      }
      findings.push_back(std::move(finding));
    }
  }

  // 4) 重复 Mod id（多个启用版本）
  auto mods = scan_enabled_mods(instance);
  std::map<std::string, std::vector<ScannedMod>> grouped;
  for (const auto& mod : mods) grouped[mod.mod_id].push_back(mod);
  for (const auto& [mod_id, entries] : grouped) {
    if (entries.size() < 2) continue;
    DiagnosticFinding finding;
    finding.rule = "duplicate_mod";
    finding.severity = "warning";
    finding.fixable = true;
    finding.message = "同一 Mod id 存在多个启用版本：" + mod_id;
    finding.details = json::Value::object();
    finding.details.set("mod_id", json::Value(mod_id));
    json::Value files = json::Value::array();
    for (const auto& entry : entries) {
      files.push_back(json::Value(entry.file_name));
    }
    finding.details.set("files", std::move(files));
    findings.push_back(std::move(finding));
  }

  return findings;
}

json::Value Diagnostics::scan(const std::string& instance_id) {
  const Instance instance = registry_.require(instance_id);
  json::Value list = json::Value::array();
  for (const auto& finding : collect(instance)) {
    list.push_back(finding.to_json());
  }
  return list;
}

void Diagnostics::fix_eula(const Instance& instance, DiagnosticFinding& finding) {
  write_file_atomic(instance.root_dir + "/eula.txt", "eula=true\n");
  finding.fixed = true;
}

void Diagnostics::fix_memory(const Instance& instance,
                             DiagnosticFinding& finding) {
  registry_.update_runtime(instance.id,
                           [](Instance& inst) { inst.memory_mb = kMinMemoryMb; });
  finding.fixed = true;
}

void Diagnostics::fix_stale_lock(const Instance& instance,
                                 DiagnosticFinding& finding) {
  const std::string lock_path = run_lock_path(instance.id);
  std::error_code ec;
  fs::remove(lock_path, ec);
  if (ec) {
    throw Error(kErrStorage, "failed to remove stale run lock: " + ec.message());
  }
  finding.fixed = true;
}

void Diagnostics::fix_duplicate_mod(const Instance& instance,
                                    DiagnosticFinding& finding) {
  auto mods = scan_enabled_mods(instance);
  std::map<std::string, std::vector<ScannedMod>> grouped;
  for (const auto& mod : mods) grouped[mod.mod_id].push_back(mod);
  const json::Value* mod_id_value = finding.details.find("mod_id");
  if (mod_id_value == nullptr) return;
  const std::string mod_id = mod_id_value->as_string();
  const auto it = grouped.find(mod_id);
  if (it == grouped.end() || it->second.size() < 2) {
    finding.fixed = true;
    return;
  }
  auto entries = it->second;
  // 保留最新版本（mtime 最大，其次文件名最大），其余重命名为 .jar.disabled。
  std::sort(entries.begin(), entries.end(),
            [](const ScannedMod& a, const ScannedMod& b) {
              if (a.mtime != b.mtime) return a.mtime > b.mtime;
              return a.file_name > b.file_name;
            });
  for (size_t i = 1; i < entries.size(); ++i) {
    const std::string source = entries[i].dir + "/" + entries[i].file_name;
    const std::string target = source + ".disabled";
    std::error_code ec;
    fs::rename(source, target, ec);
    if (ec) {
      throw Error(kErrStorage,
                  "failed to disable duplicate mod " + entries[i].file_name +
                      ": " + ec.message());
    }
  }
  finding.fixed = true;
}

json::Value Diagnostics::apply(const std::string& instance_id,
                               const std::string& rule) {
  management_.authorize("diagnostics.fix", instance_id,
                        rule.empty() ? "all" : rule);
  const Instance instance = registry_.require(instance_id);
  auto findings = collect(instance);

  json::Value applied = json::Value::array();
  bool matched = false;
  for (auto& finding : findings) {
    if (!rule.empty() && finding.rule == rule) matched = true;
    const bool selected = rule.empty() ? finding.fixable : finding.rule == rule;
    if (!selected) continue;
    if (!finding.fixable) {
      throw Error(kErrConflict, "diagnostic is not fixable: " + finding.rule);
    }
    if (finding.rule == "eula_not_accepted") {
      fix_eula(instance, finding);
    } else if (finding.rule == "memory_below_minimum") {
      fix_memory(instance, finding);
    } else if (finding.rule == "stale_run_lock") {
      fix_stale_lock(instance, finding);
    } else if (finding.rule == "duplicate_mod") {
      fix_duplicate_mod(instance, finding);
    } else {
      continue;
    }
    applied.push_back(json::Value(finding.rule));
  }

  if (!rule.empty() && !matched) {
    throw Error(kErrNotFound, "no matching diagnostic: " + rule);
  }

  // 修复后重新扫描（内存可能已被修改），返回剩余问题。
  const Instance refreshed = registry_.require(instance_id);
  json::Value remaining = json::Value::array();
  for (const auto& finding : collect(refreshed)) {
    remaining.push_back(finding.to_json());
  }

  const bool applied_any = !applied.as_array().empty();
  json::Value result = json::Value::object();
  result.set("applied", applied);
  result.set("findings", std::move(remaining));
  if (applied_any) {
    logger_.log(LogLevel::Info, "diagnostics", "applied diagnostics",
                [&] {
                  json::Value fields = json::Value::object();
                  fields.set("instance_id", json::Value(instance_id));
                  fields.set("rules", applied);
                  return fields;
                }());
    Event event;
    event.type = "diagnostics.fixed";
    event.instance_id = instance_id;
    event.level = "info";
    event.payload = json::Value::object();
    event.payload.set("applied", applied);
    bus_.publish(std::move(event));
  }
  return result;
}

}  // namespace hmcsm
