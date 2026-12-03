#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "application/DeviceService.h"
#include "infrastructure/AppConfig.h"

struct mosquitto;
struct mosquitto_message;

namespace iotid {
// MQTT transport only. The broker MUST authenticate device clients and enforce
// per-device publish ACLs; the relay cannot identify the publisher of a
// PUBLISH.
class MqttBridge {
 public:
  MqttBridge(const AppConfig& config, DeviceService& service);
  ~MqttBridge();
  MqttBridge(const MqttBridge&) = delete;
  MqttBridge& operator=(const MqttBridge&) = delete;
  void start();
  bool ready() const { return connected_ && subscribed_; }
  void stop();

 private:
  AppConfig config_;
  DeviceService& service_;
  mosquitto* client_ = nullptr;
  std::thread sender_;
  std::atomic<bool> running_{false};
  std::atomic<bool> connected_{false};
  std::atomic<bool> subscribed_{false};
  std::mutex mutex_;
  std::condition_variable cv_;
  int inflightMid_ = 0;
  long long inflightId_ = 0;
  bool acknowledged_ = false;
  static void onConnect(mosquitto*, void*, int);
  static void onDisconnect(mosquitto*, void*, int);
  static void onSubscribe(mosquitto*, void*, int, int, const int*);
  static void onMessage(mosquitto*, void*, const mosquitto_message*);
  static void onPublish(mosquitto*, void*, int);
  void senderLoop();
};
}  // namespace iotid
