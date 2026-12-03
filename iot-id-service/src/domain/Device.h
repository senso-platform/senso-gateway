#pragma once
#include <string>
namespace iotid {
enum class DeviceState { Active, Suspended, Blocked, Deleted };
std::string stateName(DeviceState state);
bool parseState(const std::string& name, DeviceState& state);
struct Device {
  std::string iotId, deviceUid, type, protocol, owner, accessKeyHash;
  DeviceState state = DeviceState::Active;
  std::string registeredAt, lastConnectedAt, stateChangedAt, stateChangeReason;
};
enum class ErrorCode {
  None,
  Invalid,
  Unauthorized,
  NotFound,
  Conflict,
  Storage,
  Internal
};
struct Status {
  ErrorCode code = ErrorCode::None;
  std::string message;
  explicit operator bool() const { return code == ErrorCode::None; }
};
struct Registration {
  Status status;
  Device device;
  std::string accessKey;
};
struct Change {
  Status status;
  Device device;
  std::string previousState;
};
std::string utcNow();
}  // namespace iotid
