#include <chrono>
#include <string>
#include <thread>

#include "core/common.h"
#include "core/json.h"
#include "core/kernel.h"
#include "test_framework.h"

namespace {

bool is_hex(const std::string& s) {
  for (char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return !s.empty();
}

int error_code_of(const std::function<void()>& fn) {
  try {
    fn();
  } catch (const hmcsm::Error& e) {
    return e.code();
  } catch (...) {
    return -1;
  }
  return 0;
}

}  // namespace

TEST(pairing_create_exchange_verify_revoke) {
  const std::string dir = test::make_temp_dir("hmcsm-pair");
  hmcsm::Kernel kernel(dir);
  kernel.set_console_log_level(hmcsm::LogLevel::Warn);

  const auto created = kernel.pairing_create("phone", 600);
  const std::string code = created.get_string("code");
  CHECK_EQ(code.size(), static_cast<size_t>(8));
  static const char* kAlphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
  for (char c : code) {
    CHECK(std::string(kAlphabet).find(c) != std::string::npos);
  }
  CHECK_EQ(created.get_int("ttl_seconds"), static_cast<int64_t>(600));
  CHECK(created.get_int("expires_at") > hmcsm::now_ms());
  CHECK_EQ(created.get_string("device_name"), std::string("phone"));

  const auto exchanged = kernel.pairing_exchange(code, "phone");
  const std::string token = exchanged.get_string("token");
  const std::string device_id = exchanged.get_string("device_id");
  CHECK_EQ(token.size(), static_cast<size_t>(48));
  CHECK(is_hex(token));
  CHECK(!device_id.empty());

  CHECK_EQ(kernel.verify_device_token(token), device_id);
  CHECK(kernel.verify_device_token("not-a-real-token").empty());

  // 配对码一次性：再次兑换应失败。
  CHECK_EQ(error_code_of([&] { kernel.pairing_exchange(code, "phone"); }),
           hmcsm::kErrConflict);

  const auto devices = kernel.pairing_devices();
  CHECK_EQ(devices.size(), static_cast<size_t>(1));
  CHECK_EQ(devices[0].get_string("device_id"), device_id);
  CHECK_EQ(devices[0].get_string("name"), std::string("phone"));
  CHECK(devices[0].get_bool("trusted"));
  CHECK(!devices[0].get_bool("revoked"));

  kernel.pairing_revoke(device_id);
  CHECK(kernel.verify_device_token(token).empty());

  // 吊销后仍可列出，但 revoked 为 true。
  const auto after = kernel.pairing_devices();
  CHECK_EQ(after.size(), static_cast<size_t>(1));
  CHECK(after[0].get_bool("revoked"));

  test::remove_tree(dir);
}

TEST(pairing_rejects_invalid_inputs) {
  const std::string dir = test::make_temp_dir("hmcsm-pair2");
  hmcsm::Kernel kernel(dir);
  kernel.set_console_log_level(hmcsm::LogLevel::Warn);

  // 未知配对码。
  CHECK_EQ(error_code_of([&] {
    kernel.pairing_exchange("ZZZZZZZZ", "x");
  }), hmcsm::kErrNotFound);

  // TTL 非法。
  CHECK_EQ(error_code_of([&] { kernel.pairing_create("x", 0); }),
           hmcsm::kErrInvalidArgument);
  CHECK_EQ(error_code_of([&] { kernel.pairing_create("x", 4000); }),
           hmcsm::kErrInvalidArgument);

  // 吊销不存在的设备。
  CHECK_EQ(error_code_of([&] { kernel.pairing_revoke("dev_does_not_exist"); }),
           hmcsm::kErrNotFound);

  test::remove_tree(dir);
}

TEST(pairing_code_expires) {
  const std::string dir = test::make_temp_dir("hmcsm-pair3");
  hmcsm::Kernel kernel(dir);
  kernel.set_console_log_level(hmcsm::LogLevel::Warn);

  const auto created = kernel.pairing_create("ephemeral", 1);
  const std::string code = created.get_string("code");
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  CHECK_EQ(error_code_of([&] {
    kernel.pairing_exchange(code, "ephemeral");
  }), hmcsm::kErrConflict);

  test::remove_tree(dir);
}
