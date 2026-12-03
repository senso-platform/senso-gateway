#include "mqtt_input.h"

#include <mosquitto.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
volatile std::sig_atomic_t stopped = 0;
void Stop(int) { stopped = 1; }
const char* Env(const char* key, const char* fallback = nullptr) {
  const char* value = std::getenv(key);
  if (value && *value) return value;
  if (fallback) return fallback;
  throw std::invalid_argument(std::string("Set environment variable ") + key);
}
void Check(int rc) {
  if (rc != MOSQ_ERR_SUCCESS) throw std::runtime_error(mosquitto_strerror(rc));
}
struct Context {
  MqttHandler handler;
  std::exception_ptr failure;
  int subscriptions = 0;
};
void OnConnect(mosquitto* client, void* data, int result) {
  auto& context = *static_cast<Context*>(data);
  try {
    if (result != 0) throw std::runtime_error("Local MQTT connection refused");
    Check(mosquitto_subscribe(client, nullptr, "gateway/input/+", 1));
    Check(mosquitto_subscribe(client, nullptr, "gateway/internal/presence", 1));
  } catch (...) {
    context.failure = std::current_exception();
  }
}
void OnSubscribe(mosquitto*, void* data, int, int count, const int* qos) {
  auto& context = *static_cast<Context*>(data);
  try {
    if (count != 1 || qos[0] != 1)
      throw std::runtime_error("Local MQTT subscription denied");
    if (++context.subscriptions == 2) {
      std::cerr
          << "Subscribed: gateway/input/+ (QoS 1), gateway/internal/presence\n";
    }
  } catch (...) {
    context.failure = std::current_exception();
  }
}
void OnMessage(mosquitto*, void* data, const mosquitto_message* message) {
  auto& context = *static_cast<Context*>(data);
  if (context.failure) return;
  try {
    if (message->qos != 1 || message->retain || message->payloadlen <= 0 ||
        message->payloadlen > 65536 || !message->topic || !message->payload) {
      throw std::invalid_argument("Invalid MQTT delivery");
    }
    context.handler(message->topic,
                    std::string(static_cast<const char*>(message->payload),
                                message->payloadlen));
  } catch (const std::invalid_argument& error) {
    std::cerr << "MQTT message rejected: " << error.what() << '\n';
  } catch (...) {
    context.failure = std::current_exception();
  }
}
struct Library {
  Library() { Check(mosquitto_lib_init()); }
  ~Library() { mosquitto_lib_cleanup(); }
};
}  // namespace

void RunMqttInput(MqttHandler handler, std::function<void(bool)> tick) {
  const std::string port_string = Env("SENSO_LOCAL_MQTT_PORT", "18883");
  size_t end = 0;
  int port = std::stoi(port_string, &end);
  if (end != port_string.size() || port < 1 || port > 65535) {
    throw std::invalid_argument("Invalid local MQTT port");
  }
  Library library;
  Context context{std::move(handler), nullptr};
  std::unique_ptr<mosquitto, decltype(&mosquitto_destroy)> client(
      mosquitto_new(Env("SENSO_LOCAL_MQTT_CLIENT_ID", "gateway-test"), true,
                    &context),
      mosquitto_destroy);
  if (!client) throw std::runtime_error("Cannot create local MQTT client");
  Check(mosquitto_username_pw_set(
      client.get(), Env("SENSO_LOCAL_MQTT_USERNAME", "gateway-test"),
      Env("IOTID_BROKER_GATEWAY_PASSWORD")));
  Check(mosquitto_int_option(client.get(), MOSQ_OPT_PROTOCOL_VERSION,
                             MQTT_PROTOCOL_V311));
  mosquitto_connect_callback_set(client.get(), OnConnect);
  mosquitto_subscribe_callback_set(client.get(), OnSubscribe);
  mosquitto_message_callback_set(client.get(), OnMessage);
  std::signal(SIGINT, Stop);
  std::signal(SIGTERM, Stop);
  auto next_tick = std::chrono::steady_clock::now();
  while (!stopped) {
    context.subscriptions = 0;
    tick(false);
    int rc = mosquitto_connect(client.get(), "127.0.0.1", port, 30);
    if (rc == MOSQ_ERR_SUCCESS) {
      while (!stopped) {
        rc = mosquitto_loop(client.get(), 250, 1);
        if (context.failure) std::rethrow_exception(context.failure);
        if (rc != MOSQ_ERR_SUCCESS) break;
        if (context.subscriptions == 2 &&
            std::chrono::steady_clock::now() >= next_tick) {
          tick(true);
          next_tick =
              std::chrono::steady_clock::now() + std::chrono::seconds(5);
        }
      }
    }
    tick(false);
    if (!stopped) {
      std::cerr << "Local MQTT disconnected; retrying in 1s\n";
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
  }
  mosquitto_disconnect(client.get());
}
