#pragma once
#include <json-c/json.h>

#include <memory>

#include "ids/Detector.h"
namespace ids {
struct JsonDeleter {
  void operator()(json_object* p) const {
    if (p) json_object_put(p);
  }
};
using Json = std::unique_ptr<json_object, JsonDeleter>;
Json parse(const std::string& text);
Json object();
json_object* field(json_object* obj, const char* key);
std::string text(json_object* obj, const char* key);
Ms integer(json_object* obj, const char* key);
double number(json_object* obj);
void put(json_object* obj, const char* key, json_object* value);
Config loadConfig(const std::string& path);
std::map<std::string, double> values(json_object* obj);
std::string uuid7(Ms epochMs);
std::string utc(Ms epochMs);
Json envelope(const Event& e, const std::string& gateway,
              const std::string& boot, Ms epoch, std::uint64_t seq);
// Gateway adapter: supply the shared boot ID and sequence, and explicit UTC
// timestamps in epoch milliseconds. Persist the returned envelope for retries.
Json EnvelopeAtUtc(const Event& event, const std::string& gateway,
                   const std::string& boot, Ms detected_at_utc, Ms sent_at_utc,
                   std::uint64_t seq);
std::string dump(json_object* obj);
}  // namespace ids
