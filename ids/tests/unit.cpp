#include <algorithm>
#include <iostream>
#include <stdexcept>

#include "ids/Detector.h"
#include "ids/Json.h"
using namespace ids;
#define CHECK(x)                                                              \
  do {                                                                        \
    if (!(x))                                                                 \
      throw std::runtime_error("line " + std::to_string(__LINE__) + ": " #x); \
  } while (false)
Config cfg() {
  Config c;
  c.gatewayId = "gw-demo";
  c.version = "1";
  c.devices["sensor-001"].metrics["temperature"] = {"Cel", 0,  80, -10,
                                                    100,   10, 0.1};
  return c;
}
auto s(Detector& d, Ms t, double v) {
  return d.ingest(t, "sensor-001", {{"temperature", v}});
}
bool has(const std::vector<Event>& es, const char* code) {
  return std::any_of(es.begin(), es.end(),
                     [&](auto& e) { return e.code == code; });
}
int main() {
  try {
    {
      Detector d(cfg());
      CHECK(s(d, 0, 0).empty());
      CHECK(s(d, 15000, 80).empty());
      auto w = s(d, 30000, 81);
      CHECK(w.size() == 1 && w[0].severity == Severity::Warning);
      auto c = s(d, 35000, 120);
      CHECK(c.size() == 2 && c[0].severity == Severity::Critical &&
            c[0].code == "VALUE_OUT_OF_RANGE");
      CHECK(s(d, 40000, 120).empty());
      CHECK(has(s(d, 95000, 120), "VALUE_OUT_OF_RANGE"));
    }
    {
      Detector d(cfg());
      CHECK(s(d, 0, 20).empty());
      CHECK(s(d, 5000, 30).empty());
      CHECK(has(s(d, 10000, 41), "SPIKE"));
      CHECK(s(d, 20001, 20).empty());
    }
    {
      Detector d(cfg());
      for (Ms t = 0; t < 300000; t += 5000) CHECK(s(d, t, 20).empty());
      CHECK(has(s(d, 300000, 20), "STUCK_VALUE"));
      CHECK(s(d, 305000, 20).empty());
    }
    {
      auto c = cfg();
      c.historyLimit = 5;
      Detector d(c);
      for (Ms t = 0; t <= 600000; t += 5000) CHECK(s(d, t, 20).empty());
      CHECK(d.counters().historyEvictions > 0);
    }
    {
      Detector d(cfg());
      CHECK(d.tick(30000).empty());
      CHECK(has(d.tick(30001), "DEVICE_LOST"));
      CHECK(d.tick(31000).empty());
      d.setState(32000, "sensor-001", State::Suspended);
      CHECK(d.tick(100000).empty());
      d.setState(100000, "sensor-001", State::Active);
      CHECK(d.tick(130000).empty());
      CHECK(has(d.tick(130001), "DEVICE_LOST"));
    }
    {
      Detector d(cfg());
      for (int i = 0; i < 20; ++i) CHECK(s(d, Ms(i) * 400, 20).empty());
      auto e = s(d, 8000, 20);
      CHECK(e.size() == 1 && e[0].code == "FLOOD_DETECTED" &&
            e[0].severity == Severity::Critical);
      for (int i = 0; i < 100; ++i) s(d, 8000, 20);
      CHECK(d.counters().floodSaturations > 0);
      CHECK(s(d, 18000, 20).empty());
    }
    {
      Detector d(cfg());
      CHECK(s(d, 100, 20).empty());
      try {
        s(d, 99, 20);
        CHECK(false);
      } catch (const std::invalid_argument&) {
      }
      auto c = cfg();
      c.devices.begin()->second.period = 0;
      try {
        d.reconfigure(c, 200);
        CHECK(false);
      } catch (const std::invalid_argument&) {
      }
      CHECK(d.config().version == "1");
      CHECK(has(s(d, 200, 35), "SPIKE"));
    }
    {
      Detector d(cfg());
      for (Ms t = 0; t <= 600000; t += 5000)
        CHECK(s(d, t, 20 + double((t / 5000) % 10) * 0.5).empty());
      CHECK(d.counters().emitted.empty());
    }
    {
      auto c = cfg();
      c.devices["sensor-002"] = c.devices["sensor-001"];
      Detector d(c);
      s(d, 0, 20);
      CHECK(d.ingest(5000, "sensor-002", {{"temperature", 70}}).empty());
      CHECK(s(d, 5000, 21).empty());
    }
    {
      Detector d(cfg());
      auto e = s(d, 0, -11);
      CHECK(e.size() == 1 && e[0].severity == Severity::Critical);
    }
    {
      Detector d(cfg());
      auto e = s(d, 0, -10);
      CHECK(e.size() == 1 && e[0].severity == Severity::Warning);
    }
    {
      Detector d(cfg());
      auto e = s(d, 0, 100);
      CHECK(e.size() == 1 && e[0].severity == Severity::Warning);
    }
    {
      Detector d(cfg());
      for (Ms t = 0; t <= 600000; t += 5000) {
        double v = 20 + ((t / 5000) % 2) * .2;
        CHECK(s(d, t, v).empty());
      }
    }
    {
      Detector d(cfg());
      for (Ms t = 0; t < 300000; t += 5000) CHECK(s(d, t, 20).empty());
      CHECK(s(d, 310001, 20).empty());
    }  // gap resets history
    {
      auto c = cfg();
      c.devices["sensor-001"].metrics["humidity"] = {"%", 0,  100, {},
                                                     {},  {}, {}};
      Detector d(c);
      for (int i = 0; i < 20; ++i)
        CHECK(d.ingest(i * 400, "sensor-001",
                       {{"temperature", 20}, {"humidity", 40}})
                  .empty());
      CHECK(d.counters().messages == 20);
      auto e = d.ingest(8000, "sensor-001",
                        {{"temperature", 120}, {"humidity", 40}});
      CHECK(e.size() == 3 && e[0].severity == Severity::Critical &&
            e[1].severity == Severity::Critical &&
            e[2].severity == Severity::Warning);
    }
    {
      auto c = cfg();
      c.cooldown = 0;
      Detector d(c);
      for (int i = 0; i < 20; ++i) CHECK(s(d, i * 500, 20).empty());
      CHECK(s(d, 10000, 20).empty());
    }  // (t-10s,t]
    {
      Detector d(cfg());
      d.setState(0, "sensor-001", State::Deleted);
      CHECK(s(d, 5000, 150).empty());
      CHECK(d.tick(999999).empty());
    }
    {
      Detector d(cfg());
      const auto events = s(d, 0, 120);
      CHECK(events.size() == 1);
      const auto boot = uuid7(1767225600000LL);
      auto event = EnvelopeAtUtc(events[0], "gw-demo", boot, 1767225600123LL,
                                 1767225601456LL, 42);
      CHECK(text(event.get(), "bootId") == boot);
      CHECK(integer(event.get(), "seq") == 42);
      CHECK(text(event.get(), "sentAt") == "2026-01-01T00:00:01.456Z");
      CHECK(text(field(event.get(), "payload"), "detectedAt") ==
            "2026-01-01T00:00:00.123Z");
      CHECK(text(event.get(), "messageId").at(14) == '7');
    }
    std::cout << "All detector scenarios passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
