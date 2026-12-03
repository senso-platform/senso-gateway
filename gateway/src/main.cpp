#include <chrono>
#include <cstdlib>
#include <functional>
#include <memory>

#include "outbox.h"
#include "registry.h"
#ifdef SENSO_WITH_MQTT
#include "mqtt_input.h"
#endif
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ids/Detector.h"
#include "ids/Json.h"

namespace {
using ids::Json;
using ids::Ms;

constexpr char kPresenceTopic[] = "gateway/internal/presence";
constexpr char kInputPrefix[] = "gateway/input/";
constexpr size_t kMaxLine = 512 * 1024;

void Require(bool condition, const char* message) {
  if (!condition) throw std::invalid_argument(message);
}

Ms UtcNow() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void String(json_object* object, const char* key, const std::string& value) {
  ids::put(object, key, json_object_new_string_len(value.data(), value.size()));
}

void Integer(json_object* object, const char* key, Ms value) {
  ids::put(object, key, json_object_new_int64(value));
}

Json ReadObject(const char* path) {
  std::ifstream input(path);
  if (!input) throw std::runtime_error("Cannot open registry snapshot");
  std::string data;
  char c;
  while (input.get(c)) {
    Require(data.size() < 4 * 1024 * 1024, "Registry snapshot too large");
    data += c;
  }
  return ids::parse(data);
}

std::string DeviceType(std::string type) {
  for (char& c : type) {
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (c == '-' || c == ' ') c = '_';
  }
  Require(std::regex_match(type, std::regex("[A-Z0-9_]{2,32}")),
          "Device type is incompatible with platform contract");
  return type;
}

struct RegisteredDevice {
  std::string type;
  ids::DeviceProfile profile;
};

bool ValidId(const std::string& id) {
  static const std::regex pattern(
      "[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}");
  return std::regex_match(id, pattern);
}

RegisteredDevice BindDevice(const ids::Config& profiles, json_object* row) {
  Require(json_object_is_type(row, json_type_object), "Invalid registry row");
  const auto it = profiles.devices.find(ids::text(row, "device_uid"));
  Require(it != profiles.devices.end(), "No configured profile for device UID");
  Require(ValidId(ids::text(row, "iot_id")), "Invalid registry UUID v4");
  Require(ids::text(row, "protocol") == "mqtt", "Unsupported device protocol");
  auto profile = it->second;
  profile.state = ids::parseState(ids::text(row, "state"));
  for (const auto& metric : profile.metrics) {
    Require(std::regex_match(metric.first, std::regex("[a-z][a-z0-9_]{0,63}")),
            "Invalid platform metric name");
  }
  return {DeviceType(ids::text(row, "type")), std::move(profile)};
}

using Lookup = std::function<Json(const std::string&)>;

class Adapter {
 public:
  explicit Adapter(ids::Config profiles, Lookup lookup = {},
                   Outbox* outbox = nullptr)
      : gateway_id_(profiles.gatewayId),
        boot_id_(ids::uuid7(UtcNow())),
        profiles_(std::move(profiles)),
        lookup_(std::move(lookup)),
        outbox_(outbox),
        start_(std::chrono::steady_clock::now()) {}

  void LoadSnapshot(json_object* registry) {
    auto* rows = ids::field(registry, "devices");
    Require(json_object_is_type(rows, json_type_array),
            "Invalid registry list");
    for (size_t i = 0; i < json_object_array_length(rows); ++i) {
      auto* row = json_object_array_get_idx(rows, i);
      if (!profiles_.devices.count(ids::text(row, "device_uid"))) continue;
      const auto id = ids::text(row, "iot_id");
      Require(!devices_.count(id), "Duplicate registry IoT-ID");
      Update(id, row);
    }
    Require(devices_.size() == profiles_.devices.size(),
            "Registry snapshot is missing configured devices");
  }

  void Heartbeat(bool ready) {
    if (!ready) {
      last_presence_ = {};
      last_inventory_.clear();
    }
    const bool fresh =
        last_presence_ != std::chrono::steady_clock::time_point{} &&
        std::chrono::steady_clock::now() - last_presence_ <
            std::chrono::seconds(15);
    if (outbox_)
      outbox_->WriteHeartbeat(
          {gateway_id_, boot_id_, UtcNow(), ready && fresh});
  }

  void Tick() {
    for (auto& [id, runtime] : devices_) {
      try {
        if (lookup_) Refresh(id);
        EmitEvents(runtime.detector->tick(Elapsed()), UtcNow());
      } catch (const std::invalid_argument& error) {
        std::cerr << "Registry check rejected: " << error.what() << '\n';
      }
    }
  }

  void Process(json_object* input) {
    json_object* tick = nullptr;
    if (json_object_object_get_ex(input, "tick", &tick)) {
      Require(json_object_object_length(input) == 1 &&
                  json_object_is_type(tick, json_type_boolean) &&
                  json_object_get_boolean(tick),
              "Invalid tick command");
      Tick();
      return;
    }
    Require(json_object_object_length(input) == 2,
            "Expected topic and payload");
    ProcessMessage(ids::text(input, "topic"), ids::field(input, "payload"));
  }

  void ProcessMessage(const std::string& topic, json_object* payload) {
    if (topic == kPresenceTopic) {
      ProcessPresence(payload);
      return;
    }
    const std::string prefix = kInputPrefix;
    Require(topic.compare(0, prefix.size(), prefix) == 0, "Unexpected topic");
    const auto id = topic.substr(prefix.size());
    Require(ValidId(id), "Invalid IoT-ID in topic");
    if (lookup_) Refresh(id);
    const auto it = devices_.find(id);
    Require(it != devices_.end(), "Unconfigured device");
    auto& runtime = it->second;
    const auto& device = runtime.device;
    Require(device.profile.state == ids::State::Active, "Device not ACTIVE");
    const auto metrics = ids::values(payload);
    Require(!metrics.empty() && metrics.size() <= 20, "Invalid metric count");
    const auto now = UtcNow();
    // Validate with the actual IDS engine before emitting anything.
    auto events = runtime.detector->ingest(Elapsed(), id, metrics);
    if (discovered_.insert(id).second) {
      auto payload = ids::object();
      String(payload.get(), "deviceId", id);
      String(payload.get(), "deviceType", device.type);
      Json capabilities(json_object_new_array());
      for (const auto& [metric, profile] : device.profile.metrics) {
        auto item = ids::object();
        String(item.get(), "metric", metric);
        String(item.get(), "unit", profile.unit);
        json_object_array_add(capabilities.get(), item.release());
      }
      ids::put(payload.get(), "capabilities", capabilities.release());
      Emit("events", Envelope("DEVICE_DISCOVERED", std::move(payload), now));
    }
    auto sample = ids::object();
    String(sample.get(), "deviceId", id);
    String(sample.get(), "ts", ids::utc(now));
    auto values = ids::object();
    for (const auto& [metric, value] : metrics) {
      ids::put(values.get(), metric.c_str(), json_object_new_double(value));
    }
    ids::put(sample.get(), "metrics", values.release());
    Json samples(json_object_new_array());
    json_object_array_add(samples.get(), sample.release());
    auto telemetry = ids::object();
    ids::put(telemetry.get(), "samples", samples.release());
    Emit("telemetry", Envelope("TELEMETRY", std::move(telemetry), now));
    EmitEvents(events, now);
  }

 private:
  // The internal presence channel is broker-generated and inaccessible to
  // devices. Emit a complete inventory only after all registry queries succeed.
  void ProcessPresence(json_object* input) {
    last_presence_ = {};
    Require(static_cast<bool>(lookup_), "Presence requires live registry");
    Require(json_object_is_type(input, json_type_object) &&
                json_object_object_length(input) == 2,
            "Invalid presence object");
    auto* complete = ids::field(input, "complete");
    Require(json_object_is_type(complete, json_type_boolean) &&
                json_object_get_boolean(complete),
            "Incomplete broker presence");
    auto* rows = ids::field(input, "ids");
    Require(json_object_is_type(rows, json_type_array) &&
                json_object_array_length(rows) <= 100,
            "Invalid presence list");
    std::set<std::string> ids_set;
    for (size_t i = 0; i < json_object_array_length(rows); ++i) {
      auto* item = json_object_array_get_idx(rows, i);
      Require(json_object_is_type(item, json_type_string),
              "Invalid presence ID");
      std::string id(json_object_get_string(item),
                     json_object_get_string_len(item));
      Require(ValidId(id) && ids_set.insert(id).second,
              "Invalid or duplicate presence ID");
    }
    auto payload = ids::object();
    Json devices(json_object_new_array());
    for (const auto& id : ids_set) {
      auto row = lookup_(id);
      Require(ids::text(row.get(), "iot_id") == id,
              "Registry returned different IoT-ID");
      Require(ids::text(row.get(), "protocol") == "mqtt",
              "Invalid presence protocol");
      if (ids::parseState(ids::text(row.get(), "state")) != ids::State::Active)
        continue;
      auto item = ids::object();
      String(item.get(), "deviceId", id);
      String(item.get(), "deviceType",
             DeviceType(ids::text(row.get(), "type")));
      const auto profile =
          profiles_.devices.find(ids::text(row.get(), "device_uid"));
      // A connected device without an IDS profile still belongs in inventory.
      if (profile != profiles_.devices.end()) {
        Json capabilities(json_object_new_array());
        Require(profile->second.metrics.size() <= 50, "Too many capabilities");
        for (const auto& [metric, spec] : profile->second.metrics) {
          Require(std::regex_match(metric, std::regex("[a-z][a-z0-9_]{0,63}")),
                  "Invalid metric");
          auto capability = ids::object();
          String(capability.get(), "metric", metric);
          String(capability.get(), "unit", spec.unit);
          json_object_array_add(capabilities.get(), capability.release());
        }
        ids::put(item.get(), "capabilities", capabilities.release());
      }
      json_object_array_add(devices.get(), item.release());
    }
    ids::put(payload.get(), "devices", devices.release());
    const auto signature = ids::dump(payload.get());
    const auto now = std::chrono::steady_clock::now();
    if (signature != last_inventory_ || now >= next_inventory_) {
      Emit("events",
           Envelope("DEVICE_INVENTORY", std::move(payload), UtcNow()));
      last_inventory_ = signature;
      next_inventory_ = now + std::chrono::seconds(60);
    }
    last_presence_ = now;
  }

  struct Runtime {
    RegisteredDevice device;
    std::string uid;
    std::unique_ptr<ids::Detector> detector;
  };

  void Update(const std::string& id, json_object* row) {
    Require(ids::text(row, "iot_id") == id,
            "Registry returned different IoT-ID");
    auto device = BindDevice(profiles_, row);
    const auto uid = ids::text(row, "device_uid");
    auto it = devices_.find(id);
    if (it == devices_.end()) {
      for (const auto& entry : devices_) {
        Require(entry.second.uid != uid, "Duplicate registry UID");
      }
      auto config = profiles_;
      config.devices.clear();
      config.devices.emplace(id, device.profile);
      auto detector =
          std::make_unique<ids::Detector>(std::move(config), Elapsed());
      devices_.emplace(id,
                       Runtime{std::move(device), uid, std::move(detector)});
    } else {
      Require(it->second.uid == uid && it->second.device.type == device.type,
              "Registry identity changed");
      it->second.detector->setState(Elapsed(), id, device.profile.state);
      it->second.device.profile.state = device.profile.state;
    }
  }

  void Refresh(const std::string& id) {
    try {
      auto row = lookup_(id);
      Update(id, row.get());
    } catch (const std::invalid_argument&) {
      // Fail closed; reset timers after an unavailable or invalid registry.
      auto it = devices_.find(id);
      if (it != devices_.end()) {
        it->second.detector->setState(Elapsed(), id, ids::State::Suspended);
        it->second.device.profile.state = ids::State::Suspended;
      }
      throw;
    }
  }

  Ms Elapsed() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start_)
        .count();
  }

  Json Envelope(const char* type, Json payload, Ms now) {
    auto message = ids::object();
    Integer(message.get(), "schemaVersion", 1);
    String(message.get(), "messageId", ids::uuid7(now));
    String(message.get(), "gatewayId", gateway_id_);
    String(message.get(), "type", type);
    String(message.get(), "sentAt", ids::utc(now));
    String(message.get(), "bootId", boot_id_);
    Integer(message.get(), "seq", seq_++);
    ids::put(message.get(), "signature", nullptr);
    ids::put(message.get(), "payload", payload.release());
    return message;
  }

  void EmitEvents(const std::vector<ids::Event>& events, Ms detected) {
    for (const auto& event : events) {
      Emit("events", ids::EnvelopeAtUtc(event, gateway_id_, boot_id_, detected,
                                        UtcNow(), seq_++));
    }
  }

  void Emit(const char* channel, Json envelope) {
    Require(ids::dump(envelope.get()).size() <= 256 * 1024,
            "Envelope too large");
    const std::string topic = "senso/v1/gw/" + gateway_id_ + "/" + channel;
    if (outbox_) outbox_->Enqueue(topic, ids::dump(envelope.get()));
    auto output = ids::object();
    String(output.get(), "topic", topic);
    ids::put(output.get(), "message", envelope.release());
    std::cout << ids::dump(output.get()) << std::endl;
    if (!std::cout) throw std::runtime_error("Output stream failed");
  }

  const std::string gateway_id_;
  const std::string boot_id_;
  const ids::Config profiles_;
  const Lookup lookup_;
  Outbox* const outbox_;
  std::map<std::string, Runtime> devices_;
  const std::chrono::steady_clock::time_point start_;
  Ms seq_ = 0;
  std::set<std::string> discovered_;
  std::string last_inventory_;
  std::chrono::steady_clock::time_point next_inventory_{};
  std::chrono::steady_clock::time_point last_presence_{};
};
}  // namespace

int main(int argc, char** argv) {
  const bool live = argc == 4 && std::string(argv[1]) == "--live-jsonl";
  const bool mqtt = argc == 4 && std::string(argv[1]) == "--mqtt";
  if (argc != 3 && !live && !mqtt) {
    std::cerr
        << "Usage: senso-gateway profiles.json registry.json < input.jsonl\n"
           "       senso-gateway --live-jsonl profiles.json "
           "http://127.0.0.1:8080\n"
           "       senso-gateway --mqtt profiles.json http://127.0.0.1:8080\n";
    return 2;
  }
  try {
    std::unique_ptr<RegistryClient> registry;
    Lookup lookup;
    if (live || mqtt) {
      registry = std::make_unique<RegistryClient>(argv[3]);
      lookup = [&registry](const std::string& id) { return registry->Get(id); };
    }
    std::unique_ptr<Outbox> outbox;
    if (const char* path = std::getenv("SENSO_OUTBOX_DB")) {
      if (!*path) throw std::invalid_argument("Empty SENSO_OUTBOX_DB");
      outbox = std::make_unique<Outbox>(path);
    }
    Adapter adapter(ids::loadConfig(argv[live || mqtt ? 2 : 1]), lookup,
                    outbox.get());
    if (!live && !mqtt) adapter.LoadSnapshot(ReadObject(argv[2]).get());
    if (mqtt) {
#ifdef SENSO_WITH_MQTT
      RunMqttInput(
          [&](const std::string& topic, const std::string& payload) {
            auto input = ids::parse(payload);
            adapter.ProcessMessage(topic, input.get());
          },
          [&](bool ready) {
            if (ready) adapter.Tick();
            adapter.Heartbeat(ready);
          });
      return 0;
#else
      throw std::runtime_error("Rebuild with -DSENSO_ENABLE_MQTT=ON");
#endif
    }
    bool rejected = false;
    size_t line_no = 0;
    std::string line;
    while (std::getline(std::cin, line)) {
      ++line_no;
      try {
        Require(line.size() <= kMaxLine, "Input line too large");
        auto input = ids::parse(line);
        adapter.Process(input.get());
      } catch (const std::invalid_argument& error) {
        std::cerr << "Rejected line " << line_no << ": " << error.what()
                  << '\n';
        rejected = true;
      }
    }
    return rejected || !std::cin.eof() ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "Gateway adapter: " << error.what() << '\n';
    return 2;
  }
}
