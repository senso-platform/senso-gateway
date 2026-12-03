#include <atomic>
#include <filesystem>
#include <functional>
#include <iostream>
#include <regex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "application/DeviceService.h"
#include "domain/Device.h"
#include "domain/LifecyclePolicy.h"
#include "infrastructure/CredentialManager.h"
#include "infrastructure/SqliteDeviceRepository.h"

using namespace iotid;
namespace fs = std::filesystem;

void require(bool ok, const std::string& message) {
  if (!ok) throw std::runtime_error(message);
}

struct TemporaryDirectory {
  fs::path path = fs::temp_directory_path() /
                  ("iotid-test-" + CredentialManager::randomSecret(10));
  TemporaryDirectory() { fs::create_directories(path); }
  ~TemporaryDirectory() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  TemporaryDirectory(const TemporaryDirectory&) = delete;
  TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

struct Fixture {
  TemporaryDirectory temp;
  SqliteDeviceRepository repository{(temp.path / "devices.db").string()};
  CredentialManager credentials{"register-secret-0123456789",
                                "admin-secret-0123456789"};
  DeviceService service{repository, credentials, "test-owner"};
};

Registration registerOne(DeviceService& service, const std::string& uid) {
  return service.registerDevice(
      {uid, "temperature_sensor", "mqtt", "register-secret-0123456789"});
}

void testLifecyclePolicy() {
  const DeviceState states[] = {DeviceState::Active, DeviceState::Suspended,
                                DeviceState::Blocked, DeviceState::Deleted};
  const DeviceAction actions[] = {DeviceAction::Suspend, DeviceAction::Resume,
                                  DeviceAction::Block, DeviceAction::Unblock,
                                  DeviceAction::Delete};
  int cases = 0;
  for (DeviceState from : states)
    for (DeviceAction action : actions) {
      DeviceState to = from;
      const Status s = nextState(from, action, to);
      bool allowed = false;
      DeviceState expected = from;
      if (from == DeviceState::Active && action == DeviceAction::Suspend) {
        allowed = true;
        expected = DeviceState::Suspended;
      }
      if (from == DeviceState::Active && action == DeviceAction::Block) {
        allowed = true;
        expected = DeviceState::Blocked;
      }
      if (from == DeviceState::Suspended && action == DeviceAction::Resume) {
        allowed = true;
        expected = DeviceState::Active;
      }
      if (from == DeviceState::Suspended && action == DeviceAction::Block) {
        allowed = true;
        expected = DeviceState::Blocked;
      }
      if (from == DeviceState::Blocked && action == DeviceAction::Unblock) {
        allowed = true;
        expected = DeviceState::Active;
      }
      if (from != DeviceState::Deleted && action == DeviceAction::Delete) {
        allowed = true;
        expected = DeviceState::Deleted;
      }
      require(static_cast<bool>(s) == allowed,
              "Incorrect transition permission: " + stateName(from) + " + " +
                  actionName(action));
      if (allowed)
        require(to == expected, "Incorrect target state");
      else
        require(s.code == ErrorCode::Conflict && to == from,
                "Denied action changed target state");
      ++cases;
    }
  require(cases == 20, "Incomplete lifecycle matrix");
  DeviceState result;
  require(parseState("ACTIVE", result) && result == DeviceState::Active,
          "parseState failed");
  require(!parseState("REVOKED", result), "Unknown state accepted");
}

void testCredentials() {
  CredentialManager manager("registration-token", "admin-token");
  require(manager.validRegistrationToken("registration-token"),
          "Registration token rejected");
  require(!manager.validRegistrationToken("registration-tokeX"),
          "Wrong registration token accepted");
  require(manager.validAdminToken("admin-token"), "Admin token rejected");
  require(!manager.validAdminToken("registration-token"),
          "Registration token accepted as admin token");
  const std::regex uuid(
      "^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$");
  require(std::regex_match(CredentialManager::newUuid(), uuid),
          "Generated UUID is not RFC4122 UUIDv4");
  auto key = CredentialManager::randomSecret(32);
  require(key.size() == 64, "Access key must be 32 bytes hex encoded");
  require(std::regex_match(key, std::regex("^[0-9a-f]{64}$")),
          "Access key contains invalid hex");
  auto hash = CredentialManager::sha256Hex(key);
  require(hash.size() == 64 && hash != key, "Invalid SHA256 value");
  require(CredentialManager::verifyHash(key, hash), "Correct key rejected");
  require(!CredentialManager::verifyHash("wrong", hash), "Wrong key accepted");
}

void testRegistrationAndStates() {
  Fixture f;
  require(f.service.ready(), "SQLite not ready");
  auto first = registerOne(f.service, "sensor-001");
  require(static_cast<bool>(first.status),
          "Registration failed: " + first.status.message);
  require(first.device.state == DeviceState::Active,
          "New device is not ACTIVE");
  require(first.device.owner == "test-owner", "Incorrect owner");
  require(first.device.iotId.size() == 36 && first.accessKey.size() == 64,
          "Invalid credentials format");
  require(first.device.accessKeyHash ==
              CredentialManager::sha256Hex(first.accessKey),
          "Wrong persisted key hash");
  auto dbDevice = f.repository.getDevice(first.device.iotId);
  require(dbDevice.has_value() && dbDevice->deviceUid == "sensor-001",
          "Device not stored in SQLite");
  require(dbDevice->accessKeyHash != first.accessKey,
          "Raw access key stored in SQLite");
  require(f.service.verifyDevice(first.device.iotId, first.accessKey).allowed,
          "Correct key denied");
  require(!f.service.verifyDevice(first.device.iotId, "wrong").allowed,
          "Wrong key accepted");
  require(!f.service
               .verifyDevice("00000000-0000-4000-8000-000000000000",
                             first.accessKey)
               .allowed,
          "Unknown device accepted");
  require(f.service.validAdminToken("admin-secret-0123456789"),
          "Admin auth failure");

  auto duplicate = registerOne(f.service, "sensor-001");
  require(duplicate.status.code == ErrorCode::Conflict,
          "Duplicate registration not rejected");
  auto invalid =
      f.service.registerDevice({"invalid uid", "temperature_sensor", "mqtt",
                                "register-secret-0123456789"});
  require(invalid.status.code == ErrorCode::Invalid,
          "Invalid device UID accepted");
  auto wrong = f.service.registerDevice(
      {"sensor-002", "temperature_sensor", "mqtt", "bad-token"});
  require(wrong.status.code == ErrorCode::Unauthorized,
          "Invalid registration token accepted");
  require(f.service.listDevices(100, 0, "").size() == 1,
          "Denied registrations wrote devices");

  auto modify = [&](DeviceAction action, DeviceState target) {
    auto changed =
        f.service.changeState(first.device.iotId, action, "test-reason");
    require(static_cast<bool>(changed.status),
            "Valid transition rejected: " + std::string(actionName(action)) +
                ": " + changed.status.message);
    require(changed.device.state == target, "Incorrect resulting state");
    auto stored = f.service.getDevice(first.device.iotId);
    require(stored.has_value() && stored->state == target,
            "New state not persisted");
    require(
        f.service.verifyDevice(first.device.iotId, first.accessKey).allowed ==
            (target == DeviceState::Active),
        "Access decision ignores state");
  };
  modify(DeviceAction::Suspend, DeviceState::Suspended);
  modify(DeviceAction::Resume, DeviceState::Active);
  modify(DeviceAction::Block, DeviceState::Blocked);
  modify(DeviceAction::Unblock, DeviceState::Active);
  modify(DeviceAction::Suspend, DeviceState::Suspended);
  modify(DeviceAction::Block, DeviceState::Blocked);
  modify(DeviceAction::Delete, DeviceState::Deleted);
  auto denied = f.service.changeState(first.device.iotId, DeviceAction::Resume,
                                      "must-reject");
  require(denied.status.code == ErrorCode::Conflict,
          "Resurrection of DELETED device allowed");
  auto missing = f.service.changeState("00000000-0000-4000-8000-000000000000",
                                       DeviceAction::Block, "test");
  require(missing.status.code == ErrorCode::NotFound,
          "Unknown device transition not rejected");
  auto invalidReason =
      f.service.changeState(first.device.iotId, DeviceAction::Delete, "");
  require(invalidReason.status.code == ErrorCode::Invalid,
          "Empty reason accepted");
  auto stored = f.service.getDevice(first.device.iotId);
  require(stored->state == DeviceState::Deleted,
          "Denied actions changed database state");
  require(
      registerOne(f.service, "sensor-001").status.code == ErrorCode::Conflict,
      "DELETED UID reused");

  auto events = f.service.listEvents(100, 0, first.device.iotId);
  int successes = 0, denials = 0;
  for (const Event& e : events) {
    if (e.result == "SUCCESS") ++successes;
    if (e.result == "DENIED") ++denials;
    require(e.reason.find(first.accessKey) == std::string::npos,
            "Access key leaked into audit record");
  }
  require(successes == 8,
          "Expected 1 registration + 7 state transitions, got " +
              std::to_string(successes));
  require(denials >= 1, "Denied transition not audited");
}

void testReopenPersistence() {
  TemporaryDirectory temp;
  const auto path = (temp.path / "store.db").string();
  std::string id;
  {
    SqliteDeviceRepository r(path);
    CredentialManager c("reg", "admin");
    DeviceService s(r, c, "owner");
    auto added =
        s.registerDevice({"persistent-001", "thermometer", "mqtt", "reg"});
    require(static_cast<bool>(added.status),
            "Cannot register persistent device");
    id = added.device.iotId;
    require(static_cast<bool>(
                s.changeState(id, DeviceAction::Block, "maintenance").status),
            "Cannot change persistent state");
  }
  {
    SqliteDeviceRepository r(path);
    auto stored = r.getDevice(id);
    require(stored.has_value() && stored->state == DeviceState::Blocked,
            "Data lost after reopening SQLite");
    auto events = r.listEvents(10, 0, id);
    require(events.size() == 2, "Audit events lost after SQLite restart");
    require(events.front().operation == "BLOCK", "Wrong restored event");
  }
}

void testParallelRegistrations() {
  Fixture f;
  constexpr int count = 12;
  std::atomic<int> success{0}, conflicts{0}, other{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < count; ++i) {
    threads.emplace_back([&] {
      auto result = registerOne(f.service, "same-uid");
      if (result.status.code == ErrorCode::None)
        ++success;
      else if (result.status.code == ErrorCode::Conflict)
        ++conflicts;
      else
        ++other;
    });
  }
  for (auto& t : threads) t.join();
  require(success == 1 && conflicts == count - 1 && other == 0,
          "Race created duplicate devices");
  require(f.repository.listDevices(100, 0, "").size() == 1,
          "Duplicate rows in SQLite");
}

void testMqttOutboxAndRevocation() {
  Fixture f;
  auto a = registerOne(f.service, "mqtt-001");
  require(static_cast<bool>(a.status), "Could not register MQTT device");
  const auto id = a.device.iotId;
  require(f.service.enqueueTelemetry(id, "").code == ErrorCode::Invalid,
          "Empty payload accepted");
  require(f.service.enqueueTelemetry(id, std::string(65537, 'x')).code ==
              ErrorCode::Invalid,
          "Oversize payload accepted");
  require(
      f.service.enqueueTelemetry("00000000-0000-4000-8000-000000000000", "abc")
              .code == ErrorCode::Unauthorized,
      "Unknown device accepted");
  auto b = f.service.registerDevice(
      {"http-001", "sensor", "http", "register-secret-0123456789"});
  require(static_cast<bool>(b.status), "Cannot register non-MQTT device");
  require(f.service.enqueueTelemetry(b.device.iotId, "abc").code ==
              ErrorCode::Unauthorized,
          "Non-MQTT device accepted");
  const std::string binary("\0\x01\xff", 3);
  require(static_cast<bool>(f.service.enqueueTelemetry(id, binary)),
          "Cannot enqueue binary payload");
  require(static_cast<bool>(f.service.enqueueTelemetry(id, "second")),
          "Cannot enqueue second payload");
  auto first = f.service.nextTelemetry();
  require(first && first->iotId == id && first->payload == binary,
          "Binary payload not preserved");
  f.service.acknowledgeTelemetry(first->id);
  auto next = f.service.nextTelemetry();
  require(next && next->payload == "second" && next->id > first->id,
          "FIFO ordering broken");
  require(
      static_cast<bool>(
          f.service.changeState(id, DeviceAction::Suspend, "testing").status),
      "Suspend failed");
  require(!f.service.nextTelemetry(), "Suspended device has pending data");
  require(f.service.enqueueTelemetry(id, "new").code == ErrorCode::Unauthorized,
          "Suspended device accepted data");
  require(
      static_cast<bool>(
          f.service.changeState(id, DeviceAction::Resume, "testing").status),
      "Resume failed");
  require(!f.service.nextTelemetry(), "Revoked data resurrected on resume");
  require(static_cast<bool>(f.service.enqueueTelemetry(id, "fresh")),
          "ACTIVE device rejected");
  auto fresh = f.service.nextTelemetry();
  require(fresh && fresh->payload == "fresh", "Fresh payload lost");
  require(static_cast<bool>(
              f.service.changeState(id, DeviceAction::Block, "testing").status),
          "Block failed");
  require(!f.service.nextTelemetry(), "Blocked device leaked queued data");
}

void testMqttOutboxReopenAndMigration() {
  TemporaryDirectory temp;
  const auto path = (temp.path / "outbox.db").string();
  std::string id;
  {
    SqliteDeviceRepository repo(path);
    CredentialManager credentials("reg", "admin");
    DeviceService service(repo, credentials, "owner");
    auto r = service.registerDevice({"durable-mqtt", "sensor", "mqtt", "reg"});
    require(static_cast<bool>(r.status), "Registration failed");
    id = r.device.iotId;
    require(static_cast<bool>(service.enqueueTelemetry(id, "pending")),
            "Queue insert failed");
  }
  {
    SqliteDeviceRepository repo(path);
    auto pending = repo.nextTelemetry();
    require(pending && pending->iotId == id && pending->payload == "pending",
            "MQTT queue lost on reopen");
    repo.acknowledgeTelemetry(pending->id);
    require(!repo.nextTelemetry(), "Acknowledged packet remains in queue");
  }
  // Reopening a version 1 database must migrate it automatically to v2.
  sqlite3* db = nullptr;
  require(sqlite3_open(path.c_str(), &db) == SQLITE_OK,
          "Cannot open raw SQLite test DB");
  char* error = nullptr;
  const int rc =
      sqlite3_exec(db, "DROP TABLE mqtt_outbox; PRAGMA user_version=1;",
                   nullptr, nullptr, &error);
  if (error) sqlite3_free(error);
  sqlite3_close(db);
  require(rc == SQLITE_OK, "Cannot prepare SQLite v1 migration case");
  {
    SqliteDeviceRepository repo(path);
    require(!repo.nextTelemetry(), "Outbox not created on v1 -> v2 migration");
    require(static_cast<bool>(repo.enqueueTelemetry(id, "after-migration")),
            "Migrated outbox not writable");
  }
}

int main() {
  const std::vector<std::pair<const char*, std::function<void()>>> cases = {
      {"Lifecycle transition matrix (20 cases)", testLifecyclePolicy},
      {"Credentials and UUID", testCredentials},
      {"Registration, keys, states, audit", testRegistrationAndStates},
      {"SQLite persistence after reopen", testReopenPersistence},
      {"Concurrent duplicate registration", testParallelRegistrations},
      {"MQTT outbox, revocation and binary data", testMqttOutboxAndRevocation},
      {"MQTT outbox persistence and schema migration",
       testMqttOutboxReopenAndMigration},
  };
  int failed = 0;
  for (const auto& item : cases) {
    try {
      item.second();
      std::cout << "[PASS] " << item.first << '\n';
    } catch (const std::exception& e) {
      ++failed;
      std::cerr << "[FAIL] " << item.first << ": " << e.what() << '\n';
    }
  }
  std::cout << cases.size() - failed << "/" << cases.size()
            << " groups passed\n";
  return failed == 0 ? 0 : 1;
}
