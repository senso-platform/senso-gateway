#pragma once
#include <string>
namespace iotid {
class CredentialManager {
 public:
  CredentialManager(std::string registrationToken, std::string adminToken);
  bool validRegistrationToken(const std::string& token) const;
  bool validAdminToken(const std::string& token) const;
  static std::string randomSecret(size_t bytes = 32);
  static std::string newUuid();
  static std::string sha256Hex(const std::string& input);
  static bool verifyHash(const std::string& input,
                         const std::string& expectedHex);

 private:
  std::string registrationToken_, adminToken_;
  static bool secureEqual(const std::string& a, const std::string& b);
};
}  // namespace iotid
