#include "core/pairing.h"

#include <random>
#include <string>

#include "core/common.h"
#include "core/crypto.h"

namespace hmcsm {
namespace {

std::string random_hex(size_t bytes) {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.reserve(bytes * 2);
  for (size_t i = 0; i < bytes; ++i) {
    const uint64_t value = rng();
    out.push_back(hex[(value >> 4) & 0x0f]);
    out.push_back(hex[value & 0x0f]);
  }
  return out;
}

// 去掉易混淆字符 0/O/1/I/L。
std::string generate_pair_code() {
  static const char* alphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  std::string code;
  code.reserve(8);
  for (int i = 0; i < 8; ++i) {
    code.push_back(alphabet[rng() % 30]);
  }
  return code;
}

bool constant_time_equal(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    diff = static_cast<unsigned char>(diff | (a[i] ^ b[i]));
  }
  return diff == 0;
}

std::string normalize_code(std::string code) {
  for (auto& ch : code) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return code;
}

}  // namespace

PairingManager::PairingManager(Storage& storage, Logger& logger, EventBus& bus)
    : storage_(storage), logger_(logger), bus_(bus) {}

json::Value PairingManager::create_code(const std::string& device_name,
                                        int ttl_seconds) {
  if (ttl_seconds <= 0 || ttl_seconds > 3600) {
    throw_error(kErrInvalidArgument, "pairing ttl must be in (0, 3600]");
  }
  const int64_t now = now_ms();
  storage_.purge_expired_pairings(now);

  std::string code;
  std::string code_hash;
  for (int attempt = 0; attempt < 10; ++attempt) {
    code = generate_pair_code();
    code_hash = sha256_bytes(code);
    if (!storage_.get_pairing(code_hash).has_value()) break;
  }
  storage_.save_pairing(code_hash, device_name, now,
                        now + static_cast<int64_t>(ttl_seconds) * 1000);

  json::Value value = json::Value::object();
  value.set("code", json::Value(code));
  value.set("expires_at",
            json::Value(now + static_cast<int64_t>(ttl_seconds) * 1000));
  value.set("ttl_seconds", json::Value(ttl_seconds));
  value.set("device_name", json::Value(device_name));
  value.set("pairing_url", json::Value("hmcsm://pair?code=" + code));
  logger_.log(LogLevel::Info, "pairing", "pairing code created", [&] {
    json::Value fields = json::Value::object();
    fields.set("ttl_seconds", json::Value(ttl_seconds));
    return fields;
  }());
  return value;
}

json::Value PairingManager::exchange(const std::string& code,
                                     const std::string& device_name) {
  const std::string normalized = normalize_code(code);
  if (normalized.empty()) {
    throw_error(kErrInvalidArgument, "pairing code is required");
  }
  const std::string code_hash = sha256_bytes(normalized);
  const auto record = storage_.get_pairing(code_hash);
  if (!record.has_value()) {
    throw_error(kErrNotFound, "pairing code not found");
  }
  const int64_t now = now_ms();
  if (record->get_int("expires_at") < now) {
    throw_error(kErrConflict, "pairing code expired");
  }
  if (record->get_string("status") != "pending") {
    throw_error(kErrConflict, "pairing code already used");
  }
  const std::string device_id = generate_id("dev");
  const std::string token = random_hex(24);
  const std::string token_hash = sha256_bytes(token);
  storage_.save_device(device_id, device_name, token_hash, now);
  storage_.consume_pairing(code_hash, device_id, now);
  storage_.touch_device(device_id, now);

  json::Value value = json::Value::object();
  value.set("device_id", json::Value(device_id));
  value.set("token", json::Value(token));
  value.set("name", json::Value(device_name));
  Event event;
  event.type = "device.paired";
  event.level = "info";
  json::Value payload = json::Value::object();
  payload.set("device_id", json::Value(device_id));
  payload.set("name", json::Value(device_name));
  event.payload = std::move(payload);
  bus_.publish(std::move(event));
  return value;
}

std::string PairingManager::verify_token(const std::string& token) {
  if (token.empty()) return {};
  const std::string token_hash = sha256_bytes(token);
  const auto device = storage_.get_device_by_token_hash(token_hash);
  if (!device.has_value()) return {};
  if (device->get_bool("revoked", false) ||
      !device->get_bool("trusted", false)) {
    return {};
  }
  const std::string device_id = device->get_string("device_id");
  const int64_t now = now_ms();
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = last_seen_cache_.find(device_id);
    if (it == last_seen_cache_.end() || now - it->second > 30000) {
      last_seen_cache_[device_id] = now;
      storage_.touch_device(device_id, now);
    }
  }
  return device_id;
}

std::vector<json::Value> PairingManager::list_devices() {
  return storage_.list_devices();
}

void PairingManager::revoke(const std::string& device_id) {
  if (device_id.empty()) {
    throw_error(kErrInvalidArgument, "device_id is required");
  }
  // 校验存在性：遍历列表找到该设备，避免静默成功。
  bool found = false;
  for (const auto& device : storage_.list_devices()) {
    if (constant_time_equal(device.get_string("device_id"), device_id)) {
      found = true;
      break;
    }
  }
  if (!found) throw_error(kErrNotFound, "device not found: " + device_id);
  storage_.revoke_device(device_id, now_ms());
  {
    std::lock_guard<std::mutex> lock(mu_);
    last_seen_cache_.erase(device_id);
  }
  Event event;
  event.type = "device.revoked";
  event.level = "warn";
  json::Value payload = json::Value::object();
  payload.set("device_id", json::Value(device_id));
  event.payload = std::move(payload);
  bus_.publish(std::move(event));
}

}  // namespace hmcsm
