#pragma once
#include "domain/Device.h"
namespace iotid {
enum class DeviceAction { Suspend, Resume, Block, Unblock, Delete };
const char* actionName(DeviceAction action);
Status nextState(DeviceState from, DeviceAction action, DeviceState& to);
}  // namespace iotid
