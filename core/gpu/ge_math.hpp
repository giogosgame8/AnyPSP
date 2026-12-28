#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

/// Arithmetic of the GE that vertices and pixels share.
namespace anypsp::gpu {

/// The value of a command: the upper 24 bits of a float.
inline float ge_f24_to_f32(uint32_t data24) {
    const uint32_t bits = (data24 & 0x00FFFFFFu) << 8;
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

inline uint32_t channel(uint32_t rgba, uint32_t shift) { return (rgba >> shift) & 0xFFu; }

inline uint32_t pack_rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    return r | (g << 8) | (b << 16) | (a << 24);
}

/// Product of two color channels, where 255 stands for 1. Rounds like the GE; `b` may be above 255.
inline uint32_t mul_channel(uint32_t a, uint32_t b) { return (2u * a + 1u) * (2u * b + 1u) / 1024u; }

/// The GE takes straight lines between powers of two for log2 and exp2.
inline float ge_log2(float v) {
    int power = 0;
    const float mantissa = std::frexp(v, &power) * 2.0f;
    return static_cast<float>(power - 1) + mantissa - 1.0f;
}

inline uint32_t clamp_u8(float v) {
    // The small addition keeps interpolation errors from losing a whole step.
    return static_cast<uint32_t>(std::clamp(v + 0.01f, 0.0f, 255.0f));
}

/// std::isfinite without a call into the library.
inline bool is_finite(float v) { return v - v == 0.0f; }

} // namespace anypsp::gpu
