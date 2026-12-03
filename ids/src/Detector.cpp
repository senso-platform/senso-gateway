#include "ids/Detector.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ids {
namespace {
constexpr Ms FloodWindow = 10000;
constexpr Ms MaxTime = 1000000000000LL;
void require(bool ok, const char* what) {
  if (!ok) throw std::invalid_argument(what);
}
bool id(const std::string& s, std::size_t min) {
  return s.size() >= min && s.size() <= 64 &&
         std::all_of(s.begin(), s.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
         });
}
Event event(const std::string& device, Ms now, const char* code,
            const char* rule, const char* message, Severity sev,
            const std::string& metric = {}, const std::string& unit = {}) {
  return {device, code, rule, message, metric, unit, sev, now, {}};
}
}  // namespace
const char* name(Severity s) {
  return s == Severity::Critical ? "CRITICAL" : "WARNING";
}
State parseState(const std::string& s) {
  if (s == "ACTIVE") return State::Active;
  if (s == "SUSPENDED") return State::Suspended;
  if (s == "BLOCKED") return State::Blocked;
  if (s == "DELETED") return State::Deleted;
  throw std::invalid_argument("unknown state");
}
void validate(const Config& c) {
  require(id(c.gatewayId, 3), "invalid gatewayId");
  require(!c.version.empty() && c.version.size() <= 64,
          "invalid config version");
  require(c.cooldown >= 0 && c.cooldown <= 86400000, "invalid cooldown");
  require(c.stuckWindow >= 1000 && c.stuckWindow <= 86400000,
          "invalid stuck window");
  require(c.historyLimit >= 5 && c.historyLimit <= 512 &&
              c.stuckMinSamples >= 5 && c.stuckMinSamples <= c.historyLimit,
          "invalid history limits");
  require(!c.devices.empty() && c.devices.size() <= 1000,
          "invalid device count");
  for (const auto& [d, p] : c.devices) {
    require(id(d, 1), "invalid deviceId");
    require(p.period >= 100 && p.period <= 86400000,
            "period outside 100..86400000 ms");
    require(!p.metrics.empty() && p.metrics.size() <= 16,
            "invalid metric count");
    for (const auto& [m, v] : p.metrics) {
      require(!m.empty() && m.size() <= 64 &&
                  std::all_of(m.begin(), m.end(),
                              [](char x) {
                                return (x >= 'a' && x <= 'z') ||
                                       (x >= '0' && x <= '9') || x == '_';
                              }),
              "invalid metric name");
      require(!v.unit.empty() && v.unit.size() <= 32, "invalid unit");
      require(std::isfinite(v.warningMin) && std::isfinite(v.warningMax) &&
                  v.warningMin <= v.warningMax,
              "invalid warning bounds");
      require(!v.criticalMin || (std::isfinite(*v.criticalMin) &&
                                 *v.criticalMin <= v.warningMin),
              "invalid critical min");
      require(!v.criticalMax || (std::isfinite(*v.criticalMax) &&
                                 *v.criticalMax >= v.warningMax),
              "invalid critical max");
      require(!v.maxDelta || (std::isfinite(*v.maxDelta) && *v.maxDelta > 0),
              "invalid max delta");
      require(!v.epsilon || (std::isfinite(*v.epsilon) && *v.epsilon >= 0),
              "invalid epsilon");
    }
  }
}
Detector::Detector(Config c, Ms start) : now_(start) {
  reconfigure(std::move(c), start);
}
void Detector::reconfigure(Config c, Ms now) {
  validate(c);
  require(now >= now_ && now <= MaxTime && now >= 0,
          "non-monotonic or invalid time");
  std::map<std::string, DeviceRuntime> next;
  for (const auto& [d, p] : c.devices)
    next.emplace(d, DeviceRuntime{p.state, now, {}, {}, {}});
  config_ = std::move(c);
  devices_ = std::move(next);
  now_ = now;
}
void Detector::advance(Ms now) {
  require(now >= now_ && now <= MaxTime && now >= 0,
          "non-monotonic or invalid time");
  now_ = now;
}
void Detector::setState(Ms now, const std::string& device, State state) {
  auto it = devices_.find(device);
  require(it != devices_.end(), "unknown device");
  advance(now);
  if (it->second.state != state)
    it->second = DeviceRuntime{state, now, {}, {}, {}};
}
void Detector::loss(Ms now, std::vector<Event>& out,
                    const std::string* received) {
  for (auto& [d, r] : devices_) {
    if (r.state != State::Active || (received && *received == d)) continue;
    const Ms limit = std::max<Ms>(3 * config_.devices.at(d).period, 30000);
    if (now - r.last > limit) {
      auto e = event(d, now, "DEVICE_LOST", "A-04",
                     "Expected device stopped reporting", Severity::Warning);
      e.details = {{"elapsedMs", double(now - r.last)},
                   {"thresholdMs", double(limit)}};
      out.push_back(std::move(e));
    }
  }
}
std::vector<Event> Detector::finish(std::vector<Event> candidates) {
  // One notification per device/code/cycle, with the highest severity first.
  std::stable_sort(
      candidates.begin(), candidates.end(),
      [](const Event& a, const Event& b) { return a.severity > b.severity; });
  std::vector<Event> result;
  for (auto& e : candidates) {
    ++counters_.detections[e.code];
    auto& notices = devices_.at(e.device).notices;
    const auto it = notices.find(e.code);
    if (it != notices.end() && e.at - it->second.first < config_.cooldown &&
        e.severity <= it->second.second) {
      ++counters_.suppressed;
      continue;
    }
    // Even when cooldown=0, coalesce multiple metrics of same rule in one
    // cycle.
    if (std::any_of(result.begin(), result.end(), [&](const Event& x) {
          return x.device == e.device && x.code == e.code;
        })) {
      ++counters_.suppressed;
      continue;
    }
    notices[e.code] = {e.at, e.severity};
    ++counters_.emitted[e.code];
    ++counters_.levels[name(e.severity)];
    result.push_back(std::move(e));
  }
  return result;
}
std::vector<Event> Detector::tick(Ms now) {
  advance(now);
  std::vector<Event> out;
  loss(now, out);
  return finish(std::move(out));
}
std::vector<Event> Detector::ingest(
    Ms now, const std::string& device,
    const std::map<std::string, double>& values) {
  const auto dit = devices_.find(device);
  if (dit == devices_.end() || values.empty()) {
    ++counters_.errors;
    throw std::invalid_argument("unknown device or empty metrics");
  }
  const auto& p = config_.devices.at(device);
  for (const auto& [m, v] : values) {
    if (!p.metrics.count(m) || !std::isfinite(v) || std::abs(v) > 1e100) {
      ++counters_.errors;
      throw std::invalid_argument("unknown metric or invalid value");
    }
  }
  advance(now);
  ++counters_.messages;
  auto& r = dit->second;
  std::vector<Event> out;
  loss(now, out, &device);
  if (r.state != State::Active) return finish(std::move(out));
  r.last = now;
  // Window (now-10s, now]. Bound storage at floor(threshold)+1, retaining
  // newest.
  const double floodLimit = std::max(30.0 * 1000.0 / double(p.period), 20.0);
  const auto cap = std::size_t(std::floor(floodLimit)) + 1;
  while (!r.arrivals.empty() && now - r.arrivals.front() >= FloodWindow)
    r.arrivals.pop_front();
  if (r.arrivals.size() == cap) {
    r.arrivals.pop_front();
    ++counters_.floodSaturations;
  }
  r.arrivals.push_back(now);
  if (double(r.arrivals.size()) > floodLimit) {
    auto e = event(device, now, "FLOOD_DETECTED", "A-05",
                   "Message rate exceeds profile", Severity::Critical);
    e.details = {{"countAtLeast", double(r.arrivals.size())},
                 {"threshold", floodLimit},
                 {"windowMs", double(FloodWindow)}};
    out.push_back(std::move(e));
  }
  for (const auto& [m, v] : values) {
    const auto& q = p.metrics.at(m);
    auto& h = r.history[m];
    const bool low = v<q.warningMin, high = v> q.warningMax;
    if (low || high) {
      const bool critical = (low && q.criticalMin && v < *q.criticalMin) ||
                            (high && q.criticalMax && v > *q.criticalMax);
      auto e =
          event(device, now, "VALUE_OUT_OF_RANGE", "A-01",
                "Measurement outside configured range",
                critical ? Severity::Critical : Severity::Warning, m, q.unit);
      const double threshold = critical
                                   ? (low ? *q.criticalMin : *q.criticalMax)
                                   : (low ? q.warningMin : q.warningMax);
      e.details = {{"value", v}, {"threshold", threshold}};
      out.push_back(std::move(e));
    }
    if (!h.empty() && now - h.back().at > 2 * p.period)
      h.clear();  // discontinuity: restart window
    if (!h.empty() && q.maxDelta &&
        std::abs(v - h.back().value) > *q.maxDelta) {
      auto e =
          event(device, now, "SPIKE", "A-02", "Abrupt change in measurement",
                Severity::Warning, m, q.unit);
      e.details = {{"value", v},
                   {"previous", h.back().value},
                   {"delta", std::abs(v - h.back().value)},
                   {"threshold", *q.maxDelta},
                   {"intervalMs", double(now - h.back().at)}};
      out.push_back(std::move(e));
    }
    h.push_back({now, v});
    // Keep the nearest sample at/before the left boundary, if present.
    while (h.size() >= 2 && now - h[1].at >= config_.stuckWindow) h.pop_front();
    while (h.size() > config_.historyLimit) {
      h.pop_front();
      ++counters_.historyEvictions;
    }
    if (q.epsilon && h.size() >= config_.stuckMinSamples &&
        now - h.front().at >= config_.stuckWindow) {
      const auto mm = std::minmax_element(
          h.begin(), h.end(),
          [](const Sample& a, const Sample& b) { return a.value < b.value; });
      const double spread = mm.second->value - mm.first->value;
      if (spread <= *q.epsilon) {
        auto e = event(device, now, "STUCK_VALUE", "A-03",
                       "Measurement remains nearly unchanged",
                       Severity::Warning, m, q.unit);
        e.details = {{"value", v},
                     {"spread", spread},
                     {"threshold", *q.epsilon},
                     {"windowMs", double(now - h.front().at)},
                     {"minWindowMs", double(config_.stuckWindow)},
                     {"samples", double(h.size())}};
        out.push_back(std::move(e));
      }
    }
  }
  return finish(std::move(out));
}
}  // namespace ids
