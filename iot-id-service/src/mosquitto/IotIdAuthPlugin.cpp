// Mosquitto plugin API v5 (Mosquitto >= 2.0).
// One broker listener is dedicated to this plugin; do not combine with
// password_file/acl_file or additional authentication plugins.
#include <curl/curl.h>
#include <json-c/json.h>
#include <mosquitto.h>
#include <mosquitto_broker.h>
#include <mosquitto_plugin.h>
#include <openssl/crypto.h>

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>

namespace {
constexpr char kPresenceTopic[] = "gateway/internal/presence";
struct Config {
  mosquitto_plugin_id_t* identifier = nullptr;
  std::string apiBase;
  std::string caFile;
  std::string hookToken;
  std::string relayUsername;
  std::string relayClientId;
  std::string relayPassword;
  std::string gatewayUsername;
  std::string gatewayClientId;
  std::string gatewayPassword;
  std::string outputPrefix;
  // Broker callbacks execute on the broker thread. Track connection objects,
  // not only usernames, so an old duplicate session cannot remove its
  // replacement.
  std::map<const mosquitto*, std::string> sessions;
  std::chrono::steady_clock::time_point nextPresence{};
};
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

bool constantEqual(std::string_view a, std::string_view b) {
  return a.size() == b.size() &&
         CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}
bool uuid(std::string_view s) {
  if (s.size() != 36) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (s[i] != '-') return false;
    } else if (!((s[i] >= '0' && s[i] <= '9') ||
                 (s[i] >= 'a' && s[i] <= 'f'))) {
      return false;
    }
  }
  return true;
}
bool deviceTopic(std::string_view username, std::string_view topic) {
  return uuid(username) && topic == std::string("devices/") +
                                        std::string(username) + "/telemetry";
}
bool outputTopic(const Config& config, std::string_view topic) {
  const auto prefix = config.outputPrefix + "/";
  return topic.size() == prefix.size() + 36 &&
         topic.substr(0, prefix.size()) == prefix &&
         uuid(topic.substr(prefix.size()));
}
bool isLoopbackHttp(const std::string& url) {
  static const std::string prefix = "http://127.0.0.1:";
  if (url.rfind(prefix, 0) != 0) return false;
  const auto port = std::string_view(url).substr(prefix.size());
  if (port.empty() || port.size() > 5) return false;
  unsigned p = 0;
  for (const unsigned char digit : port) {
    if (digit < '0' || digit > '9') return false;
    p = p * 10 + digit - '0';
  }
  return p > 0 && p < 65536;
}
bool isHttpsBase(const std::string& url) {
  if (url.rfind("https://", 0) != 0 || url.size() <= 8 || url.size() > 256)
    return false;
  const std::string_view host(url.data() + 8, url.size() - 8);
  // Only an authority is permitted: no credentials, path, query or fragments.
  if (host.find_first_of("/@?#\\\r\n\t ") != std::string_view::npos)
    return false;
  return true;
}
std::string option(mosquitto_opt* options, int count, const char* key,
                   const char* fallback = "") {
  std::string found(fallback);
  for (int i = 0; i < count; ++i) {
    if (options[i].key && std::strcmp(options[i].key, key) == 0) {
      if (!options[i].value) return {};
      found = options[i].value;
    }
  }
  return found;
}
std::string requiredEnv(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}
size_t writeResponse(char* data, size_t size, size_t count, void* user) {
  auto* output = static_cast<std::string*>(user);
  const size_t bytes = size * count;
  if ((size && bytes / size != count) || bytes > 2048 - output->size())
    return 0;
  output->append(data, bytes);
  return bytes;
}

// Every device CONNECT and PUBLISH is decided by the current SQLite registry.
// Never reuse a cached successful decision: BLOCK must affect existing
// sessions.
bool hookAllows(const Config& config, std::string_view path, const char* id,
                const char* key, const char* topic) {
  Json request(json_object_new_object(), json_object_put);
  if (!request) return false;
  json_object_object_add(request.get(), "iot_id", json_object_new_string(id));
  if (key)
    json_object_object_add(request.get(), "access_key",
                           json_object_new_string(key));
  if (topic)
    json_object_object_add(request.get(), "topic",
                           json_object_new_string(topic));
  const char* body =
      json_object_to_json_string_ext(request.get(), JSON_C_TO_STRING_PLAIN);
  if (!body) return false;

  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(),
                                                           curl_easy_cleanup);
  if (!curl) return false;
  const std::string url = config.apiBase + std::string(path);
  const std::string bearer = "Authorization: Bearer " + config.hookToken;
  curl_slist* raw =
      curl_slist_append(nullptr, "Content-Type: application/json");
  if (!raw) return false;
  curl_slist* more = curl_slist_append(raw, bearer.c_str());
  if (!more) {
    curl_slist_free_all(raw);
    return false;
  }
  std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
      more, curl_slist_free_all);
  std::string reply;
  curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(curl.get(), CURLOPT_POST, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body);
  curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE,
                   static_cast<long>(std::strlen(body)));
  curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 500L);
  curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 1500L);
  curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl.get(), CURLOPT_PROXY,
                   "");  // never proxy the hook token
  curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
  curl_easy_setopt(curl.get(), CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
  if (!config.caFile.empty())
    curl_easy_setopt(curl.get(), CURLOPT_CAINFO, config.caFile.c_str());
  curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeResponse);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &reply);
  if (curl_easy_perform(curl.get()) != CURLE_OK) return false;
  long status = 0;
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
  if (status != 200) return false;
  json_tokener* tok = json_tokener_new();
  if (!tok) return false;
  json_object* value =
      json_tokener_parse_ex(tok, reply.c_str(), static_cast<int>(reply.size()));
  bool valid = json_tokener_get_error(tok) == json_tokener_success;
  const size_t end = json_tokener_get_parse_end(tok);
  for (size_t i = end; i < reply.size(); ++i) {
    if (!std::isspace(static_cast<unsigned char>(reply[i]))) valid = false;
  }
  json_tokener_free(tok);
  Json result(value, json_object_put);
  if (!valid || !result || !json_object_is_type(result.get(), json_type_object))
    return false;
  json_object* allowed = nullptr;
  return json_object_object_get_ex(result.get(), "allowed", &allowed) &&
         json_object_is_type(allowed, json_type_boolean) &&
         json_object_get_boolean(allowed);
}

int onAuth(int event, void* raw, void* user) {
  if (event != MOSQ_EVT_BASIC_AUTH || !raw || !user) return MOSQ_ERR_AUTH;
  auto* config = static_cast<Config*>(user);
  auto* auth = static_cast<mosquitto_evt_basic_auth*>(raw);
  if (!auth->username || !auth->password || !auth->client) return MOSQ_ERR_AUTH;
  const char* clientid = mosquitto_client_id(auth->client);
  if (!clientid) return MOSQ_ERR_AUTH;
  try {
    const std::string_view username(auth->username);
    const std::string_view password(auth->password);
    if (username == config->relayUsername)
      return std::string_view(clientid) == config->relayClientId &&
                     constantEqual(password, config->relayPassword)
                 ? MOSQ_ERR_SUCCESS
                 : MOSQ_ERR_AUTH;
    if (username == config->gatewayUsername)
      return std::string_view(clientid) == config->gatewayClientId &&
                     constantEqual(password, config->gatewayPassword)
                 ? MOSQ_ERR_SUCCESS
                 : MOSQ_ERR_AUTH;
    if (!uuid(username) ||
        std::string_view(clientid) !=
            std::string("device-") + std::string(username) ||
        password.empty() || password.size() > 256)
      return MOSQ_ERR_AUTH;
    if (!hookAllows(*config, "/api/v1/internal/mqtt/authenticate",
                    auth->username, auth->password, nullptr))
      return MOSQ_ERR_AUTH;
    config->sessions[auth->client] = std::string(username);
    return MOSQ_ERR_SUCCESS;
  } catch (...) {
    return MOSQ_ERR_AUTH;
  }
}
int onAcl(int event, void* raw, void* user) {
  if (event != MOSQ_EVT_ACL_CHECK || !raw || !user) return MOSQ_ERR_ACL_DENIED;
  auto* config = static_cast<Config*>(user);
  auto* check = static_cast<mosquitto_evt_acl_check*>(raw);
  const char* name = mosquitto_client_username(check->client);
  if (!name || !check->topic) return MOSQ_ERR_ACL_DENIED;
  try {
    const std::string_view username(name), topic(check->topic);
    bool allowed = false;
    if (username == config->relayUsername) {
      if (check->access == MOSQ_ACL_SUBSCRIBE ||
          check->access == MOSQ_ACL_UNSUBSCRIBE)
        allowed = topic == "devices/+/telemetry";
      else if (check->access == MOSQ_ACL_READ)
        allowed = topic.size() == 54 && topic.substr(0, 8) == "devices/" &&
                  topic.substr(44) == "/telemetry" && uuid(topic.substr(8, 36));
      else if (check->access == MOSQ_ACL_WRITE)
        allowed =
            outputTopic(*config, topic) && check->qos == 1 && !check->retain;
    } else if (username == config->gatewayUsername) {
      if (check->access == MOSQ_ACL_SUBSCRIBE ||
          check->access == MOSQ_ACL_UNSUBSCRIBE)
        allowed =
            topic == config->outputPrefix + "/+" || topic == kPresenceTopic;
      else if (check->access == MOSQ_ACL_READ)
        allowed = outputTopic(*config, topic) || topic == kPresenceTopic;
    } else if (deviceTopic(username, topic) &&
               check->access == MOSQ_ACL_WRITE && check->qos == 1 &&
               !check->retain) {
      // Do not log credentials. The broker already authenticated them at
      // CONNECT.
      allowed = hookAllows(*config, "/api/v1/internal/mqtt/authorize", name,
                           nullptr, check->topic);
    }
    return allowed ? MOSQ_ERR_SUCCESS : MOSQ_ERR_ACL_DENIED;
  } catch (...) {
    return MOSQ_ERR_ACL_DENIED;
  }
}
int onDisconnect(int event, void* raw, void* user) {
  if (event != MOSQ_EVT_DISCONNECT || !raw || !user) return MOSQ_ERR_INVAL;
  auto* config = static_cast<Config*>(user);
  config->sessions.erase(static_cast<mosquitto_evt_disconnect*>(raw)->client);
  return MOSQ_ERR_SUCCESS;
}
int onTick(int event, void*, void* user) {
  if (event != MOSQ_EVT_TICK || !user) return MOSQ_ERR_INVAL;
  auto* config = static_cast<Config*>(user);
  try {
    const auto now = std::chrono::steady_clock::now();
    if (now < config->nextPresence) return MOSQ_ERR_SUCCESS;
    config->nextPresence = now + std::chrono::seconds(5);
    std::set<std::string> ids;
    for (const auto& entry : config->sessions) ids.insert(entry.second);
    Json payload(json_object_new_object(), json_object_put);
    Json list(json_object_new_array(), json_object_put);
    if (!payload || !list) return MOSQ_ERR_NOMEM;
    // Never send a truncated snapshot: absent devices mean disconnected.
    json_object_object_add(payload.get(), "complete",
                           json_object_new_boolean(ids.size() <= 100));
    if (ids.size() <= 100) {
      for (const auto& id : ids) {
        if (json_object_array_add(list.get(),
                                  json_object_new_string(id.c_str())) != 0)
          return MOSQ_ERR_NOMEM;
      }
    }
    json_object_object_add(payload.get(), "ids", list.release());
    const char* text =
        json_object_to_json_string_ext(payload.get(), JSON_C_TO_STRING_PLAIN);
    if (!text) return MOSQ_ERR_NOMEM;
    return mosquitto_broker_publish_copy(nullptr, kPresenceTopic,
                                         static_cast<int>(std::strlen(text)),
                                         text, 1, false, nullptr);
  } catch (...) {
    return MOSQ_ERR_NOMEM;
  }
}
}  // namespace

extern "C" {
int mosquitto_plugin_version(int count, const int* versions) {
  for (int i = 0; i < count; ++i)
    if (versions && versions[i] == 5) return 5;
  return -1;
}
int mosquitto_plugin_init(mosquitto_plugin_id_t* id, void** data,
                          struct mosquitto_opt* options, int count) {
  if (!id || !data || count < 0) return MOSQ_ERR_INVAL;
  try {
    auto config = std::make_unique<Config>();
    config->identifier = id;
    config->apiBase = option(options, count, "api_base");
    config->caFile = option(options, count, "api_ca_file");
    config->relayUsername =
        option(options, count, "relay_username", "iot-id-relay");
    config->relayClientId =
        option(options, count, "relay_client_id", "iot-id-relay");
    config->gatewayUsername =
        option(options, count, "gateway_username", "gateway-test");
    config->gatewayClientId =
        option(options, count, "gateway_client_id", "gateway-test");
    config->outputPrefix =
        option(options, count, "forward_prefix", "gateway/input");
    config->hookToken = requiredEnv("IOTID_MQTT_HOOK_TOKEN");
    config->relayPassword = requiredEnv("IOTID_BROKER_RELAY_PASSWORD");
    config->gatewayPassword = requiredEnv("IOTID_BROKER_GATEWAY_PASSWORD");
    if ((!isLoopbackHttp(config->apiBase) && !isHttpsBase(config->apiBase)) ||
        config->hookToken.size() < 32 || config->relayPassword.size() < 32 ||
        config->gatewayPassword.size() < 32 || config->relayUsername.empty() ||
        config->gatewayUsername.empty() || config->relayClientId.empty() ||
        config->gatewayClientId.empty() ||
        config->relayClientId == config->gatewayClientId ||
        config->relayPassword == config->gatewayPassword ||
        config->relayUsername == config->gatewayUsername ||
        uuid(config->relayUsername) || uuid(config->gatewayUsername) ||
        config->outputPrefix.empty() || config->outputPrefix.front() == '/' ||
        config->outputPrefix.back() == '/' ||
        config->outputPrefix.find_first_of("+#") != std::string::npos ||
        config->outputPrefix.find("//") != std::string::npos ||
        config->outputPrefix.rfind("devices/", 0) == 0) {
      mosquitto_log_printf(MOSQ_LOG_ERR,
                           "IoT-ID auth plugin configuration invalid");
      return MOSQ_ERR_INVAL;
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != 0) return MOSQ_ERR_UNKNOWN;
    if (mosquitto_callback_register(id, MOSQ_EVT_BASIC_AUTH, onAuth, nullptr,
                                    config.get()) != MOSQ_ERR_SUCCESS) {
      curl_global_cleanup();
      return MOSQ_ERR_UNKNOWN;
    }
    if (mosquitto_callback_register(id, MOSQ_EVT_ACL_CHECK, onAcl, nullptr,
                                    config.get()) != MOSQ_ERR_SUCCESS) {
      mosquitto_callback_unregister(id, MOSQ_EVT_BASIC_AUTH, onAuth, nullptr);
      curl_global_cleanup();
      return MOSQ_ERR_UNKNOWN;
    }
    if (mosquitto_callback_register(id, MOSQ_EVT_DISCONNECT, onDisconnect,
                                    nullptr,
                                    config.get()) != MOSQ_ERR_SUCCESS) {
      mosquitto_callback_unregister(id, MOSQ_EVT_ACL_CHECK, onAcl, nullptr);
      mosquitto_callback_unregister(id, MOSQ_EVT_BASIC_AUTH, onAuth, nullptr);
      curl_global_cleanup();
      return MOSQ_ERR_UNKNOWN;
    }
    if (mosquitto_callback_register(id, MOSQ_EVT_TICK, onTick, nullptr,
                                    config.get()) != MOSQ_ERR_SUCCESS) {
      mosquitto_callback_unregister(id, MOSQ_EVT_DISCONNECT, onDisconnect,
                                    nullptr);
      mosquitto_callback_unregister(id, MOSQ_EVT_ACL_CHECK, onAcl, nullptr);
      mosquitto_callback_unregister(id, MOSQ_EVT_BASIC_AUTH, onAuth, nullptr);
      curl_global_cleanup();
      return MOSQ_ERR_UNKNOWN;
    }
    *data = config.release();
    mosquitto_log_printf(
        MOSQ_LOG_INFO,
        "IoT-ID auth plugin ready (all device checks fail closed)");
    return MOSQ_ERR_SUCCESS;
  } catch (...) {
    return MOSQ_ERR_NOMEM;
  }
}
int mosquitto_plugin_cleanup(void* data, struct mosquitto_opt*, int) {
  auto* config = static_cast<Config*>(data);
  if (config) {
    mosquitto_callback_unregister(config->identifier, MOSQ_EVT_TICK, onTick,
                                  nullptr);
    mosquitto_callback_unregister(config->identifier, MOSQ_EVT_DISCONNECT,
                                  onDisconnect, nullptr);
    mosquitto_callback_unregister(config->identifier, MOSQ_EVT_ACL_CHECK, onAcl,
                                  nullptr);
    mosquitto_callback_unregister(config->identifier, MOSQ_EVT_BASIC_AUTH,
                                  onAuth, nullptr);
    delete config;
    curl_global_cleanup();
  }
  return MOSQ_ERR_SUCCESS;
}
}
