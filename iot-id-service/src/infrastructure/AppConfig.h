#pragma once
#include <string>
namespace iotid {
struct AppConfig {
  std::string host = "127.0.0.1";
  unsigned short port = 8080;
  std::string database = "./data/devices.db";
  std::string owner = "lab";
  std::string certificate;
  std::string privateKey;
  std::string registrationToken;
  std::string adminToken;
  // MQTT relay is disabled unless explicitly enabled in the JSON configuration.
  bool mqttEnabled = false;
  std::string mqttHost = "127.0.0.1";
  unsigned short mqttPort = 8883;
  bool mqttTls = true;
  std::string mqttCa;
  std::string mqttCert;
  std::string mqttKey;
  std::string mqttClientId = "iot-id-relay";
  std::string mqttForwardPrefix = "gateway/input";
  std::string mqttUsername;
  std::string mqttPassword;
  std::string mqttHookToken;
  bool tls() const { return !certificate.empty(); }
  static AppConfig load(const std::string& path);
};
}  // namespace iotid
