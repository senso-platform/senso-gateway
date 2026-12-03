#include "status.h"

#include <chrono>
#include <regex>
#include <stdexcept>

#include "ids/Json.h"

int64_t StatusNow() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

bool HeartbeatReady(const GatewayHeartbeat& heartbeat, int64_t now) {
  return heartbeat.ready && heartbeat.updated_ms >= 0 &&
         heartbeat.updated_ms <= now && now - heartbeat.updated_ms <= 15000;
}

std::string StatusMessage(const std::string& gateway, const std::string& boot,
                          const std::string& state, int64_t now) {
  if (!std::regex_match(gateway, std::regex("[a-z0-9-]{3,64}")) ||
      !std::regex_match(boot, std::regex("[A-Za-z0-9_-]{8,64}")) ||
      (state != "ONLINE" && state != "DEGRADED" && state != "OFFLINE") ||
      now < 0) {
    throw std::invalid_argument("Invalid gateway status");
  }
  auto envelope = ids::object();
  auto string = [](json_object* obj, const char* key, const std::string& val) {
    ids::put(obj, key, json_object_new_string(val.c_str()));
  };
  ids::put(envelope.get(), "schemaVersion", json_object_new_int(1));
  string(envelope.get(), "messageId", ids::uuid7(now));
  string(envelope.get(), "gatewayId", gateway);
  string(envelope.get(), "type", "GATEWAY_STATUS");
  string(envelope.get(), "sentAt", ids::utc(now));
  string(envelope.get(), "bootId", boot);
  ids::put(envelope.get(), "signature", nullptr);
  auto payload = ids::object();
  string(payload.get(), "state", state);
  ids::put(envelope.get(), "payload", payload.release());
  return ids::dump(envelope.get());
}
