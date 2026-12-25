#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace anypsp::nid {

/// Computes the 20-byte SHA-1 digest of the given byte span.
std::array<uint8_t, 20> sha1(std::span<const uint8_t> data);

/// Computes the 20-byte SHA-1 digest of the given string view.
std::array<uint8_t, 20> sha1(std::string_view text);

/// Computes a PSP NID: the first 4 bytes of SHA-1(symbol_name), little-endian.
uint32_t compute_nid(std::string_view symbol_name);

} // namespace anypsp::nid
