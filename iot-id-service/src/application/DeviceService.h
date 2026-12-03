#pragma once
#include "infrastructure/CredentialManager.h"
#include "infrastructure/SqliteDeviceRepository.h"
namespace iotid {
struct RegisterRequest {
  std::string uid, type, protocol, token;
};
struct AccessDecision {
  bool allowed = false;
  std::string reason;
};
class DeviceService {
 public:
  DeviceService(SqliteDeviceRepository& repository,
                const CredentialManager& credentials, std::string owner,
                std::string mqttHookToken = {});
  Registration registerDevice(const RegisterRequest& request);
  Change changeState(const std::string& iotId, DeviceAction action,
                     const std::string& reason);
  bool validMqttHookToken(const std::string& token) const;
  bool mqttPublishAllowed(const std::string& iotId, const std::string& topic);
  bool validAdminToken(const std::string& token) const;
  // Internal future MQTT integration point; never publish this as a public
  // endpoint. Called only by the authenticated broker CONNECT hook.
  bool authenticateMqttDevice(const std::string& iotId,
                              const std::string& accessKey);
  AccessDecision verifyDevice(const std::string& iotId,
                              const std::string& accessKey);
  std::optional<Device> getDevice(const std::string& iotId);
  std::vector<Device> listDevices(int limit, int offset,
                                  const std::string& state);
  std::vector<Event> listEvents(int limit, int offset,
                                const std::string& iotId);
  bool ready();
  Status enqueueTelemetry(const std::string& iotId, const std::string& payload);
  std::optional<PendingTelemetry> nextTelemetry();
  void acknowledgeTelemetry(long long id);
  void auditDenied(const std::string& id, const std::string& uid,
                   const std::string& action, const std::string& why,
                   const std::string& actor);

 private:
  SqliteDeviceRepository& repository_;
  const CredentialManager& credentials_;
  std::string owner_;
  std::string mqttHookToken_;
};
}  // namespace iotid
