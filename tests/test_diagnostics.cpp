#include <zlib.h>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "core/common.h"
#include "core/diagnostics.h"
#include "core/json.h"
#include "core/kernel.h"
#include "core/run_lock.h"
#include "test_framework.h"

namespace {

namespace fs = std::filesystem;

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
  const uint32_t central_size =
      static_cast<uint32_t>(out.size()) - central_offset;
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

std::string create_instance(hmcsm::Kernel& kernel, const std::string& dir,
                            const std::string& name, int memory = 2048) {
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("name", hmcsm::json::Value(name));
  spec.set("root_dir", hmcsm::json::Value(dir + "/" + name));
  spec.set("memory", hmcsm::json::Value(memory));
  return kernel.create_instance(spec).get_string("id");
}

bool has_rule(const hmcsm::json::Value& array, const std::string& rule) {
  if (!array.is_array()) return false;
  for (const auto& item : array.as_array()) {
    if (item.get_string("rule") == rule) return true;
  }
  return false;
}

const hmcsm::json::Value* find_rule(const hmcsm::json::Value& array,
                                    const std::string& rule) {
  if (!array.is_array()) return nullptr;
  for (const auto& item : array.as_array()) {
    if (item.get_string("rule") == rule) return &item;
  }
  return nullptr;
}

bool applied_contains(const hmcsm::json::Value& result, const std::string& rule) {
  const auto* applied = result.find("applied");
  if (applied == nullptr || !applied->is_array()) return false;
  for (const auto& item : applied->as_array()) {
    if (item.as_string() == rule) return true;
  }
  return false;
}

}  // namespace

TEST(diagnostics_eula_helper_parses) {
  CHECK(hmcsm::Diagnostics::eula_accepted("eula=true\n"));
  CHECK(hmcsm::Diagnostics::eula_accepted("  EULA=TRUE  \r\n"));
  CHECK(hmcsm::Diagnostics::eula_accepted("# comment\neula=true"));
  CHECK(!hmcsm::Diagnostics::eula_accepted("eula=false"));
  CHECK(!hmcsm::Diagnostics::eula_accepted(""));
  CHECK(!hmcsm::Diagnostics::eula_accepted("noteula=true"));
}

TEST(diagnostics_eula_detected_and_fixed) {
  const std::string dir = test::make_temp_dir("hmcsm-doc-eula");
  {
    hmcsm::Kernel kernel(dir);
    kernel.set_console_log_level(hmcsm::LogLevel::Warn);
    const std::string id = create_instance(kernel, dir, "eula");

    const auto scan = kernel.instance_doctor(id);
    CHECK(has_rule(scan, "eula_not_accepted"));
    const auto* finding = find_rule(scan, "eula_not_accepted");
    CHECK(finding != nullptr && finding->get_bool("fixable"));

    const auto result = kernel.instance_doctor_fix(id, "eula_not_accepted");
    CHECK(applied_contains(result, "eula_not_accepted"));
    CHECK(fs::exists(dir + "/eula/eula.txt"));
    CHECK(hmcsm::Diagnostics::eula_accepted(
        hmcsm::read_file_contents(dir + "/eula/eula.txt")));

    const auto rescanned = kernel.instance_doctor(id);
    CHECK(!has_rule(rescanned, "eula_not_accepted"));
  }
  test::remove_tree(dir);
}

TEST(diagnostics_memory_below_minimum_fixed) {
  const std::string dir = test::make_temp_dir("hmcsm-doc-mem");
  {
    hmcsm::Kernel kernel(dir);
    kernel.set_console_log_level(hmcsm::LogLevel::Warn);
    const std::string id = create_instance(kernel, dir, "mem", 512);

    const auto scan = kernel.instance_doctor(id);
    CHECK(has_rule(scan, "memory_below_minimum"));

    const auto result = kernel.instance_doctor_fix(id, "memory_below_minimum");
    CHECK(applied_contains(result, "memory_below_minimum"));
    CHECK_EQ(kernel.get_instance(id).get_int("memory_mb"),
             static_cast<int64_t>(1024));
    CHECK(!has_rule(kernel.instance_doctor(id), "memory_below_minimum"));
  }
  test::remove_tree(dir);
}

TEST(diagnostics_stale_run_lock_fixed) {
  const std::string dir = test::make_temp_dir("hmcsm-doc-lock");
  {
    hmcsm::Kernel kernel(dir);
    kernel.set_console_log_level(hmcsm::LogLevel::Warn);
    const std::string id = create_instance(kernel, dir, "lock");

    hmcsm::RunLockInfo info;
    info.pid = 999999;  // 几乎不可能存在的进程
    info.start_jiffies = 1;
    info.kernel_pid = ::getpid();
    info.instance_id = id;
    const std::string lock_path = dir + "/run/" + id + ".lock";
    hmcsm::write_run_lock(lock_path, info);
    CHECK(fs::exists(lock_path));

    const auto scan = kernel.instance_doctor(id);
    CHECK(has_rule(scan, "stale_run_lock"));

    const auto result = kernel.instance_doctor_fix(id, "stale_run_lock");
    CHECK(applied_contains(result, "stale_run_lock"));
    CHECK(!fs::exists(lock_path));
  }
  test::remove_tree(dir);
}

TEST(diagnostics_duplicate_mod_fixed) {
  const std::string dir = test::make_temp_dir("hmcsm-doc-dup");
  {
    hmcsm::Kernel kernel(dir);
    kernel.set_console_log_level(hmcsm::LogLevel::Warn);
    const std::string id = create_instance(kernel, dir, "dup");
    const std::string mods = dir + "/dup/mods";
    fs::create_directories(mods);
    const std::string meta =
        R"({"id":"dupmod","name":"Dup Mod","version":"1.0.0"})";
    write_zip(mods + "/dupmod-1.0.0.jar", {{"fabric.mod.json", meta}});
    write_zip(mods + "/dupmod-1.1.0.jar", {{"fabric.mod.json", meta}});

    const auto scan = kernel.instance_doctor(id);
    CHECK(has_rule(scan, "duplicate_mod"));
    const auto* finding = find_rule(scan, "duplicate_mod");
    CHECK(finding != nullptr && finding->get_bool("fixable"));

    const auto result = kernel.instance_doctor_fix(id, "duplicate_mod");
    CHECK(applied_contains(result, "duplicate_mod"));
    int enabled = 0;
    int disabled = 0;
    for (const auto& entry : fs::directory_iterator(mods)) {
      const std::string name = entry.path().filename().string();
      if (name.size() >= 13 && name.compare(name.size() - 13, 13, ".jar.disabled") == 0) {
        ++disabled;
      } else if (name.size() >= 4 &&
                 name.compare(name.size() - 4, 4, ".jar") == 0) {
        ++enabled;
      }
    }
    CHECK_EQ(enabled, 1);
    CHECK_EQ(disabled, 1);
    CHECK(!has_rule(kernel.instance_doctor(id), "duplicate_mod"));
  }
  test::remove_tree(dir);
}

TEST(diagnostics_unknown_rule_conflicts) {
  const std::string dir = test::make_temp_dir("hmcsm-doc-missing");
  {
    hmcsm::Kernel kernel(dir);
    kernel.set_console_log_level(hmcsm::LogLevel::Warn);
    const std::string id = create_instance(kernel, dir, "missing");
    CHECK_THROWS_AS(kernel.instance_doctor_fix(id, "no_such_rule"), hmcsm::Error);
    CHECK_THROWS_AS(kernel.instance_doctor("inst_missing"), hmcsm::Error);
  }
  test::remove_tree(dir);
}

TEST(diagnostics_apply_all_fixes_everything) {
  const std::string dir = test::make_temp_dir("hmcsm-doc-all");
  {
    hmcsm::Kernel kernel(dir);
    kernel.set_console_log_level(hmcsm::LogLevel::Warn);
    const std::string id = create_instance(kernel, dir, "all", 256);

    const auto before = kernel.instance_doctor(id);
    CHECK(has_rule(before, "eula_not_accepted"));
    CHECK(has_rule(before, "memory_below_minimum"));

    const auto result = kernel.instance_doctor_fix(id, "");
    CHECK(applied_contains(result, "eula_not_accepted"));
    CHECK(applied_contains(result, "memory_below_minimum"));

    const auto after = kernel.instance_doctor(id);
    CHECK(after.as_array().empty());
  }
  test::remove_tree(dir);
}
