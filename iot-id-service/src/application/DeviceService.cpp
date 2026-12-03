#include "application/DeviceService.h"

#include <openssl/crypto.h>

#include <regex>
namespace iotid {
DeviceService::DeviceService(SqliteDeviceRepository& r,
                             const CredentialManager& c, std::string owner,
                             std::string mqttHookToken)
    : repository_(r),
      credentials_(c),
      owner_(std::move(owner)),
      mqttHookToken_(std::move(mqttHookToken)) {}
namespace {
bool validId(const std::string& s) {
  if (s.size() < 1 || s.size() > 128) return false;
  for (unsigned char c : s) {
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' ||
          c == ':'))
      return false;
  }
  return true;
}
bool validText(const std::string& s, size_t maxlen) {
  if (s.empty() || s.size() > maxlen) return false;
  for (unsigned char c : s)
    if (c < 32 || c == 127) return false;
  return true;
}
}  // namespace
Registration DeviceService::registerDevice(const RegisterRequest& r) {
  if (!validId(r.uid) || !validText(r.type, 64) || !validText(r.protocol, 32) ||
      r.token.empty()) {
    auditDenied("", r.uid.substr(0, 128), "REGISTER",
                "Invalid registration fields", "device");
    return {
        {ErrorCode::Invalid, "Invalid or missing registration fields"}, {}, ""};
  }
  if (!credentials_.validRegistrationToken(r.token)) {
    auditDenied("", r.uid, "REGISTER", "Invalid registration token", "device");
    return {{ErrorCode::Unauthorized, "Invalid registration token"}, {}, ""};
  }
  try {
    Device d;
    d.iotId = CredentialManager::newUuid();
    d.deviceUid = r.uid;
    d.type = r.type;
    d.protocol = r.protocol;
    d.owner = owner_;
    d.state = DeviceState::Active;
    d.registeredAt = utcNow();
    d.stateChangedAt = d.registeredAt;
    d.stateChangeReason = "Successful registration";
    const auto key = CredentialManager::randomSecret(32);
    d.accessKeyHash = CredentialManager::sha256Hex(key);
    auto status = repository_.insertDevice(d);
    if (!status) {
      auditDenied("", r.uid, "REGISTER", status.message, "device");
      return {status, {}, ""};
    }
    return {{}, d, key};
  } catch (const std::exception&) {
    return {
        {ErrorCode::Internal, "Could not generate device credentials"}, {}, ""};
  }
}
Change DeviceService::changeState(const std::string& id, DeviceAction action,
                                  const std::string& reason) {
  if (!validText(reason, 256)) {
    auditDenied(id, "", actionName(action), "Invalid change reason", "admin");
    return {{ErrorCode::Invalid, "Reason must contain 1 to 256 characters"},
            {},
            ""};
  }
  auto changed = repository_.changeState(id, action, reason);
  if (!changed.status)
    auditDenied(id, "", actionName(action), changed.status.message, "admin");
  return changed;
}
bool DeviceService::validMqttHookToken(const std::string& token) const {
  return !mqttHookToken_.empty() && token.size() == mqttHookToken_.size() &&
         CRYPTO_memcmp(token.data(), mqttHookToken_.data(), token.size()) == 0;
}
bool DeviceService::mqttPublishAllowed(const std::string& id,
                                       const std::string& topic) {
  try {
    if (id.size() != 36 || topic != "devices/" + id + "/telemetry")
      return false;
    auto device = repository_.getDevice(id);
    return device && device->protocol == "mqtt" &&
           device->state == DeviceState::Active;
  } catch (...) {
    return false;
  }
}
bool DeviceService::validAdminToken(const std::string& t) const {
  return credentials_.validAdminToken(t);
}
AccessDecision DeviceService::verifyDevice(const std::string& id,
                                           const std::string& key) {
  try {
    if (key.empty() || key.size() > 256) return {false, "DENIED"};
    auto device = repository_.getDevice(id);
    if (!device) return {false, "DENIED"};
    const bool keyOk =
        CredentialManager::verifyHash(key, device->accessKeyHash);
    return keyOk && device->state == DeviceState::Active
               ? AccessDecision{true, "ALLOWED"}
               : AccessDecision{false, "DENIED"};
  } catch (...) {
    return {false, "DENIED"};  // fail closed on database failures
  }
}
bool DeviceService::authenticateMqttDevice(const std::string& id,
                                           const std::string& key) {
  try {
    if (key.empty() || key.size() > 256) return false;
    auto device = repository_.getDevice(id);
    if (!device || device->protocol != "mqtt" ||
        device->state != DeviceState::Active ||
        !CredentialManager::verifyHash(key, device->accessKeyHash)) {
      return false;
    }
    // Recheck state and credential hash in the same SQL update.
    return repository_.recordMqttConnection(id, device->accessKeyHash);
  } catch (...) {
    return false;
  }
}
std::optional<Device> DeviceService::getDevice(const std::string& id) {
  return repository_.getDevice(id);
}
std::vector<Device> DeviceService::listDevices(int l, int o,
                                               const std::string& s) {
  return repository_.listDevices(l, o, s);
}
std::vector<Event> DeviceService::listEvents(int l, int o,
                                             const std::string& id) {
  return repository_.listEvents(l, o, id);
}
bool DeviceService::ready() { return repository_.healthy(); }
Status DeviceService::enqueueTelemetry(const std::string& id,
                                       const std::string& payload) {
  return repository_.enqueueTelemetry(id, payload);
}
std::optional<PendingTelemetry> DeviceService::nextTelemetry() {
  return repository_.nextTelemetry();
}
void DeviceService::acknowledgeTelemetry(long long id) {
  repository_.acknowledgeTelemetry(id);
}
void DeviceService::auditDenied(const std::string& id, const std::string& uid,
                                const std::string& action,
                                const std::string& why,
                                const std::string& actor) {
  repository_.recordFailure(id, uid, action, why, actor);
}
}  // namespace iotid
