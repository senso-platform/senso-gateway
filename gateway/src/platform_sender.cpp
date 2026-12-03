#include <mosquitto.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>
#include <thread>

#include "outbox.h"
#include "status.h"

namespace {
volatile std::sig_atomic_t stopped = 0;
void Stop(int) { stopped = 1; }
std::string Env(const char* key, const char* fallback = nullptr) {
  const char* value = std::getenv(key);
  if (value && *value) return value;
  if (fallback) return fallback;
  throw std::invalid_argument(std::string("Set ") + key);
}
void Check(int rc) {
  if (rc != MOSQ_ERR_SUCCESS) throw std::runtime_error(mosquitto_strerror(rc));
}
struct Library {
  Library() { Check(mosquitto_lib_init()); }
  ~Library() { mosquitto_lib_cleanup(); }
};
struct Session {
  int connection = -1;
  int ack = -1;
};
void OnConnect(mosquitto*, void* data, int result) {
  static_cast<Session*>(data)->connection = result;
}
void OnPublish(mosquitto*, void* data, int mid) {
  static_cast<Session*>(data)->ack = mid;
}
// All callbacks run synchronously in mosquitto_loop on this thread.
bool Wait(mosquitto* client, const int& value, int expected,
          bool shutdown = false) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while ((!stopped || shutdown) && value != expected && value == -1 &&
         std::chrono::steady_clock::now() < deadline) {
    if (mosquitto_loop(client, 250, 1) != MOSQ_ERR_SUCCESS) return false;
  }
  return value == expected;
}
bool PublishStatus(mosquitto* client, Session& session,
                   const std::string& topic, const std::string& payload,
                   bool shutdown = false) {
  session.ack = -1;
  int mid = 0;
  return mosquitto_publish(client, &mid, topic.c_str(),
                           static_cast<int>(payload.size()), payload.data(), 1,
                           true) == MOSQ_ERR_SUCCESS &&
         Wait(client, session.ack, mid, shutdown);
}
}  // namespace

int main() {
  try {
    const auto host = Env("SENSO_PLATFORM_MQTT_HOST", "127.0.0.1");
    const auto gateway = Env("SENSO_PLATFORM_GATEWAY_ID");
    const auto password = Env("SENSO_PLATFORM_MQTT_PASSWORD");
    const auto ca = Env("SENSO_PLATFORM_MQTT_CA", "");
    const auto port_text =
        Env("SENSO_PLATFORM_MQTT_PORT", ca.empty() ? "1883" : "8883");
    size_t end = 0;
    int port = std::stoi(port_text, &end);
    if (end != port_text.size() || port < 1 || port > 65535 ||
        !std::regex_match(gateway, std::regex("[a-z0-9-]{3,64}"))) {
      throw std::invalid_argument("Invalid MQTT port or gateway ID");
    }
    if (ca.empty() && host != "127.0.0.1") {
      throw std::invalid_argument("TLS CA required outside 127.0.0.1");
    }
    Outbox outbox(Env("SENSO_OUTBOX_DB"));
    Library library;
    std::signal(SIGINT, Stop);
    std::signal(SIGTERM, Stop);
    const std::string prefix = "senso/v1/gw/" + gateway + "/";
    const auto status_option = Env("SENSO_ENABLE_STATUS", "1");
    if (status_option != "0" && status_option != "1") {
      throw std::invalid_argument("SENSO_ENABLE_STATUS must be 0 or 1");
    }
    const bool status_enabled = status_option == "1";
    const auto status_topic = prefix + "status";
    while (!stopped) {
      std::string boot;
      if (status_enabled) {
        auto heartbeat = outbox.ReadHeartbeat();
        if (heartbeat && heartbeat->gateway_id != gateway) {
          throw std::runtime_error("Heartbeat gateway ID mismatch");
        }
        if (!heartbeat || !HeartbeatReady(*heartbeat, StatusNow())) {
          std::cerr << "Waiting for local gateway heartbeat\n";
          std::this_thread::sleep_for(std::chrono::seconds(1));
          continue;
        }
        boot = heartbeat->boot_id;
      }
      Session session;
      // Fresh client on reconnect: only the SQLite row controls retransmission.
      std::unique_ptr<mosquitto, decltype(&mosquitto_destroy)> client(
          mosquitto_new(gateway.c_str(), true, &session), mosquitto_destroy);
      if (!client) throw std::runtime_error("Cannot create MQTT client");
      Check(mosquitto_int_option(client.get(), MOSQ_OPT_PROTOCOL_VERSION,
                                 MQTT_PROTOCOL_V311));
      Check(mosquitto_username_pw_set(client.get(), gateway.c_str(),
                                      password.c_str()));
      if (!ca.empty()) {
        Check(mosquitto_tls_set(client.get(), ca.c_str(), nullptr, nullptr,
                                nullptr, nullptr));
        Check(mosquitto_tls_opts_set(client.get(), 1, nullptr, nullptr));
        Check(mosquitto_tls_insecure_set(client.get(), false));
      }
      std::string will;
      if (status_enabled) {
        will = StatusMessage(gateway, boot, "OFFLINE", StatusNow());
        Check(mosquitto_will_set(client.get(), status_topic.c_str(),
                                 static_cast<int>(will.size()), will.data(), 1,
                                 true));
      }
      mosquitto_connect_callback_set(client.get(), OnConnect);
      mosquitto_publish_callback_set(client.get(), OnPublish);
      bool clean_disconnect = false;
      if (mosquitto_connect(client.get(), host.c_str(), port, 30) ==
              MOSQ_ERR_SUCCESS &&
          Wait(client.get(), session.connection, 0)) {
        std::cerr << "Platform MQTT connected\n";
        std::string state;
        auto next_status = std::chrono::steady_clock::now();
        bool transport_ok = true;
        while (!stopped) {
          if (status_enabled) {
            auto heartbeat = outbox.ReadHeartbeat();
            if (!heartbeat || heartbeat->gateway_id != gateway ||
                heartbeat->boot_id != boot) {
              // Retire this MQTT session before advertising a different boot.
              clean_disconnect = PublishStatus(
                  client.get(), session, status_topic,
                  StatusMessage(gateway, boot, "OFFLINE", StatusNow()), true);
              break;
            }
            const std::string desired =
                HeartbeatReady(*heartbeat, StatusNow()) ? "ONLINE" : "DEGRADED";
            if (state != desired ||
                std::chrono::steady_clock::now() >= next_status) {
              if (!PublishStatus(
                      client.get(), session, status_topic,
                      StatusMessage(gateway, boot, desired, StatusNow()))) {
                transport_ok = false;
                break;
              }
              state = desired;
              next_status =
                  std::chrono::steady_clock::now() + std::chrono::seconds(30);
            }
          }
          auto row = outbox.Next();
          if (!row) {
            if (mosquitto_loop(client.get(), 250, 1) != MOSQ_ERR_SUCCESS) {
              transport_ok = false;
              break;
            }
            continue;
          }
          if (row->topic != prefix + "telemetry" &&
              row->topic != prefix + "events") {
            throw std::runtime_error(
                "Outbox topic does not match configured gateway");
          }
          session.ack = -1;
          int mid = 0;
          if (mosquitto_publish(client.get(), &mid, row->topic.c_str(),
                                static_cast<int>(row->payload.size()),
                                row->payload.data(), 1,
                                false) != MOSQ_ERR_SUCCESS ||
              !Wait(client.get(), session.ack, mid)) {
            transport_ok = false;
            break;
          }
          outbox.Acknowledge(row->id);
        }
        if (stopped && status_enabled && transport_ok) {
          clean_disconnect = PublishStatus(
              client.get(), session, status_topic,
              StatusMessage(gateway, boot, "OFFLINE", StatusNow()), true);
        }
      }
      // On a failed publish or transport error, close without DISCONNECT so
      // the broker can deliver the registered Last Will.
      if (!status_enabled || clean_disconnect)
        mosquitto_disconnect(client.get());
      client.reset();
      if (!stopped) {
        std::cerr << "Platform unavailable; retry in 2s (outbox retained)\n";
        std::this_thread::sleep_for(std::chrono::seconds(2));
      }
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Platform sender: " << error.what() << '\n';
    return 2;
  }
}
