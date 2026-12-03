#include "domain/Device.h"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
namespace iotid {
std::string stateName(DeviceState s) {
  switch (s) {
    case DeviceState::Active:
      return "ACTIVE";
    case DeviceState::Suspended:
      return "SUSPENDED";
    case DeviceState::Blocked:
      return "BLOCKED";
    case DeviceState::Deleted:
      return "DELETED";
  }
  return "INVALID";
}
bool parseState(const std::string& n, DeviceState& out) {
  if (n == "ACTIVE")
    out = DeviceState::Active;
  else if (n == "SUSPENDED")
    out = DeviceState::Suspended;
  else if (n == "BLOCKED")
    out = DeviceState::Blocked;
  else if (n == "DELETED")
    out = DeviceState::Deleted;
  else
    return false;
  return true;
}
std::string utcNow() {
  using namespace std::chrono;
  auto now = system_clock::now();
  auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
  auto t = system_clock::to_time_t(now);
  std::tm utc{};
  gmtime_r(&t, &utc);
  std::ostringstream os;
  os << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.' << std::setfill('0')
     << std::setw(3) << ms.count() << 'Z';
  return os.str();
}
}  // namespace iotid
