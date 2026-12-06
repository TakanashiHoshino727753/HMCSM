#include <chrono>
#include <functional>
#include <thread>

#include "core/common.h"
#include "core/event_bus.h"
#include "core/job.h"
#include "core/logging.h"
#include "core/storage.h"
#include "test_framework.h"

namespace {

bool wait_until(const std::function<bool()>& predicate, int timeout_ms = 5000) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return predicate();
}

}  // namespace

TEST(job_runs_reports_progress_and_result) {
  const std::string dir = test::make_temp_dir("hmcsm-job");
  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::EventBus bus;
    hmcsm::JobCenter jobs(storage, logger, bus);

    const auto submitted = jobs.submit(
        "demo", "", "", 0, [](hmcsm::JobContext& ctx) {
          ctx.progress(0.4, "working");
          hmcsm::json::Value result = hmcsm::json::Value::object();
          result.set("value", hmcsm::json::Value(42));
          ctx.set_result(std::move(result));
          ctx.progress(1.0, "done");
        });
    const std::string id = submitted.get_string("id");
    CHECK(!id.empty());
    CHECK(wait_until([&] {
      return jobs.get(id).get_string("status") == "succeeded";
    }));
    const auto value = jobs.get(id);
    CHECK_EQ(value.get_string("status"), std::string("succeeded"));
    CHECK(value.find("result") != nullptr);
    if (value.find("result") != nullptr) {
      CHECK_EQ(value.find("result")->get_int("value"), static_cast<int64_t>(42));
    }
    CHECK_EQ(jobs.list().as_array().size(), static_cast<size_t>(1));
  }
  test::remove_tree(dir);
}

TEST(job_cancel_interrupts_running_task) {
  const std::string dir = test::make_temp_dir("hmcsm-job-cancel");
  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::EventBus bus;
    hmcsm::JobCenter jobs(storage, logger, bus);

    const auto submitted = jobs.submit(
        "slow", "", "", 0, [](hmcsm::JobContext& ctx) {
          for (int i = 0; i < 500; ++i) {
            ctx.check_cancel();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
          }
        });
    const std::string id = submitted.get_string("id");
    CHECK(wait_until(
        [&] { return jobs.get(id).get_string("status") == "running"; }));
    CHECK(jobs.cancel(id));
    CHECK(wait_until(
        [&] { return jobs.get(id).get_string("status") == "canceled"; }));
    CHECK(!jobs.cancel(id));
  }
  test::remove_tree(dir);
}

TEST(job_idempotency_key_deduplicates) {
  const std::string dir = test::make_temp_dir("hmcsm-job-idem");
  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::EventBus bus;
    hmcsm::JobCenter jobs(storage, logger, bus);

    const auto first = jobs.submit("demo", "", "idem-1", 0,
                                   [](hmcsm::JobContext&) {});
    const auto second = jobs.submit("demo", "", "idem-1", 0,
                                    [](hmcsm::JobContext&) {});
    CHECK_EQ(first.get_string("id"), second.get_string("id"));
    CHECK(wait_until([&] {
      return jobs.get(first.get_string("id")).get_string("status") ==
             "succeeded";
    }));
    const auto third = jobs.submit("demo", "", "idem-1", 0,
                                   [](hmcsm::JobContext&) {});
    CHECK_EQ(first.get_string("id"), third.get_string("id"));
  }
  test::remove_tree(dir);
}

TEST(job_recovers_interrupted_records) {
  const std::string dir = test::make_temp_dir("hmcsm-job-recover");
  {
    hmcsm::Logger logger(dir + "/logs", hmcsm::LogLevel::Error);
    hmcsm::Storage storage(dir + "/hmcsm.db");
    hmcsm::json::Value data = hmcsm::json::Value::object();
    data.set("id", hmcsm::json::Value("job_stale"));
    data.set("type", hmcsm::json::Value("download"));
    data.set("status", hmcsm::json::Value("running"));
    data.set("created_at", hmcsm::json::Value(hmcsm::now_ms()));
    storage.save_job("job_stale", "download", "", "running", "", data);

    hmcsm::EventBus bus;
    hmcsm::JobCenter jobs(storage, logger, bus);
    const auto recovered = jobs.get("job_stale");
    CHECK_EQ(recovered.get_string("status"), std::string("failed"));
    CHECK(recovered.get_string("error").find("interrupted") !=
          std::string::npos);
  }
  test::remove_tree(dir);
}
