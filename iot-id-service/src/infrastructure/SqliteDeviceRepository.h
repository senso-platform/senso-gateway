#pragma once
#include <sqlite3.h>

#include <mutex>
#include <optional>
#include <vector>

#include "domain/Device.h"
#include "domain/LifecyclePolicy.h"
namespace iotid {
struct Event {
  long long id = 0;
  std::string iotId, deviceUid, operation, previousState, newState, reason,
      actor, result, createdAt;
};
struct PendingTelemetry {
  long long id = 0;
  std::string iotId;
  std::string payload;  // Binary-safe; MQTT payloads need not be JSON.
};
class SqliteDeviceRepository {
 public:
  explicit SqliteDeviceRepository(const std::string& databasePath);
  ~SqliteDeviceRepository();
  SqliteDeviceRepository(const SqliteDeviceRepository&) = delete;
  SqliteDeviceRepository& operator=(const SqliteDeviceRepository&) = delete;
  bool healthy();
  bool recordMqttConnection(const std::string& iotId,
                            const std::string& expectedKeyHash);
  Status insertDevice(const Device& device);
  Change changeState(const std::string& iotId, DeviceAction action,
                     const std::string& reason);
  std::optional<Device> getDevice(const std::string& iotId);
  std::vector<Device> listDevices(int limit, int offset,
                                  const std::string& state);
  std::vector<Event> listEvents(int limit, int offset,
                                const std::string& iotId);
  // Durable outbound queue. INSERT is atomic with the ACTIVE check.
  Status enqueueTelemetry(const std::string& iotId, const std::string& payload);
  std::optional<PendingTelemetry> nextTelemetry();
  void acknowledgeTelemetry(long long id);
  void recordFailure(const std::string& iotId, const std::string& uid,
                     const std::string& action, const std::string& reason,
                     const std::string& actor);

 private:
  sqlite3* db_ = nullptr;
  mutable std::mutex mutex_;
  void exec(const char* sql);
  void addEvent(const std::string& iotId, const std::string& uid,
                const std::string& action, const std::string& before,
                const std::string& after, const std::string& reason,
                const std::string& actor, const std::string& result);
  std::optional<Device> getUnlocked(const std::string& iotId);
};
}  // namespace iotid
