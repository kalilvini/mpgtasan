#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// MD5, SHA-1 and HMAC-SHA1 for the TURN client where the Windows BCrypt API is not available (POSIX builds).
namespace coop::server::digest {
std::vector<uint8_t> Md5(const void* data, size_t len);
std::vector<uint8_t> Sha1(const void* data, size_t len);
std::vector<uint8_t> HmacSha1(const std::vector<uint8_t>& key, const void* data, size_t len);
}  // namespace coop::server::digest
