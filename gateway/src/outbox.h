#ifndef SENSO_GATEWAY_OUTBOX_H_
#define SENSO_GATEWAY_OUTBOX_H_

#include <cstdint>
#include <optional>
#include <string>

struct sqlite3;
struct OutboxMessage {
  int64_t id;
  std::string topic;
  std::string payload;
};

struct GatewayHeartbeat {
  std::string gateway_id;
  std::string boot_id;
  int64_t updated_ms;
  bool ready;
};

// One gateway writer and one sender process share the same database.
class Outbox {
 public:
  explicit Outbox(const std::string& path);
  ~Outbox();
  Outbox(const Outbox&) = delete;
  Outbox& operator=(const Outbox&) = delete;
  void Enqueue(const std::string& topic, const std::string& payload);
  std::optional<OutboxMessage> Next();
  void Acknowledge(int64_t id);
  void WriteHeartbeat(const GatewayHeartbeat& heartbeat);
  std::optional<GatewayHeartbeat> ReadHeartbeat();

 private:
  sqlite3* db_ = nullptr;
};

#endif  // SENSO_GATEWAY_OUTBOX_H_
