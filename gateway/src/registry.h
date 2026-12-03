#pragma once

#include <string>

#include "ids/Json.h"

class RegistryClient {
 public:
  explicit RegistryClient(std::string base_url);
  ~RegistryClient();
  RegistryClient(const RegistryClient&) = delete;
  RegistryClient& operator=(const RegistryClient&) = delete;
  ids::Json Get(const std::string& id) const;

 private:
  std::string base_url_;
  std::string token_;
};
