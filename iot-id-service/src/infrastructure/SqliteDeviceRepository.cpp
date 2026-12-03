#include "infrastructure/SqliteDeviceRepository.h"

#include <filesystem>
#include <memory>
#include <stdexcept>

#include "domain/Device.h"
namespace iotid {
namespace {
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
std::string str(sqlite3_stmt* s, int column) {
  const unsigned char* t = sqlite3_column_text(s, column);
  return t ? reinterpret_cast<const char*>(t) : "";
}
void bind(sqlite3_stmt* s, int n, const std::string& value) {
  if (sqlite3_bind_text(s, n, value.c_str(), static_cast<int>(value.size()),
                        SQLITE_TRANSIENT) != SQLITE_OK)
    throw std::runtime_error("SQLite bind failed");
}
Statement prepare(sqlite3* db, const char* sql) {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
    throw std::runtime_error(std::string("SQLite prepare failed: ") +
                             sqlite3_errmsg(db));
  return Statement(stmt, sqlite3_finalize);
}
void done(sqlite3* db, sqlite3_stmt* s) {
  if (sqlite3_step(s) != SQLITE_DONE)
    throw std::runtime_error(std::string("SQLite execution failed: ") +
                             sqlite3_errmsg(db));
}
Device rowDevice(sqlite3_stmt* s) {
  Device d;
  d.iotId = str(s, 0);
  d.deviceUid = str(s, 1);
  d.type = str(s, 2);
  d.protocol = str(s, 3);
  d.owner = str(s, 4);
  d.accessKeyHash = str(s, 5);
  if (!parseState(str(s, 6), d.state))
    throw std::runtime_error("Invalid state stored in database");
  d.registeredAt = str(s, 7);
  d.lastConnectedAt = str(s, 8);
  d.stateChangedAt = str(s, 9);
  d.stateChangeReason = str(s, 10);
  return d;
}
const char* fields =
    "iot_id,device_uid,type,protocol,owner,access_key_hash,state,registered_at,"
    "last_connected_at,state_changed_at,state_change_reason";
}  // namespace
void SqliteDeviceRepository::exec(const char* sql) {
  char* err = nullptr;
  if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
    std::string msg = err ? err : "SQLite error";
    sqlite3_free(err);
    throw std::runtime_error(msg);
  }
}
SqliteDeviceRepository::SqliteDeviceRepository(const std::string& path) {
  const std::filesystem::path dbPath(path);
  if (dbPath.has_parent_path())
    std::filesystem::create_directories(dbPath.parent_path());
  if (sqlite3_open_v2(
          path.c_str(), &db_,
          SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
          nullptr) != SQLITE_OK) {
    std::string err =
        db_ ? sqlite3_errmsg(db_) : "Cannot allocate SQLite connection";
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    throw std::runtime_error("Cannot open database: " + err);
  }
  try {
    exec("PRAGMA foreign_keys=ON");
    exec("PRAGMA busy_timeout=1000");
    exec("PRAGMA journal_mode=WAL");
    exec("PRAGMA synchronous=FULL");
    auto v = prepare(db_, "PRAGMA user_version");
    if (sqlite3_step(v.get()) != SQLITE_ROW)
      throw std::runtime_error("Cannot read schema version");
    const int version = sqlite3_column_int(v.get(), 0);
    v.reset();
    if (version != 0 && version != 1 && version != 2)
      throw std::runtime_error("Unsupported database schema version");
    if (version == 0) {
      exec("BEGIN IMMEDIATE");
      try {
        exec(R"SQL(
                    CREATE TABLE IF NOT EXISTS devices (
                      iot_id TEXT PRIMARY KEY, device_uid TEXT NOT NULL UNIQUE,
                      type TEXT NOT NULL, protocol TEXT NOT NULL, owner TEXT NOT NULL,
                      access_key_hash TEXT NOT NULL,
                      state TEXT NOT NULL CHECK(state IN ('ACTIVE','SUSPENDED','BLOCKED','DELETED')),
                      registered_at TEXT NOT NULL, last_connected_at TEXT,
                      state_changed_at TEXT NOT NULL, state_change_reason TEXT NOT NULL DEFAULT ''
                    );
                    CREATE INDEX IF NOT EXISTS idx_devices_state ON devices(state);
                    CREATE TABLE IF NOT EXISTS device_events (
                      id INTEGER PRIMARY KEY AUTOINCREMENT,
                      iot_id TEXT, device_uid TEXT, operation TEXT NOT NULL,
                      previous_state TEXT, new_state TEXT,
                      reason TEXT NOT NULL DEFAULT '', actor TEXT NOT NULL,
                      result TEXT NOT NULL, created_at TEXT NOT NULL,
                      FOREIGN KEY(iot_id) REFERENCES devices(iot_id)
                    );
                    CREATE INDEX IF NOT EXISTS idx_events_iot_id ON device_events(iot_id);
                    PRAGMA user_version=1;
                )SQL");
        exec("COMMIT");
      } catch (...) {
        try {
          exec("ROLLBACK");
        } catch (...) {
        }
        throw;
      }
    }
    if (version < 2) {
      exec("BEGIN IMMEDIATE");
      try {
        exec(R"SQL(
                    CREATE TABLE IF NOT EXISTS mqtt_outbox (
                        id INTEGER PRIMARY KEY AUTOINCREMENT,
                        iot_id TEXT NOT NULL REFERENCES devices(iot_id),
                        payload BLOB NOT NULL,
                        created_at TEXT NOT NULL
                    );
                    CREATE INDEX IF NOT EXISTS idx_mqtt_outbox_iot_id ON mqtt_outbox(iot_id);
                    PRAGMA user_version=2;
                )SQL");
        exec("COMMIT");
      } catch (...) {
        try {
          exec("ROLLBACK");
        } catch (...) {
        }
        throw;
      }
    }
  } catch (...) {
    sqlite3_close(db_);
    db_ = nullptr;
    throw;
  }
}
SqliteDeviceRepository::~SqliteDeviceRepository() {
  if (db_) sqlite3_close(db_);
}
bool SqliteDeviceRepository::healthy() {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    auto s = prepare(db_, "SELECT 1");
    return sqlite3_step(s.get()) == SQLITE_ROW;
  } catch (...) {
    return false;
  }
}
bool SqliteDeviceRepository::recordMqttConnection(
    const std::string& id, const std::string& expectedKeyHash) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto s =
      prepare(db_,
              "UPDATE devices SET last_connected_at=? WHERE iot_id=? "
              "AND state='ACTIVE' AND protocol='mqtt' AND access_key_hash=?");
  bind(s.get(), 1, utcNow());
  bind(s.get(), 2, id);
  bind(s.get(), 3, expectedKeyHash);
  done(db_, s.get());
  return sqlite3_changes(db_) == 1;
}
void SqliteDeviceRepository::addEvent(
    const std::string& id, const std::string& uid, const std::string& operation,
    const std::string& before, const std::string& after,
    const std::string& reason, const std::string& actor,
    const std::string& result) {
  auto s = prepare(
      db_,
      "INSERT INTO "
      "device_events(iot_id,device_uid,operation,previous_state,new_state,"
      "reason,actor,result,created_at) VALUES(?,?,?,?,?,?,?,?,?)");
  if (id.empty())
    sqlite3_bind_null(s.get(), 1);
  else
    bind(s.get(), 1, id);
  if (uid.empty())
    sqlite3_bind_null(s.get(), 2);
  else
    bind(s.get(), 2, uid);
  bind(s.get(), 3, operation);
  if (before.empty())
    sqlite3_bind_null(s.get(), 4);
  else
    bind(s.get(), 4, before);
  if (after.empty())
    sqlite3_bind_null(s.get(), 5);
  else
    bind(s.get(), 5, after);
  bind(s.get(), 6, reason);
  bind(s.get(), 7, actor);
  bind(s.get(), 8, result);
  bind(s.get(), 9, utcNow());
  done(db_, s.get());
}
void SqliteDeviceRepository::recordFailure(const std::string& id,
                                           const std::string& uid,
                                           const std::string& action,
                                           const std::string& reason,
                                           const std::string& actor) {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    // Invalid iot_id values are kept only in device_uid so that FK never fails.
    auto s = prepare(db_, "SELECT 1 FROM devices WHERE iot_id=?");
    bind(s.get(), 1, id);
    const bool exists = !id.empty() && sqlite3_step(s.get()) == SQLITE_ROW;
    addEvent(exists ? id : "", uid.empty() ? (exists ? "" : id) : uid, action,
             "", "", reason, actor, "DENIED");
  } catch (...) { /* Logging must not hide the original error. */
  }
}
Status SqliteDeviceRepository::insertDevice(const Device& d) {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    exec("BEGIN IMMEDIATE");
    try {
      auto s =
          prepare(db_,
                  "INSERT INTO "
                  "devices(iot_id,device_uid,type,protocol,owner,access_key_"
                  "hash,state,registered_at,last_connected_at,state_changed_at,"
                  "state_change_reason) VALUES(?,?,?,?,?,?,?,?,NULL,?,?)");
      bind(s.get(), 1, d.iotId);
      bind(s.get(), 2, d.deviceUid);
      bind(s.get(), 3, d.type);
      bind(s.get(), 4, d.protocol);
      bind(s.get(), 5, d.owner);
      bind(s.get(), 6, d.accessKeyHash);
      bind(s.get(), 7, stateName(d.state));
      bind(s.get(), 8, d.registeredAt);
      bind(s.get(), 9, d.stateChangedAt);
      bind(s.get(), 10, d.stateChangeReason);
      int rc = sqlite3_step(s.get());
      if (rc != SQLITE_DONE) {
        int code = sqlite3_extended_errcode(db_);
        exec("ROLLBACK");
        if ((code & 0xff) == SQLITE_CONSTRAINT)
          return {ErrorCode::Conflict, "Device UID already registered"};
        return {ErrorCode::Storage, "Database insert failed"};
      }
      s.reset();
      addEvent(d.iotId, d.deviceUid, "REGISTER", "", stateName(d.state),
               "Successful registration", "device", "SUCCESS");
      exec("COMMIT");
    } catch (...) {
      try {
        exec("ROLLBACK");
      } catch (...) {
      }
      throw;
    }
    return {};
  } catch (const std::exception& e) {
    return {ErrorCode::Storage, e.what()};
  }
}
std::optional<Device> SqliteDeviceRepository::getUnlocked(
    const std::string& id) {
  auto s = prepare(
      db_, (std::string("SELECT ") + fields + " FROM devices WHERE iot_id=?")
               .c_str());
  bind(s.get(), 1, id);
  int rc = sqlite3_step(s.get());
  if (rc == SQLITE_ROW) return rowDevice(s.get());
  if (rc == SQLITE_DONE) return std::nullopt;
  throw std::runtime_error("SQLite select failed");
}
std::optional<Device> SqliteDeviceRepository::getDevice(const std::string& id) {
  std::lock_guard<std::mutex> lock(mutex_);
  return getUnlocked(id);
}
Change SqliteDeviceRepository::changeState(const std::string& id,
                                           DeviceAction action,
                                           const std::string& reason) {
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    exec("BEGIN IMMEDIATE");
    try {
      auto maybe = getUnlocked(id);
      if (!maybe) {
        exec("ROLLBACK");
        return {{ErrorCode::NotFound, "Device not found"}, {}, ""};
      }
      auto d = *maybe;
      const auto previous = stateName(d.state);
      DeviceState to;
      Status allowed = nextState(d.state, action, to);
      if (!allowed) {
        exec("ROLLBACK");
        return {allowed, {}, previous};
      }
      auto s = prepare(
          db_,
          "UPDATE devices SET state=?,state_changed_at=?,state_change_reason=? "
          "WHERE iot_id=? AND state=?");
      const auto now = utcNow();
      bind(s.get(), 1, stateName(to));
      bind(s.get(), 2, now);
      bind(s.get(), 3, reason);
      bind(s.get(), 4, id);
      bind(s.get(), 5, previous);
      done(db_, s.get());
      if (sqlite3_changes(db_) != 1)
        throw std::runtime_error("Concurrent state change detected");
      s.reset();
      // Queued measurements of a revoked device must never be forwarded later.
      if (to != DeviceState::Active) {
        auto drop = prepare(db_, "DELETE FROM mqtt_outbox WHERE iot_id=?");
        bind(drop.get(), 1, id);
        done(db_, drop.get());
      }
      addEvent(id, d.deviceUid, actionName(action), previous, stateName(to),
               reason, "admin", "SUCCESS");
      exec("COMMIT");
      d.state = to;
      d.stateChangedAt = now;
      d.stateChangeReason = reason;
      return {{}, d, previous};
    } catch (...) {
      try {
        exec("ROLLBACK");
      } catch (...) {
      }
      throw;
    }
  } catch (const std::exception& e) {
    return {{ErrorCode::Storage, e.what()}, {}, ""};
  }
}
std::vector<Device> SqliteDeviceRepository::listDevices(
    int limit, int offset, const std::string& state) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::string sql = std::string("SELECT ") + fields + " FROM devices ";
  if (!state.empty()) sql += "WHERE state=? ";
  sql += "ORDER BY registered_at DESC,iot_id DESC LIMIT ? OFFSET ?";
  auto s = prepare(db_, sql.c_str());
  int n = 1;
  if (!state.empty()) bind(s.get(), n++, state);
  sqlite3_bind_int(s.get(), n++, limit);
  sqlite3_bind_int(s.get(), n, offset);
  std::vector<Device> out;
  int rc = SQLITE_OK;
  while ((rc = sqlite3_step(s.get())) == SQLITE_ROW)
    out.push_back(rowDevice(s.get()));
  if (rc != SQLITE_DONE) throw std::runtime_error("SQLite list devices failed");
  return out;
}
std::vector<Event> SqliteDeviceRepository::listEvents(int limit, int offset,
                                                      const std::string& id) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::string sql =
      "SELECT "
      "id,iot_id,device_uid,operation,previous_state,new_state,reason,actor,"
      "result,created_at FROM device_events ";
  if (!id.empty()) sql += "WHERE iot_id=? ";
  sql += "ORDER BY id DESC LIMIT ? OFFSET ?";
  auto s = prepare(db_, sql.c_str());
  int n = 1;
  if (!id.empty()) bind(s.get(), n++, id);
  sqlite3_bind_int(s.get(), n++, limit);
  sqlite3_bind_int(s.get(), n, offset);
  std::vector<Event> out;
  int rc = SQLITE_OK;
  while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) {
    Event e;
    e.id = sqlite3_column_int64(s.get(), 0);
    e.iotId = str(s.get(), 1);
    e.deviceUid = str(s.get(), 2);
    e.operation = str(s.get(), 3);
    e.previousState = str(s.get(), 4);
    e.newState = str(s.get(), 5);
    e.reason = str(s.get(), 6);
    e.actor = str(s.get(), 7);
    e.result = str(s.get(), 8);
    e.createdAt = str(s.get(), 9);
    out.push_back(std::move(e));
  }
  if (rc != SQLITE_DONE) throw std::runtime_error("SQLite list events failed");
  return out;
}
}  // namespace iotid

namespace iotid {
Status SqliteDeviceRepository::enqueueTelemetry(const std::string& id,
                                                const std::string& payload) {
  if (payload.empty() || payload.size() > 65536)
    return {ErrorCode::Invalid, "Telemetry payload must be 1..65536 bytes"};
  std::lock_guard<std::mutex> lock(mutex_);
  try {
    exec("BEGIN IMMEDIATE");
    try {
      auto lookup =
          prepare(db_, "SELECT protocol,state FROM devices WHERE iot_id=?");
      bind(lookup.get(), 1, id);
      if (sqlite3_step(lookup.get()) != SQLITE_ROW ||
          str(lookup.get(), 0) != "mqtt" || str(lookup.get(), 1) != "ACTIVE") {
        exec("ROLLBACK");
        return {ErrorCode::Unauthorized,
                "Device not registered for MQTT or not ACTIVE"};
      }
      lookup.reset();
      auto count = prepare(db_, "SELECT count(*) FROM mqtt_outbox");
      if (sqlite3_step(count.get()) != SQLITE_ROW)
        throw std::runtime_error("Cannot count MQTT outbox");
      if (sqlite3_column_int64(count.get(), 0) >= 10000) {
        exec("ROLLBACK");
        return {ErrorCode::Storage, "MQTT outbox is full"};
      }
      count.reset();
      auto stmt = prepare(
          db_,
          "INSERT INTO mqtt_outbox(iot_id,payload,created_at) VALUES(?,?,?)");
      bind(stmt.get(), 1, id);
      if (sqlite3_bind_blob(stmt.get(), 2, payload.data(),
                            static_cast<int>(payload.size()),
                            SQLITE_TRANSIENT) != SQLITE_OK)
        throw std::runtime_error("Cannot bind telemetry payload");
      bind(stmt.get(), 3, utcNow());
      done(db_, stmt.get());
      stmt.reset();
      exec("COMMIT");
      return {};
    } catch (...) {
      try {
        exec("ROLLBACK");
      } catch (...) {
      }
      throw;
    }
  } catch (const std::exception& e) {
    return {ErrorCode::Storage, e.what()};
  }
}
std::optional<PendingTelemetry> SqliteDeviceRepository::nextTelemetry() {
  std::lock_guard<std::mutex> lock(mutex_);
  auto stmt = prepare(db_, R"SQL(
        SELECT o.id,o.iot_id,o.payload FROM mqtt_outbox o
        JOIN devices d ON d.iot_id=o.iot_id
        WHERE d.state='ACTIVE' AND d.protocol='mqtt'
        ORDER BY o.id LIMIT 1
    )SQL");
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_DONE) return std::nullopt;
  if (rc != SQLITE_ROW) throw std::runtime_error("Failed to read MQTT outbox");
  PendingTelemetry item;
  item.id = sqlite3_column_int64(stmt.get(), 0);
  item.iotId = str(stmt.get(), 1);
  const auto* bytes =
      static_cast<const char*>(sqlite3_column_blob(stmt.get(), 2));
  const int count = sqlite3_column_bytes(stmt.get(), 2);
  if (count > 0 && bytes)
    item.payload.assign(bytes, static_cast<size_t>(count));
  return item;
}
void SqliteDeviceRepository::acknowledgeTelemetry(long long id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto stmt = prepare(db_, "DELETE FROM mqtt_outbox WHERE id=?");
  if (sqlite3_bind_int64(stmt.get(), 1, id) != SQLITE_OK)
    throw std::runtime_error("Failed to bind MQTT outbox id");
  done(db_, stmt.get());
}
}  // namespace iotid
