#include "domain/LifecyclePolicy.h"
namespace iotid {
const char* actionName(DeviceAction a) {
  switch (a) {
    case DeviceAction::Suspend:
      return "SUSPEND";
    case DeviceAction::Resume:
      return "RESUME";
    case DeviceAction::Block:
      return "BLOCK";
    case DeviceAction::Unblock:
      return "UNBLOCK";
    case DeviceAction::Delete:
      return "DELETE";
  }
  return "UNKNOWN";
}
Status nextState(DeviceState from, DeviceAction a, DeviceState& to) {
  if (from == DeviceState::Active && a == DeviceAction::Suspend)
    to = DeviceState::Suspended;
  else if (from == DeviceState::Suspended && a == DeviceAction::Resume)
    to = DeviceState::Active;
  else if ((from == DeviceState::Active || from == DeviceState::Suspended) &&
           a == DeviceAction::Block)
    to = DeviceState::Blocked;
  else if (from == DeviceState::Blocked && a == DeviceAction::Unblock)
    to = DeviceState::Active;
  else if (from != DeviceState::Deleted && a == DeviceAction::Delete)
    to = DeviceState::Deleted;
  else
    return {ErrorCode::Conflict,
            "Action is not allowed from state " + stateName(from)};
  return {};
}
}  // namespace iotid
