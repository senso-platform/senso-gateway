#include "http/HttpServer.h"

#include <json-c/json.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <cctype>
#include <chrono>
#include <iostream>
#include <map>
#include <memory>
#include <regex>
#include <thread>

#include "infrastructure/CredentialManager.h"
namespace iotid {
namespace {
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using J = std::unique_ptr<json_object, decltype(&json_object_put)>;
J obj() { return J(json_object_new_object(), json_object_put); }
J array() { return J(json_object_new_array(), json_object_put); }
void add(json_object* j, const char* key, const std::string& v) {
  json_object_object_add(
      j, key,
      json_object_new_string_len(v.c_str(), static_cast<int>(v.size())));
}
void addNumber(json_object* j, const char* key, int v) {
  json_object_object_add(j, key, json_object_new_int(v));
}
std::string serialized(json_object* j) {
  return json_object_to_json_string_ext(j, JSON_C_TO_STRING_PLAIN);
}
J parse(const std::string& body) {
  json_tokener* tok = json_tokener_new();
  if (!tok) return J(nullptr, json_object_put);
  json_object* p =
      json_tokener_parse_ex(tok, body.c_str(), static_cast<int>(body.size()));
  bool ok = json_tokener_get_error(tok) == json_tokener_success && p &&
            json_object_is_type(p, json_type_object);
  size_t consumed = json_tokener_get_parse_end(tok);
  for (size_t i = consumed; i < body.size(); ++i) {
    if (!std::isspace(static_cast<unsigned char>(body[i]))) {
      ok = false;
      break;
    }
  }
  json_tokener_free(tok);
  if (!ok) {
    if (p) json_object_put(p);
    return J(nullptr, json_object_put);
  }
  return J(p, json_object_put);
}
bool strField(json_object* root, const char* key, std::string& out) {
  json_object* val = nullptr;
  if (!json_object_object_get_ex(root, key, &val) || !val ||
      !json_object_is_type(val, json_type_string))
    return false;
  out.assign(json_object_get_string(val),
             static_cast<size_t>(json_object_get_string_len(val)));
  return true;
}
J jsonDevice(const Device& d, bool details = true) {
  auto j = obj();
  add(j.get(), "iot_id", d.iotId);
  add(j.get(), "device_uid", d.deviceUid);
  add(j.get(), "type", d.type);
  add(j.get(), "protocol", d.protocol);
  add(j.get(), "owner", d.owner);
  add(j.get(), "state", stateName(d.state));
  add(j.get(), "registered_at", d.registeredAt);
  if (details) {
    if (d.lastConnectedAt.empty())
      json_object_object_add(j.get(), "last_connected_at",
                             json_object_new_null());
    else
      add(j.get(), "last_connected_at", d.lastConnectedAt);
    add(j.get(), "state_changed_at", d.stateChangedAt);
    add(j.get(), "state_change_reason", d.stateChangeReason);
  }
  return j;
}
J jsonEvent(const Event& e) {
  auto j = obj();
  json_object_object_add(j.get(), "id", json_object_new_int64(e.id));
  if (!e.iotId.empty()) add(j.get(), "iot_id", e.iotId);
  if (!e.deviceUid.empty()) add(j.get(), "device_uid", e.deviceUid);
  add(j.get(), "operation", e.operation);
  if (!e.previousState.empty()) add(j.get(), "previous_state", e.previousState);
  if (!e.newState.empty()) add(j.get(), "new_state", e.newState);
  add(j.get(), "reason", e.reason);
  add(j.get(), "actor", e.actor);
  add(j.get(), "result", e.result);
  add(j.get(), "created_at", e.createdAt);
  return j;
}
std::string codeName(ErrorCode e) {
  switch (e) {
    case ErrorCode::None:
      return "OK";
    case ErrorCode::Invalid:
      return "INVALID_REQUEST";
    case ErrorCode::Unauthorized:
      return "UNAUTHORIZED";
    case ErrorCode::NotFound:
      return "DEVICE_NOT_FOUND";
    case ErrorCode::Conflict:
      return "CONFLICT";
    case ErrorCode::Storage:
      return "STORAGE_ERROR";
    case ErrorCode::Internal:
      return "INTERNAL_ERROR";
  }
  return "INTERNAL_ERROR";
}
int httpStatus(ErrorCode c) {
  switch (c) {
    case ErrorCode::None:
      return 200;
    case ErrorCode::Invalid:
      return 400;
    case ErrorCode::Unauthorized:
      return 401;
    case ErrorCode::NotFound:
      return 404;
    case ErrorCode::Conflict:
      return 409;
    case ErrorCode::Storage:
      return 503;
    case ErrorCode::Internal:
      return 500;
  }
  return 500;
}
J errorJson(const std::string& code, const std::string& message) {
  auto outer = obj(), err = obj();
  add(err.get(), "code", code);
  add(err.get(), "message", message);
  json_object_object_add(outer.get(), "error", err.release());
  return outer;
}
std::map<std::string, std::string> params(const std::string& target) {
  std::map<std::string, std::string> result;
  auto pos = target.find('?');
  if (pos == std::string::npos) return result;
  std::string q = target.substr(pos + 1);
  size_t start = 0;
  while (start < q.size()) {
    size_t end = q.find('&', start);
    if (end == std::string::npos) end = q.size();
    auto kv = q.substr(start, end - start);
    auto sep = kv.find('=');
    if (sep != std::string::npos)
      result[kv.substr(0, sep)] = kv.substr(sep + 1);
    start = end + 1;
  }
  return result;
}
bool getNumber(const std::map<std::string, std::string>& query,
               const std::string& name, int fallback, int min, int max,
               int& result) {
  auto it = query.find(name);
  if (it == query.end()) {
    result = fallback;
    return true;
  }
  try {
    size_t n = 0;
    long long v = std::stoll(it->second, &n);
    if (n != it->second.size() || v < min || v > max) return false;
    result = static_cast<int>(v);
    return true;
  } catch (...) {
    return false;
  }
}
}  // namespace
HttpServer::HttpServer(const AppConfig& conf, DeviceService& svc,
                       std::function<bool()> mqttReady)
    : config_(conf),
      service_(svc),
      mqttReady_(std::move(mqttReady)),
      acceptor_(ioc_) {
  if (config_.tls()) {
    ssl_ = std::make_unique<asio::ssl::context>(asio::ssl::context::tls_server);
    ssl_->set_options(asio::ssl::context::default_workarounds |
                      asio::ssl::context::no_sslv2 |
                      asio::ssl::context::no_sslv3);
    if (SSL_CTX_set_min_proto_version(ssl_->native_handle(), TLS1_2_VERSION) !=
        1)
      throw std::runtime_error("Cannot enforce TLS 1.2 minimum");
    ssl_->use_certificate_chain_file(config_.certificate);
    ssl_->use_private_key_file(config_.privateKey, asio::ssl::context::pem);
  }
}
HttpServer::Response HttpServer::route(const Request& req) {
  using Response = HttpServer::Response;
  auto respond = [&](int status, J data) {
    Response res{static_cast<http::status>(status), req.version()};
    res.set(http::field::server, "iot-id-service/0.1");
    res.set(http::field::content_type, "application/json; charset=utf-8");
    res.set(http::field::cache_control, "no-store");
    res.set("X-Content-Type-Options", "nosniff");
    res.set("X-Request-ID", CredentialManager::randomSecret(8));
    res.keep_alive(false);
    res.body() = serialized(data.get());
    res.prepare_payload();
    return res;
  };
  auto err = [&](int code, const std::string& name, const std::string& msg) {
    return respond(code, errorJson(name, msg));
  };
  try {
    const auto method = req.method();
    const std::string target(req.target());
    const auto path = target.substr(0, target.find('?'));
    if (method == http::verb::get && path == "/health/live") {
      auto j = obj();
      add(j.get(), "status", "alive");
      return respond(200, std::move(j));
    }
    if (method == http::verb::get && path == "/health/ready") {
      const bool ready = service_.ready() &&
                         (!config_.mqttEnabled || (mqttReady_ && mqttReady_()));
      auto j = obj();
      add(j.get(), "status", ready ? "ready" : "not_ready");
      return respond(ready ? 200 : 503, std::move(j));
    }
    if (method == http::verb::post && path == "/api/v1/devices/register") {
      auto j = parse(req.body());
      if (!j) return err(400, "INVALID_JSON", "Expected a JSON object");
      RegisterRequest r;
      if (!strField(j.get(), "device_uid", r.uid) ||
          !strField(j.get(), "type", r.type) ||
          !strField(j.get(), "protocol", r.protocol) ||
          !strField(j.get(), "token", r.token)) {
        return err(400, "INVALID_REQUEST",
                   "device_uid, type, protocol and token are required strings");
      }
      auto result = service_.registerDevice(r);
      if (!result.status)
        return err(httpStatus(result.status.code), codeName(result.status.code),
                   result.status.message);
      auto out = obj();
      add(out.get(), "iot_id", result.device.iotId);
      add(out.get(), "access_key", result.accessKey);
      add(out.get(), "state", stateName(result.device.state));
      add(out.get(), "registered_at", result.device.registeredAt);
      std::cout << "[" << utcNow() << "] REGISTER success uid=" << r.uid
                << "\n";
      return respond(201, std::move(out));
    }
    // Broker integration hooks, NOT callable by devices. The broker must
    // authenticate with its own high-entropy Bearer token and enforce the
    // answer during CONNECT and every attempted PUBLISH.
    if (path == "/api/v1/internal/mqtt/authenticate" ||
        path == "/api/v1/internal/mqtt/authorize") {
      if (method != http::verb::post)
        return err(405, "METHOD_NOT_ALLOWED", "POST required");
      std::string authorization;
      auto h = req.find(http::field::authorization);
      if (h != req.end()) authorization = std::string(h->value());
      constexpr const char* prefix = "Bearer ";
      if (authorization.rfind(prefix, 0) != 0 ||
          !service_.validMqttHookToken(authorization.substr(7)))
        return err(401, "UNAUTHORIZED", "Valid MQTT broker token required");
      auto j = parse(req.body());
      if (!j) return err(400, "INVALID_JSON", "Expected JSON object");
      std::string id;
      if (!strField(j.get(), "iot_id", id) || id.size() != 36)
        return err(400, "INVALID_REQUEST", "iot_id required");
      bool allowed = false;
      if (path == "/api/v1/internal/mqtt/authenticate") {
        std::string key;
        if (!strField(j.get(), "access_key", key))
          return err(400, "INVALID_REQUEST", "access_key required");
        allowed = service_.authenticateMqttDevice(id, key);
      } else {
        std::string topic;
        if (!strField(j.get(), "topic", topic))
          return err(400, "INVALID_REQUEST", "topic required");
        allowed = service_.mqttPublishAllowed(id, topic);
      }
      auto out = obj();
      json_object_object_add(out.get(), "allowed",
                             json_object_new_boolean(allowed));
      return respond(200, std::move(out));
    }
    if (path.rfind("/api/v1/admin/", 0) != 0)
      return err(404, "NOT_FOUND", "Endpoint not found");
    std::string authorization;
    auto h = req.find(http::field::authorization);
    if (h != req.end()) authorization = std::string(h->value());
    constexpr const char* prefix = "Bearer ";
    if (authorization.rfind(prefix, 0) != 0 ||
        !service_.validAdminToken(authorization.substr(7))) {
      return err(401, "UNAUTHORIZED", "Valid admin Bearer token is required");
    }
    const auto query = params(target);
    int limit = 50, offset = 0;
    if (!getNumber(query, "limit", 50, 1, 100, limit) ||
        !getNumber(query, "offset", 0, 0, 1000000, offset))
      return err(400, "INVALID_REQUEST", "Invalid limit or offset");
    if (method == http::verb::get && path == "/api/v1/admin/devices") {
      const auto it = query.find("state");
      const auto state = it == query.end() ? std::string{} : it->second;
      if (!state.empty()) {
        DeviceState check;
        if (!parseState(state, check))
          return err(400, "INVALID_REQUEST", "Invalid state filter");
      }
      auto items = service_.listDevices(limit, offset, state);
      auto out = obj(), a = array();
      for (const auto& item : items)
        json_object_array_add(a.get(), jsonDevice(item, false).release());
      json_object_object_add(out.get(), "devices", a.release());
      addNumber(out.get(), "limit", limit);
      addNumber(out.get(), "offset", offset);
      return respond(200, std::move(out));
    }
    if (method == http::verb::get && path == "/api/v1/admin/events") {
      const auto it = query.find("iot_id");
      auto id = it == query.end() ? std::string{} : it->second;
      if (id.size() > 128)
        return err(400, "INVALID_REQUEST", "Invalid iot_id filter");
      auto events = service_.listEvents(limit, offset, id);
      auto out = obj(), a = array();
      for (const auto& e : events)
        json_object_array_add(a.get(), jsonEvent(e).release());
      json_object_object_add(out.get(), "events", a.release());
      addNumber(out.get(), "limit", limit);
      addNumber(out.get(), "offset", offset);
      return respond(200, std::move(out));
    }
    static const std::regex r(
        R"(^/api/v1/admin/devices/([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})(?:/(suspend|resume|block|unblock))?$)");
    std::smatch m;
    if (std::regex_match(path, m, r)) {
      auto id = m[1].str();
      const auto action = m[2].str();
      if (method == http::verb::get && action.empty()) {
        auto d = service_.getDevice(id);
        if (!d) return err(404, "DEVICE_NOT_FOUND", "Device not found");
        return respond(200, jsonDevice(*d));
      }
      if ((method == http::verb::post && !action.empty()) ||
          (method == http::verb::delete_ && action.empty())) {
        auto j = parse(req.body());
        if (!j)
          return err(400, "INVALID_JSON",
                     "Expected a JSON object containing reason");
        std::string reason;
        if (!strField(j.get(), "reason", reason))
          return err(400, "INVALID_REQUEST", "Reason is required");
        DeviceAction a = DeviceAction::Delete;
        if (method == http::verb::post) {
          if (action == "suspend")
            a = DeviceAction::Suspend;
          else if (action == "resume")
            a = DeviceAction::Resume;
          else if (action == "block")
            a = DeviceAction::Block;
          else if (action == "unblock")
            a = DeviceAction::Unblock;
        }
        auto result = service_.changeState(id, a, reason);
        if (!result.status)
          return err(httpStatus(result.status.code),
                     codeName(result.status.code), result.status.message);
        auto out = obj();
        add(out.get(), "iot_id", result.device.iotId);
        add(out.get(), "previous_state", result.previousState);
        add(out.get(), "state", stateName(result.device.state));
        add(out.get(), "state_changed_at", result.device.stateChangedAt);
        std::cout << "[" << utcNow() << "] " << actionName(a)
                  << " success id=" << id << "\n";
        return respond(200, std::move(out));
      }
    }
    return err(404, "NOT_FOUND", "Endpoint not found");
  } catch (const std::exception& e) {
    std::cerr << "[" << utcNow() << "] request error: " << e.what() << '\n';
    return err(503, "SERVICE_ERROR", "Unable to complete request");
  }
}
void HttpServer::session(asio::ip::tcp::socket socket) {
  try {
    beast::flat_buffer buf;
    if (ssl_) {
      beast::ssl_stream<beast::tcp_stream> stream(std::move(socket), *ssl_);
      beast::get_lowest_layer(stream).expires_after(std::chrono::seconds(10));
      stream.handshake(asio::ssl::stream_base::server);
      http::request_parser<http::string_body> parser;
      parser.body_limit(65536);
      http::read(stream, buf, parser);
      auto res = route(parser.get());
      http::write(stream, res);
      beast::error_code ec;
      stream.shutdown(ec);
    } else {
      beast::tcp_stream stream(std::move(socket));
      stream.expires_after(std::chrono::seconds(10));
      http::request_parser<http::string_body> parser;
      parser.body_limit(65536);
      http::read(stream, buf, parser);
      auto res = route(parser.get());
      http::write(stream, res);
      beast::error_code ec;
      stream.socket().shutdown(asio::ip::tcp::socket::shutdown_both, ec);
    }
  } catch (const std::exception& e) {
    std::cerr << "[" << utcNow() << "] connection error: " << e.what() << '\n';
  }
}
void HttpServer::run() {
  namespace asio = boost::asio;
  auto host = config_.host == "localhost" ? "127.0.0.1" : config_.host;
  auto endpoint =
      asio::ip::tcp::endpoint(asio::ip::make_address(host), config_.port);
  acceptor_.open(endpoint.protocol());
  acceptor_.set_option(asio::socket_base::reuse_address(true));
  acceptor_.bind(endpoint);
  acceptor_.listen(64);
  acceptor_.non_blocking(true);
  asio::thread_pool workers(8);
  std::cout << "[" << utcNow() << "] Service listening on "
            << (ssl_ ? "https" : "http") << "://" << host << ":" << config_.port
            << std::endl;
  while (!stopping_.load()) {
    asio::ip::tcp::socket socket(ioc_);
    boost::system::error_code ec;
    acceptor_.accept(socket, ec);
    if (ec == asio::error::would_block || ec == asio::error::try_again) {
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      continue;
    }
    if (ec) {
      if (stopping_) break;
      throw std::runtime_error(ec.message());
    }
    if (active_.fetch_add(1) >= 64) {
      active_.fetch_sub(1);
      continue;
    }
    asio::post(workers, [this, s = std::move(socket)]() mutable {
      session(std::move(s));
      active_.fetch_sub(1);
    });
  }
  workers.join();
}
void HttpServer::stop() { stopping_.store(true); }
}  // namespace iotid
