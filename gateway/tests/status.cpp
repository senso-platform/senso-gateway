#include "status.h"

#include <iostream>
#include <stdexcept>

int main() {
  Outbox box(":memory:");
  if (box.ReadHeartbeat()) return 1;
  GatewayHeartbeat hb{"gw-lab-main", "boot-test-1234", 100000, true};
  box.WriteHeartbeat(hb);
  auto read = box.ReadHeartbeat();
  if (!read || read->gateway_id != hb.gateway_id ||
      read->boot_id != hb.boot_id || !HeartbeatReady(*read, 115000) ||
      HeartbeatReady(*read, 115001) || HeartbeatReady(*read, 99999))
    return 2;
  hb.ready = false;
  box.WriteHeartbeat(hb);
  if (HeartbeatReady(*box.ReadHeartbeat(), 100000)) return 3;
  for (const auto* state : {"ONLINE", "DEGRADED", "OFFLINE"}) {
    std::cout << StatusMessage(hb.gateway_id, hb.boot_id, state, StatusNow())
              << '\n';
  }
  try {
    StatusMessage(hb.gateway_id, hb.boot_id, "UNKNOWN", StatusNow());
    return 4;
  } catch (const std::invalid_argument&) {
  }
}
