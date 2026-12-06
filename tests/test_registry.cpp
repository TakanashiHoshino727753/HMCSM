#include "core/common.h"
#include "core/instance_registry.h"
#include "core/logging.h"
#include "core/storage.h"
#include "test_framework.h"

namespace {

hmcsm::json::Value make_spec(const std::string& name,
                             const std::string& root_dir) {
  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("name", hmcsm::json::Value(name));
  spec.set("root_dir", hmcsm::json::Value(root_dir));
  return spec;
}

}  // namespace

TEST(registry_creates_allocates_ports_and_persists) {
  const std::string dir = test::make_temp_dir("hmcsm-registry");
  std::string first_id;
  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::InstanceRegistry registry(storage, logger);

    const auto first =
        registry.create(make_spec("alpha", dir + "/alpha"));
    CHECK_EQ(first.status, std::string("stopped"));
    CHECK_EQ(first.port, 25565);
    CHECK(first.id.rfind("inst_", 0) == 0);
    first_id = first.id;

    const auto second = registry.create(make_spec("beta", dir + "/beta"));
    CHECK_EQ(second.port, 25566);
    CHECK_EQ(registry.list().size(), static_cast<size_t>(2));

    CHECK_THROWS_AS(registry.create(make_spec("alpha", dir + "/alpha2")),
                    hmcsm::Error);

    registry.set_status(first_id, "starting");
    registry.set_status(first_id, "running");
    registry.set_status(first_id, "stopping");
    registry.set_status(first_id, "stopped");
    CHECK_THROWS_AS(registry.set_status(first_id, "running"), hmcsm::Error);

    const auto fixed = make_spec("gamma", dir + "/gamma");
    const auto instance = registry.create(fixed);
    CHECK_EQ(instance.port, 25567);
    registry.remove(instance.id);
    CHECK(!registry.get(instance.id).has_value());
  }

  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::InstanceRegistry registry(storage, logger);
    const auto list = registry.list();
    CHECK_EQ(list.size(), static_cast<size_t>(2));
    const auto restored = registry.get(first_id);
    CHECK(restored.has_value());
    CHECK_EQ(restored->name, std::string("alpha"));
    CHECK_EQ(restored->root_dir, dir + "/alpha");
  }
  test::remove_tree(dir);
}

TEST(registry_reconciles_stale_running_state) {
  const std::string dir = test::make_temp_dir("hmcsm-reconcile");
  std::string id;
  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::InstanceRegistry registry(storage, logger);
    const auto instance = registry.create(make_spec("svc", dir + "/svc"));
    id = instance.id;
    registry.set_status(id, "starting");
    registry.set_status(id, "running");
  }
  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::InstanceRegistry registry(storage, logger);
    CHECK_EQ(registry.require(id).status, std::string("running"));
    registry.reconcile_after_restart();
    const auto instance = registry.require(id);
    CHECK_EQ(instance.status, std::string("crashed"));
    CHECK_EQ(instance.crash_count, 1);
    CHECK_EQ(instance.pid, static_cast<int64_t>(0));
  }
  test::remove_tree(dir);
}
