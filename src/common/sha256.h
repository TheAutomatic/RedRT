#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace rdna4 {

// Pure C++17 FIPS 180-4 SHA-256 (zero external library/DLL dependencies).
std::array<uint8_t, 32> ComputeSha256(const void* data, size_t size_bytes) noexcept;

// Returns 64-character lowercase hexadecimal SHA-256 digest.
std::string ComputeSha256Hex(const void* data, size_t size_bytes);

}  // namespace rdna4
