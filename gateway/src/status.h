#ifndef SENSO_GATEWAY_STATUS_H_
#define SENSO_GATEWAY_STATUS_H_

#include <cstdint>
#include <string>

#include "outbox.h"

int64_t StatusNow();
bool HeartbeatReady(const GatewayHeartbeat& heartbeat, int64_t now);
std::string StatusMessage(const std::string& gateway, const std::string& boot,
                          const std::string& state, int64_t now);

#endif  // SENSO_GATEWAY_STATUS_H_
