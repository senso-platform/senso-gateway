#include "infrastructure/AppConfig.h"

#include <json-c/json.h>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
namespace iotid {
static std::string stringField(json_object* root, const char* name,
                               const std::string& fallback) {
  json_object* v = nullptr;
  if (!json_object_object_get_ex(root, name, &v)) return fallback;
  if (!v || !json_object_is_type(v, json_type_string))
    throw std::runtime_error(std::string("Config field must be a string: ") +
                             name);
  std::string result(json_object_get_string(v),
                     static_cast<size_t>(json_object_get_string_len(v)));
  if (result.find('\0') != std::string::npos)
    throw std::runtime_error("NUL is not allowed in configuration");
  return result;
}
AppConfig AppConfig::load(const std::string& path) {
  AppConfig c;
  std::ifstream in(path);
  if (!in) throw std::runtime_error("Cannot open configuration: " + path);
  std::ostringstream os;
  os << in.rdbuf();
  json_tokener* tok = json_tokener_new();
  if (!tok) throw std::runtime_error("Cannot allocate JSON parser");
  const std::string body = os.str();
  json_object* root =
      json_tokener_parse_ex(tok, body.c_str(), static_cast<int>(body.size()));
  bool ok = (json_tokener_get_error(tok) == json_tokener_success && root &&
             json_object_is_type(root, json_type_object));
  size_t consumed = json_tokener_get_parse_end(tok);
  for (size_t i = consumed; i < body.size(); ++i)
    if (!std::isspace(static_cast<unsigned char>(body[i]))) {
      ok = false;
      break;
    }
  json_tokener_free(tok);
  if (!ok) {
    if (root) json_object_put(root);
    throw std::runtime_error("Invalid JSON configuration");
  }
  try {
    c.host = stringField(root, "host", c.host);
    c.database = stringField(root, "database", c.database);
    c.owner = stringField(root, "default_owner", c.owner);
    c.certificate = stringField(root, "tls_cert", "");
    c.privateKey = stringField(root, "tls_key", "");
    json_object* p = nullptr;
    if (json_object_object_get_ex(root, "port", &p)) {
      if (!json_object_is_type(p, json_type_int) ||
          json_object_get_int64(p) < 1 || json_object_get_int64(p) > 65535)
        throw std::runtime_error("Invalid port");
      c.port = static_cast<unsigned short>(json_object_get_int(p));
    }
    if (c.database.empty() || c.owner.empty() || c.host.empty())
      throw std::runtime_error("Host, database, owner must not be empty");
    if (c.certificate.empty() != c.privateKey.empty())
      throw std::runtime_error(
          "TLS certificate and key must be specified together");
    if (!c.tls() && c.host != "127.0.0.1" && c.host != "localhost" &&
        c.host != "::1")
      throw std::runtime_error("Plain HTTP is allowed only on loopback");
    const char* reg = std::getenv("IOTID_REGISTRATION_TOKEN");
    const char* adm = std::getenv("IOTID_ADMIN_TOKEN");
    if (!reg || !adm || std::string(reg).size() < 32 ||
        std::string(adm).size() < 32)
      throw std::runtime_error(
          "Set IOTID_REGISTRATION_TOKEN and IOTID_ADMIN_TOKEN (at least 32 "
          "characters each)");
    if (std::string(reg) == std::string(adm))
      throw std::runtime_error("Registration and admin tokens must differ");
    json_object* mqtt = nullptr;
    if (json_object_object_get_ex(root, "mqtt", &mqtt)) {
      if (!mqtt || !json_object_is_type(mqtt, json_type_object))
        throw std::runtime_error("mqtt must be an object");
      json_object* enabled = nullptr;
      if (json_object_object_get_ex(mqtt, "enabled", &enabled)) {
        if (!json_object_is_type(enabled, json_type_boolean))
          throw std::runtime_error("mqtt.enabled must be boolean");
        c.mqttEnabled = json_object_get_boolean(enabled);
      }
      c.mqttHost = stringField(mqtt, "host", c.mqttHost);
      c.mqttCa = stringField(mqtt, "ca_file", c.mqttCa);
      c.mqttCert = stringField(mqtt, "cert_file", c.mqttCert);
      c.mqttKey = stringField(mqtt, "key_file", c.mqttKey);
      c.mqttClientId = stringField(mqtt, "client_id", c.mqttClientId);
      c.mqttForwardPrefix =
          stringField(mqtt, "forward_prefix", c.mqttForwardPrefix);
      json_object* v = nullptr;
      if (json_object_object_get_ex(mqtt, "port", &v)) {
        if (!json_object_is_type(v, json_type_int) ||
            json_object_get_int64(v) < 1 || json_object_get_int64(v) > 65535)
          throw std::runtime_error("Invalid mqtt.port");
        c.mqttPort = static_cast<unsigned short>(json_object_get_int(v));
      }
      if (json_object_object_get_ex(mqtt, "tls", &v)) {
        if (!json_object_is_type(v, json_type_boolean))
          throw std::runtime_error("mqtt.tls must be boolean");
        c.mqttTls = json_object_get_boolean(v);
      }
    }
    if (c.mqttEnabled) {
      const auto loopback = [](const std::string& host) {
        return host == "127.0.0.1" || host == "localhost" || host == "::1";
      };
      if (c.mqttHost.empty() || c.mqttClientId.empty() ||
          c.mqttClientId.size() > 64 || c.mqttForwardPrefix.empty() ||
          c.mqttForwardPrefix.front() == '/' ||
          c.mqttForwardPrefix.back() == '/' ||
          c.mqttForwardPrefix.find_first_of("+#") != std::string::npos ||
          c.mqttForwardPrefix.find("//") != std::string::npos ||
          c.mqttForwardPrefix.rfind("devices/", 0) == 0 ||
          c.mqttClientId.find_first_of("+#/") != std::string::npos)
        throw std::runtime_error(
            "Invalid MQTT host, client_id or forward_prefix");
      if (c.mqttCert.empty() != c.mqttKey.empty())
        throw std::runtime_error("MQTT cert and key must be set together");
      if (!c.mqttTls && !loopback(c.mqttHost))
        throw std::runtime_error(
            "MQTT without TLS is allowed only on loopback");
      if (!c.mqttTls && !c.mqttCert.empty())
        throw std::runtime_error("MQTT client certificate requires TLS");
      if (c.mqttTls && c.mqttCa.empty())
        throw std::runtime_error(
            "mqtt.ca_file is required for TLS certificate validation");
      const char* mqttUser = std::getenv("IOTID_MQTT_USERNAME");
      const char* mqttPass = std::getenv("IOTID_MQTT_PASSWORD");
      if (mqttUser && *mqttUser) c.mqttUsername = mqttUser;
      if (mqttPass && *mqttPass) c.mqttPassword = mqttPass;
      if (c.mqttUsername.empty() != c.mqttPassword.empty())
        throw std::runtime_error(
            "MQTT username and password must be set together");
      if (c.mqttUsername.empty() && c.mqttCert.empty())
        throw std::runtime_error(
            "MQTT relay requires credentials or a client certificate");
    }
    const char* hook = std::getenv("IOTID_MQTT_HOOK_TOKEN");
    if (hook && *hook) {
      if (std::string(hook).size() < 32 ||
          std::string(hook) == std::string(reg) ||
          std::string(hook) == std::string(adm))
        throw std::runtime_error(
            "Invalid IOTID_MQTT_HOOK_TOKEN (must be >=32 chars and distinct)");
      c.mqttHookToken = hook;
    }
    if (c.mqttEnabled && c.mqttHookToken.empty())
      throw std::runtime_error(
          "IOTID_MQTT_HOOK_TOKEN required when MQTT is enabled");
    c.registrationToken = reg;
    c.adminToken = adm;
  } catch (...) {
    json_object_put(root);
    throw;
  }
  json_object_put(root);
  return c;
}
}  // namespace iotid
