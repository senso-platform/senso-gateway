#include "infrastructure/CredentialManager.h"

#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <stdexcept>
#include <vector>
#ifdef IOTID_WITH_QT
#include <QUuid>
#endif
namespace iotid {
CredentialManager::CredentialManager(std::string r, std::string a)
    : registrationToken_(std::move(r)), adminToken_(std::move(a)) {}
bool CredentialManager::secureEqual(const std::string& a,
                                    const std::string& b) {
  if (a.size() != b.size()) return false;
  return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}
bool CredentialManager::validRegistrationToken(const std::string& t) const {
  return secureEqual(t, registrationToken_);
}
bool CredentialManager::validAdminToken(const std::string& t) const {
  return secureEqual(t, adminToken_);
}
std::string CredentialManager::randomSecret(size_t bytes) {
  std::vector<unsigned char> buf(bytes);
  if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1)
    throw std::runtime_error("OpenSSL random generator failed");
  static const char hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes * 2);
  for (unsigned char b : buf) {
    out.push_back(hex[b >> 4]);
    out.push_back(hex[b & 15]);
  }
  OPENSSL_cleanse(buf.data(), buf.size());
  return out;
}
std::string CredentialManager::newUuid() {
#ifdef IOTID_WITH_QT
  return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
#else
  unsigned char bytes[16];
  if (RAND_bytes(bytes, sizeof(bytes)) != 1)
    throw std::runtime_error("OpenSSL UUID generation failed");
  bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0f) | 0x40);  // UUID v4
  bytes[8] =
      static_cast<unsigned char>((bytes[8] & 0x3f) | 0x80);  // RFC 4122 variant
  static const char hex[] = "0123456789abcdef";
  std::string id;
  id.reserve(36);
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) id.push_back('-');
    id.push_back(hex[bytes[i] >> 4]);
    id.push_back(hex[bytes[i] & 15]);
  }
  OPENSSL_cleanse(bytes, sizeof(bytes));
  return id;
#endif
}
std::string CredentialManager::sha256Hex(const std::string& input) {
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char*>(input.data()), input.size(),
         digest);
  static const char hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(SHA256_DIGEST_LENGTH * 2);
  for (unsigned char b : digest) {
    out.push_back(hex[b >> 4]);
    out.push_back(hex[b & 15]);
  }
  OPENSSL_cleanse(digest, sizeof(digest));
  return out;
}
bool CredentialManager::verifyHash(const std::string& input,
                                   const std::string& expected) {
  return secureEqual(sha256Hex(input), expected);
}
}  // namespace iotid
