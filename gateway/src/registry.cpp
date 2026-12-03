#include "registry.h"

#include <curl/curl.h>

#include <cstdlib>
#include <memory>
#include <regex>
#include <stdexcept>
#include <utility>

namespace {
constexpr size_t kMaxResponse = 64 * 1024;
size_t Append(char* data, size_t size, size_t count, void* context) {
  auto& response = *static_cast<std::string*>(context);
  const size_t bytes = size * count;
  if (bytes > kMaxResponse - response.size()) return 0;
  try {
    response.append(data, bytes);
    return bytes;
  } catch (...) {
    return 0;
  }
}
}  // namespace

RegistryClient::RegistryClient(std::string base_url)
    : base_url_(std::move(base_url)) {
  // This prototype uses only loopback HTTP; never send admin credentials over
  // a remote plaintext connection. HTTPS support is a separate deployment task.
  if (!std::regex_match(base_url_,
                        std::regex("http://127\\.0\\.0\\.1:[0-9]{1,5}"))) {
    throw std::invalid_argument("Registry URL must be http://127.0.0.1:PORT");
  }
  const char* token = std::getenv("IOTID_ADMIN_TOKEN");
  if (!token ||
      !std::regex_match(token, std::regex("[A-Za-z0-9._~+/-]{1,512}={0,2}"))) {
    throw std::invalid_argument(
        "Set a valid IOTID_ADMIN_TOKEN in the environment");
  }
  token_ = token;
  if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
    throw std::runtime_error("Cannot initialize registry HTTP client");
  }
}

RegistryClient::~RegistryClient() { curl_global_cleanup(); }

ids::Json RegistryClient::Get(const std::string& id) const {
  static const std::regex uuid("[0-9a-f-]{36}");
  if (!std::regex_match(id, uuid))
    throw std::invalid_argument("Invalid registry ID");
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(),
                                                           curl_easy_cleanup);
  if (!curl) throw std::runtime_error("Cannot allocate registry HTTP client");
  const auto url = base_url_ + "/api/v1/admin/devices/" + id;
  const auto auth = "Authorization: Bearer " + token_;
  std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
      curl_slist_append(nullptr, auth.c_str()), curl_slist_free_all);
  if (!headers) throw std::runtime_error("Cannot allocate HTTP headers");
  std::string response;
  curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(curl.get(), CURLOPT_PROXY, "");
  curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 500L);
  curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 1500L);
  curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, Append);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
  long status = 0;
  if (curl_easy_perform(curl.get()) != CURLE_OK ||
      curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status) !=
          CURLE_OK ||
      status != 200) {
    throw std::invalid_argument("Registry unavailable or device not found");
  }
  return ids::parse(response);
}
