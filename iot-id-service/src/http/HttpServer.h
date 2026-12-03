#pragma once
#include <atomic>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/beast/http.hpp>
#include <functional>
#include <memory>

#include "application/DeviceService.h"
#include "infrastructure/AppConfig.h"
namespace iotid {
class HttpServer {
 public:
  HttpServer(const AppConfig& config, DeviceService& service,
             std::function<bool()> mqttReady = {});
  void run();
  void stop();

 private:
  AppConfig config_;
  DeviceService& service_;
  std::function<bool()> mqttReady_;
  boost::asio::io_context ioc_;
  boost::asio::ip::tcp::acceptor acceptor_;
  std::unique_ptr<boost::asio::ssl::context> ssl_;
  std::atomic<bool> stopping_{false};
  std::atomic<int> active_{0};
  using Request = boost::beast::http::request<boost::beast::http::string_body>;
  using Response =
      boost::beast::http::response<boost::beast::http::string_body>;
  Response route(const Request& req);
  void session(boost::asio::ip::tcp::socket socket);
};
}  // namespace iotid
