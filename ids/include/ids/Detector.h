#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ids {
using Ms = std::int64_t;
enum class State { Active, Suspended, Blocked, Deleted };
enum class Severity { Warning = 1, Critical = 2 };
struct MetricProfile {
  std::string unit;
  double warningMin, warningMax;
  std::optional<double> criticalMin, criticalMax, maxDelta, epsilon;
};
struct DeviceProfile {
  State state = State::Active;
  Ms period = 5000;
  std::map<std::string, MetricProfile> metrics;
};
struct Config {
  std::string gatewayId;
  std::string version;
  Ms cooldown = 60000, stuckWindow = 300000;
  std::size_t historyLimit = 512, stuckMinSamples = 5;
  std::map<std::string, DeviceProfile> devices;
};
struct Event {
  std::string device, code, rule, message, metric, unit;
  Severity severity;
  Ms at;
  std::map<std::string, double> details;
};
struct Counters {
  std::uint64_t messages = 0, errors = 0, suppressed = 0, historyEvictions = 0,
                floodSaturations = 0;
  std::map<std::string, std::uint64_t> detections, emitted, levels;
};
void validate(const Config& config);
State parseState(const std::string& state);
const char* name(Severity severity);

// Single-threaded engine: caller supplies monotonic receive time in
// milliseconds. No transport, I/O, wall clock or IoT-ID dependencies.
class Detector {
 public:
  explicit Detector(Config config, Ms start = 0);
  std::vector<Event> ingest(Ms now, const std::string& device,
                            const std::map<std::string, double>& metrics);
  std::vector<Event> tick(Ms now);
  void setState(Ms now, const std::string& device, State state);
  void reconfigure(Config config, Ms now);
  const Config& config() const { return config_; }
  const Counters& counters() const { return counters_; }

 private:
  struct Sample {
    Ms at;
    double value;
  };
  struct DeviceRuntime {
    State state;
    Ms last;
    std::deque<Ms> arrivals;
    std::map<std::string, std::deque<Sample>> history;
    std::map<std::string, std::pair<Ms, Severity>> notices;
  };
  Config config_;
  Ms now_;
  Counters counters_;
  std::map<std::string, DeviceRuntime> devices_;
  void advance(Ms now);
  void loss(Ms now, std::vector<Event>& candidates,
            const std::string* received = nullptr);
  std::vector<Event> finish(std::vector<Event> candidates);
};
}  // namespace ids
