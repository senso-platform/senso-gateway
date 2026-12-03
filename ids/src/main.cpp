#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "ids/Detector.h"
#include "ids/Json.h"
using namespace ids;
using Clock = std::chrono::steady_clock;
namespace {
// Fixed-capacity rolling latency sample. No growth during a long run.
struct Timing {
  std::deque<double> recent;
  std::uint64_t total = 0;
  double max = 0;
  void record(double ms) {
    ++total;
    max = std::max(max, ms);
    if (recent.size() == 100000) recent.pop_front();
    recent.push_back(ms);
  }
  Json report() const {
    auto j = object();
    std::vector<double> s(recent.begin(), recent.end());
    std::sort(s.begin(), s.end());
    auto add = [&](const char* k, double x) {
      put(j.get(), k, json_object_new_double(x));
    };
    auto p = [&](double q) {
      return s.empty() ? 0.0 : s[std::size_t(std::ceil(q * s.size())) - 1];
    };
    put(j.get(), "operations", json_object_new_int64(total));
    put(j.get(), "sampleCount", json_object_new_int64(s.size()));
    add("p95Ms", p(.95));
    add("p99Ms", p(.99));
    add("maxMs", max);
    return j;
  }
};
void counts(json_object* o, const char* key,
            const std::map<std::string, std::uint64_t>& m) {
  auto j = object();
  for (const auto& [k, v] : m)
    put(j.get(), k.c_str(), json_object_new_int64(v));
  put(o, key, j.release());
}
// Linux resets VmHWM on exec; getrusage can include the launcher's peak RSS.
long peakRssKiB(long fallback) {
  std::ifstream status("/proc/self/status");
  std::string key;
  while (status >> key) {
    if (key == "VmHWM:") {
      long value = 0;
      if (status >> value && value > 0) return value;
      break;
    }
    std::string rest;
    std::getline(status, rest);
  }
  return fallback;
}
bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) {
  namespace fs = std::filesystem;
  if (fs::weakly_canonical(a) == fs::weakly_canonical(b)) return true;
  return fs::exists(a) && fs::exists(b) && fs::equivalent(a, b);
}
void line(std::ostream& out, const std::string& s) {
  out << s << '\n';
  out.flush();
  if (!out) throw std::runtime_error("output write failed");
}
}  // namespace
int main(int argc, char** argv) {
  if (argc != 5) {
    std::cerr
        << "Usage: ids-poc CONFIG INPUT.jsonl EVENTS.jsonl METRICS.json\n";
    return 2;
  }
  try {
    Detector engine(loadConfig(argv[1]));
    std::ifstream file;
    std::istream* input = &std::cin;
    if (std::string(argv[2]) != "-") {
      file.open(argv[2]);
      if (!file) throw std::runtime_error("cannot open input");
      input = &file;
    }
    // Avoid truncating input/configuration via a relative path or existing
    // symlink.
    if (samePath(argv[3], argv[4]) || samePath(argv[3], argv[1]) ||
        samePath(argv[4], argv[1]) ||
        (std::string(argv[2]) != "-" &&
         (samePath(argv[3], argv[2]) || samePath(argv[4], argv[2]))))
      throw std::invalid_argument("input and output paths must differ");
    std::ofstream events(argv[3]);
    std::ofstream metrics(argv[4]);
    if (!events || !metrics) throw std::runtime_error("cannot open outputs");
    // Replay clock, deliberately historical: not the current UTC of the actual
    // gateway.
    constexpr Ms epoch = 1767225600000LL;  // 2026-01-01 UTC
    const auto boot = uuid7(epoch);
    std::uint64_t seq = 0, rejected = 0, actionCount = 0;
    Timing ingestTiming, tickTiming;
    std::optional<Config> previous;
    auto start = Clock::now();
    const auto cpuStart = std::clock();
    std::string row;
    std::size_t lineNo = 0;
    while (std::getline(*input, row)) {
      ++lineNo;
      if (row.empty()) continue;
      std::vector<Event> generated;
      try {
        auto j = parse(row);
        const auto op = text(j.get(), "op");
        const auto now = integer(j.get(), "atMs");
        if (op == "sample") {
          const auto device = text(j.get(), "deviceId");
          auto v = values(field(j.get(), "metrics"));
          auto t = Clock::now();
          generated = engine.ingest(now, device, v);
          ingestTiming.record(
              std::chrono::duration<double, std::milli>(Clock::now() - t)
                  .count());
        } else if (op == "tick") {
          auto t = Clock::now();
          generated = engine.tick(now);
          tickTiming.record(
              std::chrono::duration<double, std::milli>(Clock::now() - t)
                  .count());
        } else if (op == "state") {
          engine.setState(now, text(j.get(), "deviceId"),
                          parseState(text(j.get(), "state")));
          ++actionCount;
        } else if (op == "reload" || op == "rollback") {
          Config next;
          if (op == "reload")
            next = loadConfig(text(j.get(), "path"));
          else {
            if (!previous) throw std::invalid_argument("no previous config");
            next = *previous;
          }
          if (next.gatewayId != engine.config().gatewayId)
            throw std::invalid_argument("gatewayId change requires restart");
          Config old = engine.config();
          engine.reconfigure(std::move(next), now);
          previous = std::move(old);
          ++actionCount;
          std::cerr << "line " << lineNo << ": " << op
                    << " applied, version=" << engine.config().version << '\n';
        } else
          throw std::invalid_argument("unknown operation");
      } catch (const std::invalid_argument&) {
        ++rejected;
        std::cerr << "line " << lineNo
                  << ": rejected input/configuration (no payload logged)\n";
        continue;
      } catch (const std::runtime_error&) {
        throw;
      }  // I/O/internal errors are fatal
      for (const auto& e : generated) {
        auto j = envelope(e, engine.config().gatewayId, boot, epoch, seq++);
        line(events, dump(j.get()));
      }
    }
    if (input->bad()) throw std::runtime_error("input read failed");
    const double wall =
        std::chrono::duration<double>(Clock::now() - start).count();
    const double cpu = double(std::clock() - cpuStart) / CLOCKS_PER_SEC;
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0)
      throw std::runtime_error("getrusage failed");
    auto j = object();
    auto* o = j.get();
    const auto& c = engine.counters();
    put(o, "processed", json_object_new_int64(c.messages));
    put(o, "rejected", json_object_new_int64(rejected));
    put(o, "emittedTotal", json_object_new_int64(seq));
    put(o, "suppressed", json_object_new_int64(c.suppressed));
    put(o, "historyEvictions", json_object_new_int64(c.historyEvictions));
    put(o, "floodSaturations", json_object_new_int64(c.floodSaturations));
    put(o, "configOrStateChanges", json_object_new_int64(actionCount));
    counts(o, "detectionsByCode", c.detections);
    counts(o, "emittedByCode", c.emitted);
    counts(o, "emittedBySeverity", c.levels);
    put(o, "ingestLatency", ingestTiming.report().release());
    put(o, "tickLatency", tickTiming.report().release());
    put(o, "wallSeconds", json_object_new_double(wall));
    put(o, "cpuSeconds", json_object_new_double(cpu));
    put(o, "cpuPercentOneCore",
        json_object_new_double(wall > 0 ? 100 * cpu / wall : 0));
    put(o, "peakRssKiB", json_object_new_int64(peakRssKiB(usage.ru_maxrss)));
    put(o, "rusagePeakRssKiB", json_object_new_int64(usage.ru_maxrss));
    line(metrics, dump(o));
    return rejected ? 3 : 0;
  } catch (const std::exception& e) {
    std::cerr << "Fatal: " << e.what() << '\n';
    return 1;
  }
}
