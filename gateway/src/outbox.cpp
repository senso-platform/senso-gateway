#include "outbox.h"

#include <sqlite3.h>

#include <memory>
#include <stdexcept>

namespace {
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
void Check(sqlite3* db, int result, int expected = SQLITE_OK) {
  if (result != expected)
    throw std::runtime_error(db ? sqlite3_errmsg(db) : sqlite3_errstr(result));
}
void Exec(sqlite3* db, const char* sql) {
  Check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}
Statement Prepare(sqlite3* db, const char* sql) {
  sqlite3_stmt* statement = nullptr;
  Check(db, sqlite3_prepare_v2(db, sql, -1, &statement, nullptr));
  return Statement(statement, sqlite3_finalize);
}
std::string Text(sqlite3_stmt* statement, int column) {
  const auto* text = sqlite3_column_text(statement, column);
  if (!text) throw std::runtime_error("Invalid outbox row");
  return std::string(reinterpret_cast<const char*>(text),
                     sqlite3_column_bytes(statement, column));
}
}  // namespace

Outbox::Outbox(const std::string& path) {
  try {
    Check(db_,
          sqlite3_open_v2(path.c_str(), &db_,
                          SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr));
    Check(db_, sqlite3_busy_timeout(db_, 5000));
    Exec(db_, "PRAGMA journal_mode=WAL");
    Exec(db_, "PRAGMA synchronous=FULL");
    Exec(db_,
         "CREATE TABLE IF NOT EXISTS platform_outbox("
         "id INTEGER PRIMARY KEY AUTOINCREMENT, topic TEXT NOT NULL, "
         "payload TEXT NOT NULL)");
    Exec(db_,
         "CREATE TABLE IF NOT EXISTS gateway_heartbeat("
         "id INTEGER PRIMARY KEY CHECK(id=1), gateway_id TEXT NOT NULL, "
         "boot_id TEXT NOT NULL, updated_ms INTEGER NOT NULL, ready INTEGER "
         "NOT NULL)");
  } catch (...) {
    if (db_) sqlite3_close(db_);
    throw;
  }
}
Outbox::~Outbox() { sqlite3_close(db_); }

void Outbox::Enqueue(const std::string& topic, const std::string& payload) {
  if (topic.empty() || payload.empty() || payload.size() > 256 * 1024) {
    throw std::runtime_error("Invalid outbox message");
  }
  // Count and insert in one SQLite statement; do not silently drop old rows.
  auto stmt = Prepare(db_,
                      "INSERT INTO platform_outbox(topic,payload) "
                      "SELECT ?,? WHERE (SELECT COUNT(*) FROM "
                      "platform_outbox) < 10000");
  Check(db_, sqlite3_bind_text(stmt.get(), 1, topic.data(), topic.size(),
                               SQLITE_TRANSIENT));
  Check(db_, sqlite3_bind_text(stmt.get(), 2, payload.data(), payload.size(),
                               SQLITE_TRANSIENT));
  Check(db_, sqlite3_step(stmt.get()), SQLITE_DONE);
  if (sqlite3_changes(db_) != 1)
    throw std::runtime_error("Platform outbox full");
}
std::optional<OutboxMessage> Outbox::Next() {
  auto stmt = Prepare(
      db_, "SELECT id,topic,payload FROM platform_outbox ORDER BY id LIMIT 1");
  int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_DONE) return std::nullopt;
  Check(db_, rc, SQLITE_ROW);
  return OutboxMessage{sqlite3_column_int64(stmt.get(), 0), Text(stmt.get(), 1),
                       Text(stmt.get(), 2)};
}
void Outbox::Acknowledge(int64_t id) {
  auto stmt = Prepare(db_, "DELETE FROM platform_outbox WHERE id=?");
  Check(db_, sqlite3_bind_int64(stmt.get(), 1, id));
  Check(db_, sqlite3_step(stmt.get()), SQLITE_DONE);
  if (sqlite3_changes(db_) != 1) throw std::runtime_error("Outbox row missing");
}

void Outbox::WriteHeartbeat(const GatewayHeartbeat& heartbeat) {
  auto stmt =
      Prepare(db_,
              "INSERT INTO gateway_heartbeat VALUES(1,?,?,?,?) "
              "ON CONFLICT(id) DO UPDATE SET gateway_id=excluded.gateway_id, "
              "boot_id=excluded.boot_id, updated_ms=excluded.updated_ms, "
              "ready=excluded.ready");
  Check(db_, sqlite3_bind_text(stmt.get(), 1, heartbeat.gateway_id.c_str(), -1,
                               SQLITE_TRANSIENT));
  Check(db_, sqlite3_bind_text(stmt.get(), 2, heartbeat.boot_id.c_str(), -1,
                               SQLITE_TRANSIENT));
  Check(db_, sqlite3_bind_int64(stmt.get(), 3, heartbeat.updated_ms));
  Check(db_, sqlite3_bind_int(stmt.get(), 4, heartbeat.ready ? 1 : 0));
  Check(db_, sqlite3_step(stmt.get()), SQLITE_DONE);
}
std::optional<GatewayHeartbeat> Outbox::ReadHeartbeat() {
  auto stmt = Prepare(db_,
                      "SELECT gateway_id,boot_id,updated_ms,ready FROM "
                      "gateway_heartbeat WHERE id=1");
  const int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_DONE) return std::nullopt;
  Check(db_, rc, SQLITE_ROW);
  return GatewayHeartbeat{Text(stmt.get(), 0), Text(stmt.get(), 1),
                          sqlite3_column_int64(stmt.get(), 2),
                          sqlite3_column_int(stmt.get(), 3) == 1};
}
