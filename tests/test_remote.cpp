#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

#include "core/common.h"
#include "core/http.h"
#include "core/json.h"
#include "core/kernel.h"
#include "test_framework.h"

namespace {

hmcsm::HttpResponse call(hmcsm::HttpClient& http, const std::string& method,
                         const std::string& url, const std::string& body = {}) {
  return http.request(method, url, body,
                      {"Authorization: Bearer test-token"}, 10);
}

}  // namespace

TEST(remote_api_health_auth_and_instance_flow) {
  const std::string dir = test::make_temp_dir("hmcsm-remote");
  std::filesystem::create_directories(dir + "/webui");
  hmcsm::write_file_atomic(dir + "/webui/index.html",
                           "<html><body>HMCSM test ui</body></html>");
  hmcsm::Kernel kernel(dir);

  hmcsm::json::Value spec = hmcsm::json::Value::object();
  spec.set("listen", hmcsm::json::Value("127.0.0.1:0"));
  spec.set("token", hmcsm::json::Value("test-token"));
  spec.set("webui", hmcsm::json::Value(dir + "/webui"));
  spec.set("static", hmcsm::json::Value(true));
  const auto started = kernel.start_remote(spec);
  const int port = static_cast<int>(started.get_int("port"));
  CHECK(port > 0);
  const std::string base = "http://127.0.0.1:" + std::to_string(port);

  hmcsm::HttpClient http;
  const auto health = http.request("GET", base + "/api/v1/health", {}, {}, 10);
  CHECK_EQ(health.status, 200L);
  CHECK(hmcsm::json::Value::parse(health.body).get_string("status") == "ok");

  const auto unauthorized =
      http.request("GET", base + "/api/v1/instances", {}, {}, 10);
  CHECK_EQ(unauthorized.status, 401L);

  const auto empty = call(http, "GET", base + "/api/v1/instances");
  CHECK_EQ(empty.status, 200L);
  CHECK(hmcsm::json::Value::parse(empty.body).as_array().empty());

  hmcsm::json::Value create = hmcsm::json::Value::object();
  create.set("name", hmcsm::json::Value("remote"));
  create.set("root_dir", hmcsm::json::Value(dir + "/remote"));
  hmcsm::json::Value command = hmcsm::json::Value::array();
  command.push_back(hmcsm::json::Value("/bin/sh"));
  command.push_back(hmcsm::json::Value("-c"));
  command.push_back(hmcsm::json::Value("sleep 30"));
  create.set("command", std::move(command));

  const auto created =
      call(http, "POST", base + "/api/v1/instances", create.dump());
  CHECK_EQ(created.status, 201L);
  const std::string id =
      hmcsm::json::Value::parse(created.body).get_string("id");
  CHECK(!id.empty());

  const auto fetched =
      call(http, "GET", base + "/api/v1/instances/" + id);
  CHECK_EQ(fetched.status, 200L);
  CHECK_EQ(hmcsm::json::Value::parse(fetched.body).get_string("name"),
           std::string("remote"));

  const auto started_instance =
      call(http, "POST", base + "/api/v1/instances/" + id + "/start", "{}");
  CHECK_EQ(started_instance.status, 200L);
  CHECK_EQ(hmcsm::json::Value::parse(started_instance.body).get_string("status"),
           std::string("running"));

  const auto console = call(http, "POST",
                            base + "/api/v1/instances/" + id + "/console",
                            R"({"line":"hello"})");
  CHECK_EQ(console.status, 200L);

  const auto metrics =
      call(http, "GET", base + "/api/v1/instances/" + id + "/metrics");
  CHECK_EQ(metrics.status, 200L);
  CHECK(hmcsm::json::Value::parse(metrics.body).get_string("instance_id") == id);

  const auto mods = call(http, "GET", base + "/api/v1/instances/" + id + "/mods");
  CHECK_EQ(mods.status, 200L);
  CHECK(hmcsm::json::Value::parse(mods.body).as_array().empty());

  const auto events = call(http, "GET", base + "/api/v1/events?since=0&limit=20");
  CHECK_EQ(events.status, 200L);
  CHECK(!hmcsm::json::Value::parse(events.body).as_array().empty());

  const auto watchdog = call(http, "GET", base + "/api/v1/watchdog");
  CHECK_EQ(watchdog.status, 200L);
  CHECK(hmcsm::json::Value::parse(watchdog.body).find("config") != nullptr);

  const auto system = call(http, "GET", base + "/api/v1/system/metrics");
  CHECK_EQ(system.status, 200L);
  CHECK(hmcsm::json::Value::parse(system.body).get_int("cpu_count") >= 1);

  const auto stopped = call(http, "POST",
                            base + "/api/v1/instances/" + id + "/stop",
                            R"({"force":true})");
  CHECK_EQ(stopped.status, 200L);
  CHECK_EQ(hmcsm::json::Value::parse(stopped.body).get_string("status"),
           std::string("stopped"));

  const auto index = http.request("GET", base + "/", {}, {}, 10);
  CHECK_EQ(index.status, 200L);
  CHECK(index.body.find("HMCSM test ui") != std::string::npos);

  const auto deleted =
      call(http, "DELETE", base + "/api/v1/instances/" + id);
  CHECK_EQ(deleted.status, 200L);

  const auto token_file = hmcsm::json::Value::parse(
      hmcsm::read_file_contents(dir + "/remote.json"));
  CHECK_EQ(token_file.get_string("token"), std::string("test-token"));
  kernel.stop_remote();
  test::remove_tree(dir);
}
