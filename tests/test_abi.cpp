#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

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
