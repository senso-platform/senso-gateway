#include "ids/Json.h"

#include <openssl/rand.h>

#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
namespace ids {
namespace {
void check(bool b, const char* msg) {
  if (!b) throw std::invalid_argument(msg);
}
json_object* optional(json_object* obj, const char* key) {
  json_object* v = nullptr;
  return json_object_object_get_ex(obj, key, &v) ? v : nullptr;
}
std::optional<double> optNum(json_object* obj, const char* key) {
  auto* v = optional(obj, key);
  return v ? std::optional<double>(number(v)) : std::nullopt;
}
void str(json_object* obj, const char* k, const std::string& s) {
  put(obj, k, json_object_new_string_len(s.data(), int(s.size())));
}
void num(json_object* obj, const char* k, double v) {
  put(obj, k, json_object_new_double(v));
}
void intv(json_object* obj, const char* k, Ms v) {
  put(obj, k, json_object_new_int64(v));
}
void keys(json_object* obj, std::initializer_list<const char*> allowed) {
  check(json_object_is_type(obj, json_type_object), "expected JSON object");
  json_object_object_foreach(obj, k, v) {
    (void)v;
    bool found = false;
    for (auto* a : allowed)
      if (std::string(k) == a) found = true;
    check(found, "unknown configuration field");
  }
}
}  // namespace
Json parse(const std::string& s) {
  check(s.size() <= 4 * 1024 * 1024, "JSON too large");
  std::unique_ptr<json_tokener, decltype(&json_tokener_free)> t(
      json_tokener_new_ex(32), json_tokener_free);
  if (!t) throw std::bad_alloc();
  json_tokener_set_flags(t.get(),
                         JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
  Json j(json_tokener_parse_ex(t.get(), s.c_str(), int(s.size() + 1)));
  check(json_tokener_get_error(t.get()) == json_tokener_success && j &&
            json_object_is_type(j.get(), json_type_object),
        "invalid JSON object");
  for (std::size_t i = json_tokener_get_parse_end(t.get()); i < s.size(); ++i)
    check(std::isspace(static_cast<unsigned char>(s[i])),
          "trailing JSON content");
  return j;
}
Json object() { return Json(json_object_new_object()); }
json_object* field(json_object* obj, const char* key) {
  auto* v = optional(obj, key);
  if (!v) throw std::invalid_argument(std::string("missing field: ") + key);
  return v;
}
std::string text(json_object* obj, const char* key) {
  auto* v = field(obj, key);
  check(json_object_is_type(v, json_type_string), "expected string");
  return {json_object_get_string(v),
          std::size_t(json_object_get_string_len(v))};
}
Ms integer(json_object* obj, const char* key) {
  auto* v = field(obj, key);
  check(json_object_is_type(v, json_type_int), "expected integer");
  return json_object_get_int64(v);
}
double number(json_object* v) {
  check(json_object_is_type(v, json_type_double) ||
            json_object_is_type(v, json_type_int),
        "expected number");
  double n = json_object_get_double(v);
  check(std::isfinite(n), "non-finite number");
  return n;
}
void put(json_object* obj, const char* k, json_object* value) {
  if (json_object_object_add(obj, k, value) != 0) {
    if (value) json_object_put(value);
    throw std::runtime_error("JSON allocation failed");
  }
}
Config loadConfig(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::invalid_argument("cannot open config");
  std::string s;
  char ch;
  while (in.get(ch)) {
    if (s.size() >= 4 * 1024 * 1024)
      throw std::invalid_argument("config too large");
    s += ch;
  }
  auto j = parse(s);
  auto* root = j.get();
  keys(root, {"gatewayId", "version", "cooldownMs", "stuckWindowMs",
              "historyLimit", "stuckMinSamples", "devices"});
  Config c;
  c.gatewayId = text(root, "gatewayId");
  c.version = text(root, "version");
  c.cooldown = integer(root, "cooldownMs");
  c.stuckWindow = integer(root, "stuckWindowMs");
  c.historyLimit = std::size_t(integer(root, "historyLimit"));
  c.stuckMinSamples = std::size_t(integer(root, "stuckMinSamples"));
  auto* ds = field(root, "devices");
  check(json_object_is_type(ds, json_type_object), "devices must be object");
  json_object_object_foreach(ds, d, p) {
    keys(p, {"state", "periodMs", "metrics"});
    DeviceProfile dp;
    dp.state = parseState(text(p, "state"));
    dp.period = integer(p, "periodMs");
    auto* ms = field(p, "metrics");
    check(json_object_is_type(ms, json_type_object), "metrics must be object");
    json_object_object_foreach(ms, m, q) {
      keys(q, {"unit", "warningMin", "warningMax", "criticalMin", "criticalMax",
               "maxDelta", "epsilon"});
      dp.metrics.emplace(
          m, MetricProfile{text(q, "unit"), number(field(q, "warningMin")),
                           number(field(q, "warningMax")),
                           optNum(q, "criticalMin"), optNum(q, "criticalMax"),
                           optNum(q, "maxDelta"), optNum(q, "epsilon")});
    }
    c.devices.emplace(d, std::move(dp));
  }
  validate(c);
  return c;
}
std::map<std::string, double> values(json_object* obj) {
  check(json_object_is_type(obj, json_type_object), "metrics must be object");
  std::map<std::string, double> v;
  json_object_object_foreach(obj, k, n) { v.emplace(k, number(n)); }
  return v;
}
std::string uuid7(Ms epoch) {
  check(epoch >= 0 && epoch < (1LL << 48), "UUID time outside range");
  std::array<unsigned char, 16> b{};
  if (RAND_bytes(b.data(), int(b.size())) != 1)
    throw std::runtime_error("RAND_bytes failed");
  for (int i = 5; i >= 0; --i) {
    b[i] = static_cast<unsigned char>(epoch & 255);
    epoch >>= 8;
  }
  b[6] = (b[6] & 15) | 0x70;
  b[8] = (b[8] & 63) | 0x80;
  const char* hex = "0123456789abcdef";
  std::string s;
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) s += '-';
    s += hex[b[i] >> 4];
    s += hex[b[i] & 15];
  }
  return s;
}
std::string utc(Ms epoch) {
  std::time_t sec = epoch / 1000;
  std::tm tm{};
  if (!gmtime_r(&sec, &tm)) throw std::runtime_error("invalid UTC");
  char base[32], out[48];
  if (!std::strftime(base, sizeof base, "%Y-%m-%dT%H:%M:%S", &tm))
    throw std::runtime_error("UTC format failed");
  std::snprintf(out, sizeof out, "%s.%03lldZ", base, (long long)(epoch % 1000));
  return out;
}
Json envelope(const Event& e, const std::string& gateway,
              const std::string& boot, Ms epoch, std::uint64_t seq) {
  return EnvelopeAtUtc(e, gateway, boot, epoch + e.at, epoch + e.at, seq);
}
Json EnvelopeAtUtc(const Event& e, const std::string& gateway,
                   const std::string& boot, Ms detected_at_utc, Ms sent_at_utc,
                   std::uint64_t seq) {
  check(detected_at_utc >= 0 && detected_at_utc < (1LL << 48),
        "detectedAt outside supported range");
  check(sent_at_utc >= 0 && sent_at_utc < (1LL << 48),
        "sentAt outside supported range");
  check(seq <= static_cast<std::uint64_t>(std::numeric_limits<Ms>::max()),
        "sequence outside supported range");
  auto j = object();
  auto* o = j.get();
  intv(o, "schemaVersion", 1);
  str(o, "messageId", uuid7(sent_at_utc));
  str(o, "gatewayId", gateway);
  str(o, "type", "SECURITY_EVENT");
  str(o, "sentAt", utc(sent_at_utc));
  str(o, "bootId", boot);
  intv(o, "seq", Ms(seq));
  put(o, "signature", nullptr);
  auto p = object();
  str(p.get(), "deviceId", e.device);
  str(p.get(), "severity", name(e.severity));
  str(p.get(), "code", e.code);
  str(p.get(), "message", e.message);
  str(p.get(), "detectedAt", utc(detected_at_utc));
  auto d = object();
  str(d.get(), "name", "gateway-ids");
  str(d.get(), "version", "0.1");
  put(p.get(), "detector", d.release());
  auto details = object();
  str(details.get(), "ruleId", e.rule);
  if (!e.metric.empty()) str(details.get(), "metric", e.metric);
  if (!e.unit.empty()) str(details.get(), "unit", e.unit);
  for (const auto& [k, v] : e.details) num(details.get(), k.c_str(), v);
  put(p.get(), "details", details.release());
  put(o, "payload", p.release());
  return j;
}
std::string dump(json_object* obj) {
  return json_object_to_json_string_ext(obj, JSON_C_TO_STRING_PLAIN);
}
}  // namespace ids
