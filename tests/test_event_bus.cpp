#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "core/event_bus.h"
#include "test_framework.h"

TEST(event_bus_delivers_events_in_order) {
  hmcsm::EventBus bus;
  std::mutex mutex;
  std::condition_variable cv;
  std::vector<std::string> types;
  const uint64_t handle = bus.subscribe([&](const hmcsm::Event& event) {
    std::lock_guard<std::mutex> lock(mutex);
    types.push_back(event.type);
    cv.notify_all();
  });
  CHECK(handle != 0);

  for (const char* type : {"one", "two", "three"}) {
    hmcsm::Event event;
    event.type = type;
    bus.publish(std::move(event));
  }

  {
    std::unique_lock<std::mutex> lock(mutex);
    CHECK(cv.wait_for(lock, std::chrono::seconds(3),
                      [&] { return types.size() == 3; }));
  }
  CHECK_EQ(types.size(), static_cast<size_t>(3));
  CHECK_EQ(types[0], std::string("one"));
  CHECK_EQ(types[1], std::string("two"));
  CHECK_EQ(types[2], std::string("three"));

  bus.unsubscribe(handle);
  hmcsm::Event event;
  event.type = "ignored";
  bus.publish(std::move(event));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  std::lock_guard<std::mutex> lock(mutex);
  CHECK_EQ(types.size(), static_cast<size_t>(3));
}

TEST(event_bus_event_json_contains_identity) {
  hmcsm::Event event;
  event.type = "instance.started";
  event.instance_id = "inst_1";
  event.payload.set("pid", hmcsm::json::Value(42));
  const std::string text = event.dump_json();
  CHECK(text.find("\"type\":\"instance.started\"") != std::string::npos);
  CHECK(text.find("\"instance_id\":\"inst_1\"") != std::string::npos);
  CHECK(text.find("\"pid\":42") != std::string::npos);
}
