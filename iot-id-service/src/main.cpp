#include "application/DeviceService.h"
#include "http/HttpServer.h"
#include "infrastructure/AppConfig.h"
#include "infrastructure/CredentialManager.h"
#include "infrastructure/SqliteDeviceRepository.h"
#ifdef IOTID_HAVE_MQTT
#include "mqtt/MqttBridge.h"
#endif
#include <csignal>
#include <iostream>
#include <stdexcept>
#include <thread>
namespace {
volatile std::sig_atomic_t interrupted = 0;
void handleSignal(int) { interrupted = 1; }
}  // namespace
int main(int argc, char* argv[]) {
  if (argc != 3 || std::string(argv[1]) != "--config") {
    std::cerr << "Usage: iot-id-service --config PATH_TO_CONFIG_JSON\n";
    return 2;
  }
  try {
    auto config = iotid::AppConfig::load(argv[2]);
    iotid::SqliteDeviceRepository registry(config.database);
    iotid::CredentialManager credentials(config.registrationToken,
                                         config.adminToken);
    iotid::DeviceService service(registry, credentials, config.owner,
                                 config.mqttHookToken);
#ifdef IOTID_HAVE_MQTT
    iotid::MqttBridge mqtt(config, service);
    iotid::HttpServer server(config, service, [&mqtt] { return mqtt.ready(); });
    if (config.mqttEnabled) mqtt.start();
#else
    if (config.mqttEnabled)
      throw std::runtime_error(
          "MQTT support is not compiled; install libmosquitto-dev and rebuild");
    iotid::HttpServer server(config, service);
#endif
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    std::thread watcher([&] {
      while (!interrupted)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      server.stop();
    });
    try {
      server.run();
    } catch (...) {
      interrupted = 1;
      watcher.join();
      throw;
    }
    interrupted = 1;
    watcher.join();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "Fatal error: " << e.what() << '\n';
    return 1;
  }
}
