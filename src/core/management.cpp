#include "core/management.h"

#include "core/common.h"

namespace hmcsm {

const char* risk_level_name(RiskLevel level) {
  switch (level) {
    case RiskLevel::L0: return "L0";
    case RiskLevel::L1: return "L1";
    case RiskLevel::L2: return "L2";
    case RiskLevel::L3: return "L3";
    case RiskLevel::L4: return "L4";
  }
  return "L0";
}

Management::Management(Storage& storage, Logger& logger, EventBus& bus)
    : storage_(storage), logger_(logger), bus_(bus) {}

RiskLevel Management::risk_of(const std::string& action) {
  if (action == "instance.delete" || action == "instance.kill" ||
      action == "instance.attach" || action == "settings.write" ||
      action == "file.write" || action == "file.delete" ||
      action == "backup.create" || action == "mod.install" ||
      action == "mod.delete" || action == "mod.toggle" ||
      action == "player.whitelist_add" || action == "player.whitelist_remove" ||
      action == "player.op_add" || action == "player.op_remove" ||
      action == "player.ban" || action == "player.unban" ||
      action == "player.ban_ip" || action == "player.unban_ip" ||
      action == "diagnostics.fix" ||
      action == "device.revoke") {
    return RiskLevel::L2;
  }
  if (action == "backup.restore" || action == "plugin.install" ||
      action == "auth.token.change") {
    return RiskLevel::L3;
  }
  if (action == "file.delete_tree" || action == "instance.delete_data") {
    return RiskLevel::L4;
  }
  if (action == "download.submit" || action == "job.cancel") {
    return RiskLevel::L0;
  }
  return RiskLevel::L1;
}

void Management::authorize(const std::string& action,
                           const std::string& target,
                           const std::string& detail,
                           const std::string& actor) {
  const RiskLevel risk = risk_of(action);
  const std::string risk_name = risk_level_name(risk);
  if (risk == RiskLevel::L3 || risk == RiskLevel::L4) {
    storage_.audit(actor, action, target, "blocked",
                   risk_name + " requires approval; " + detail);
    logger_.log(LogLevel::Warn, "management", "sensitive action blocked", [&] {
      json::Value fields = json::Value::object();
      fields.set("action", json::Value(action));
      fields.set("target", json::Value(target));
      fields.set("risk", json::Value(risk_name));
      return fields;
    }());
    throw Error(kErrConflict,
                action + " requires approval (" + risk_name +
                    "); approval flow is not available yet");
  }
  storage_.audit(actor, action, target, "ok", risk_name + " " + detail);
  Event event;
  event.type = "audit.action";
  event.instance_id = target.rfind("inst_", 0) == 0 ? target : "";
  event.level = risk == RiskLevel::L2 ? "warn" : "info";
  event.payload = json::Value::object();
  event.payload.set("action", json::Value(action));
  event.payload.set("target", json::Value(target));
  event.payload.set("risk", json::Value(risk_name));
  event.payload.set("detail", json::Value(detail));
  bus_.publish(std::move(event));
}

}  // namespace hmcsm
