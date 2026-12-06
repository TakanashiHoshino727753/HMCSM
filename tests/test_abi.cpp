#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "core/common.h"
#include "core/crypto.h"
#include "core/json.h"
#include "hmcsm/hmcsm.h"
#include "test_framework.h"

namespace {

struct StringDeleter {
  void operator()(char* value) const { hmcsm_string_free(value); }
};
using UniqueString = std::unique_ptr<char, StringDeleter>;

struct EventCounters {
  std::mutex mutex;
  std::map<std::string, int> counts;

  int count(const std::string& type) {
    std::lock_guard<std::mutex> lock(mutex);
    return counts[type];
  }
};

void on_event(const char* event_json, void* user_data) {
  auto* counters = static_cast<EventCounters*>(user_data);
  try {
    const auto value = hmcsm::json::Value::parse(event_json);
    const std::string type = value.get_string("type");
    std::lock_guard<std::mutex> lock(counters->mutex);
    counters->counts[type] += 1;
  } catch (...) {
  }
}

std::string status_of(hmcsm_kernel* kernel, const std::string& id) {
  UniqueString text(hmcsm_instance_status(kernel, id.c_str()));
  if (!text) return {};
  return hmcsm::json::Value::parse(text.get()).get_string("status");
}

hmcsm::json::Value instance_spec(const std::string& name,
                                 const std::string& root_dir,
                                 const std::vector<std::string>& command) {
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("name", hmcsm::json::Value(name));
  spec.set("root_dir", hmcsm::json::Value(root_dir));
  hmcsm::json::Value array = hmcsm::json::Value::array();
  for (const auto& part : command) array.push_back(hmcsm::json::Value(part));
  spec.set("command", std::move(array));
  return spec;
}

bool wait_until(const std::function<bool()>& predicate, int timeout_ms = 5000) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return predicate();
}

std::string wait_job(hmcsm_kernel* kernel, const std::string& job_id) {
  std::string status;
  wait_until(
      [&] {
        UniqueString text(hmcsm_job_get(kernel, job_id.c_str()));
        if (!text) return true;
        status = hmcsm::json::Value::parse(text.get()).get_string("status");
        return status == "succeeded" || status == "failed" ||
               status == "canceled";
      },
      20000);
  return status;
}

}  // namespace

TEST(abi_instance_lifecycle_integration) {
  const std::string dir = test::make_temp_dir("hmcsm-abi");
  hmcsm_kernel* kernel = hmcsm_kernel_create(dir.c_str());
  CHECK(kernel != nullptr);
  if (kernel == nullptr) {
    test::remove_tree(dir);
    return;
  }

  EventCounters counters;
  const uint64_t subscription = hmcsm_event_subscribe(kernel, on_event, &counters);
  CHECK(subscription != 0);

  const auto created = hmcsm_instance_create(
      kernel, instance_spec("service", dir + "/service",
                            {"/bin/sh", "-c",
                             "echo hello-from-instance; sleep 5"})
                  .dump()
                  .c_str());
  CHECK(created != nullptr);
  if (created == nullptr) {
    hmcsm_kernel_destroy(kernel);
    test::remove_tree(dir);
    return;
  }
  const auto created_json = hmcsm::json::Value::parse(created);
  hmcsm_string_free(created);
  const std::string id = created_json.get_string("id");
  CHECK(!id.empty());
  CHECK_EQ(created_json.get_string("status"), std::string("stopped"));

  CHECK_EQ(hmcsm_instance_start(kernel, id.c_str()), 0);
  CHECK(wait_until([&] { return status_of(kernel, id) == "running"; }));
  CHECK(wait_until([&] { return counters.count("instance.started") >= 1; }));

  bool saw_output = false;
  CHECK(wait_until([&] {
    UniqueString logs(hmcsm_instance_logs(kernel, id.c_str(), 50));
    if (!logs) return false;
    saw_output = std::string(logs.get()).find("hello-from-instance") !=
                 std::string::npos;
    return saw_output;
  }));
  CHECK(saw_output);

  CHECK_EQ(hmcsm_instance_stop(kernel, id.c_str(), 0), 0);
  CHECK(wait_until([&] { return status_of(kernel, id) == "stopped"; }));
  CHECK(wait_until([&] { return counters.count("instance.stopped") >= 1; }));

  UniqueString stopped(hmcsm_instance_status(kernel, id.c_str()));
  CHECK(stopped != nullptr);
  if (stopped != nullptr) {
    const auto value = hmcsm::json::Value::parse(stopped.get());
    CHECK_EQ(value.get_int("last_exit_code"), 143);
    CHECK_EQ(value.get_int("crash_count"), 0);
  }

  const auto crash_spec = instance_spec("crashy", dir + "/crashy",
                                        {"/bin/sh", "-c", "exit 3"});
  UniqueString crash_created(
      hmcsm_instance_create(kernel, crash_spec.dump().c_str()));
  CHECK(crash_created != nullptr);
  std::string crash_id;
  if (crash_created != nullptr) {
    crash_id = hmcsm::json::Value::parse(crash_created.get()).get_string("id");
  }
  CHECK_EQ(hmcsm_instance_start(kernel, crash_id.c_str()), 0);
  CHECK(wait_until([&] { return status_of(kernel, crash_id) == "crashed"; }));
  CHECK(wait_until([&] { return counters.count("instance.crashed") >= 1; }));

  UniqueString crash_status(hmcsm_instance_status(kernel, crash_id.c_str()));
  CHECK(crash_status != nullptr);
  if (crash_status != nullptr) {
    const auto value = hmcsm::json::Value::parse(crash_status.get());
    CHECK_EQ(value.get_int("last_exit_code"), 3);
    CHECK_EQ(value.get_int("crash_count"), 1);
  }

  CHECK_EQ(hmcsm_instance_delete(kernel, id.c_str()), 0);
  CHECK_EQ(hmcsm_instance_delete(kernel, crash_id.c_str()), 0);

  UniqueString list(hmcsm_instance_list(kernel));
  CHECK(list != nullptr);
  if (list != nullptr) {
    const auto value = hmcsm::json::Value::parse(list.get());
    CHECK_EQ(value.as_array().size(), static_cast<size_t>(0));
  }

  CHECK(hmcsm_instance_status(kernel, "inst_missing") == nullptr);
  CHECK_EQ(hmcsm_kernel_last_error_code(kernel), 2);

  hmcsm_event_unsubscribe(kernel, subscription);
  hmcsm_kernel_destroy(kernel);
  test::remove_tree(dir);
}

TEST(abi_console_send_reaches_instance_stdin) {
  const std::string dir = test::make_temp_dir("hmcsm-abi-stdin");
  hmcsm_kernel* kernel = hmcsm_kernel_create(dir.c_str());
  CHECK(kernel != nullptr);
  if (kernel == nullptr) {
    test::remove_tree(dir);
    return;
  }

  UniqueString created(hmcsm_instance_create(
      kernel, instance_spec("stdin", dir + "/stdin",
                            {"/bin/sh", "-c",
                             "read line; echo got:$line; sleep 2"})
                  .dump()
                  .c_str()));
  CHECK(created != nullptr);
  if (created == nullptr) {
    hmcsm_kernel_destroy(kernel);
    test::remove_tree(dir);
    return;
  }
  const std::string id = hmcsm::json::Value::parse(created.get()).get_string("id");
  CHECK_EQ(hmcsm_instance_start(kernel, id.c_str()), 0);
  CHECK(wait_until([&] { return status_of(kernel, id) == "running"; }));

  CHECK_EQ(hmcsm_instance_console_send(kernel, id.c_str(), "hello-stdin"), 0);
  bool saw_echo = false;
  CHECK(wait_until([&] {
    UniqueString logs(hmcsm_instance_logs(kernel, id.c_str(), 50));
    if (!logs) return false;
    saw_echo = std::string(logs.get()).find("got:hello-stdin") !=
               std::string::npos;
    return saw_echo;
  }));
  CHECK(saw_echo);

  CHECK_EQ(hmcsm_instance_stop(kernel, id.c_str(), 0), 0);
  CHECK(wait_until([&] { return status_of(kernel, id) == "stopped"; }));
  CHECK_EQ(hmcsm_instance_delete(kernel, id.c_str()), 0);
  hmcsm_kernel_destroy(kernel);
  test::remove_tree(dir);
}

TEST(abi_m1_settings_files_download_backup) {
  const std::string dir = test::make_temp_dir("hmcsm-abi-m1");
  hmcsm_kernel* kernel = hmcsm_kernel_create(dir.c_str());
  CHECK(kernel != nullptr);
  if (kernel == nullptr) {
    test::remove_tree(dir);
    return;
  }

  UniqueString created(hmcsm_instance_create(
      kernel, instance_spec("m1", dir + "/m1", {}).dump().c_str()));
  CHECK(created != nullptr);
  if (created == nullptr) {
    hmcsm_kernel_destroy(kernel);
    test::remove_tree(dir);
    return;
  }
  const std::string id = hmcsm::json::Value::parse(created.get()).get_string("id");

  // server.properties
  hmcsm::json::Value updates = hmcsm::json::Value::object();
  updates.set("motd", hmcsm::json::Value("Hello M1"));
  UniqueString properties(
      hmcsm_instance_properties_set(kernel, id.c_str(), updates.dump().c_str()));
  CHECK(properties != nullptr);
  if (properties != nullptr) {
    const auto value = hmcsm::json::Value::parse(properties.get());
    CHECK_EQ(value.get_string("motd"), std::string("Hello M1"));
  }

  // 文件服务
  CHECK_EQ(hmcsm_instance_file_write(kernel, id.c_str(), "notes.txt", "hello"),
           0);
  UniqueString files(hmcsm_instance_files(kernel, id.c_str(), ""));
  CHECK(files != nullptr);
  if (files != nullptr) {
    CHECK(std::string(files.get()).find("notes.txt") != std::string::npos);
  }
  UniqueString content(
      hmcsm_instance_file_read(kernel, id.c_str(), "notes.txt"));
  CHECK(content != nullptr);
  if (content != nullptr) {
    CHECK_EQ(std::string(content.get()), std::string("hello"));
  }
  CHECK_EQ(hmcsm_instance_file_delete(kernel, id.c_str(), "notes.txt"), 0);
  CHECK(hmcsm_instance_file_read(kernel, id.c_str(), "notes.txt") == nullptr);
  CHECK_EQ(hmcsm_kernel_last_error_code(kernel), hmcsm::kErrNotFound);

  // 下载 Job
  const std::string source_path = dir + "/source.bin";
  hmcsm::write_file_atomic(source_path, "download-payload");
  hmcsm::json::Value download = hmcsm::json::Value::object();
  download.set("url", hmcsm::json::Value("file://" + source_path));
  download.set("dest", hmcsm::json::Value(dir + "/out.bin"));
  download.set("sha256", hmcsm::json::Value(hmcsm::sha256_bytes("download-payload")));
  UniqueString job(hmcsm_download_submit(kernel, download.dump().c_str()));
  CHECK(job != nullptr);
  if (job != nullptr) {
    const std::string job_id =
        hmcsm::json::Value::parse(job.get()).get_string("id");
    CHECK_EQ(wait_job(kernel, job_id), std::string("succeeded"));
    CHECK_EQ(hmcsm::read_file_contents(dir + "/out.bin"),
             std::string("download-payload"));
  }

  // 备份 Job
  UniqueString backup(hmcsm_backup_create(kernel, id.c_str()));
  CHECK(backup != nullptr);
  if (backup != nullptr) {
    const std::string job_id =
        hmcsm::json::Value::parse(backup.get()).get_string("id");
    CHECK_EQ(wait_job(kernel, job_id), std::string("succeeded"));
    UniqueString list(hmcsm_backup_list(kernel, id.c_str()));
    CHECK(list != nullptr);
    if (list != nullptr) {
      CHECK_EQ(hmcsm::json::Value::parse(list.get()).as_array().size(),
               static_cast<size_t>(1));
    }
  }

  CHECK_EQ(hmcsm_instance_delete(kernel, id.c_str()), 0);
  hmcsm_kernel_destroy(kernel);
  test::remove_tree(dir);
}
