#pragma once

#include <algorithm>
#include <array>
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

/// The GE computes with 24-bit floats: the low 8 bits of the mantissa are missing.
inline float ge_float(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    bits &= 0xFFFFFF00u;
    std::memcpy(&v, &bits, sizeof(bits));
    return v;
}

/// Two to the power of `exponent`, which must give a normal number.
inline float power_of_two(int32_t exponent) {
    const uint32_t bits = static_cast<uint32_t>(exponent + 127) << 23;
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

/// How the GE works out 1 / w: 128 straight pieces, each with its start in steps of 1 / 2^17 and its slope. Every value was
/// measured on a PSP by the author of PPSSPP's software renderer (GPU/Software/GEMath.cpp, GPL 2 or later).
inline constexpr std::array<std::array<int32_t, 2>, 128> kReciprocal = {{
    {131072, -254}, {130055, -250}, {129054, -246}, {128071, -243}, {127099, -239}, {126143, -235}, {125203, -232},
    {124274, -228}, {123361, -225}, {122461, -222}, {121574, -219}, {120700, -216}, {119836, -212}, {118986, -209},
    {118150, -207}, {117323, -204}, {116508, -201}, {115704, -198}, {114913, -196}, {114130, -193}, {113358, -190},
    {112599, -188}, {111847, -185}, {111107, -183}, {110375, -180}, {109654, -178}, {108943, -176}, {108239, -173},
    {107545, -171}, {106861, -169}, {106184, -167}, {105517, -165}, {104858, -163}, {104206, -161}, {103563, -159},
    {102927, -157}, {102300, -155}, {101680, -153}, {101067, -151}, {100463, -150}, {99865, -148}, {99273, -146},
    {98689, -144}, {98113, -143}, {97542, -141}, {96977, -139}, {96421, -138}, {95869, -136}, {95326, -135},
    {94786, -133}, {94255, -132}, {93727, -130}, {93207, -129}, {92691, -127}, {92182, -126}, {91680, -125},
    {91180, -123}, {90688, -122}, {90201, -121}, {89717, -119}, {89240, -118}, {88769, -117}, {88302, -116},
    {87838, -114}, {87381, -113}, {86928, -112}, {86481, -111}, {86037, -110}, {85599, -109}, {85164, -108},
    {84732, -106}, {84307, -105}, {83885, -104}, {83468, -103}, {83055, -102}, {82646, -101}, {82241, -100},
    {81839, -99}, {81442, -98}, {81049, -97}, {80659, -96}, {80275, -96}, {79892, -95}, {79513, -94}, {79138, -93},
    {78766, -92}, {78398, -91}, {78033, -90}, {77673, -90}, {77315, -89}, {76960, -88}, {76608, -87}, {76260, -86},
    {75914, -85}, {75574, -85}, {75234, -84}, {74898, -83}, {74564, -82}, {74236, -82}, {73908, -81}, {73584, -80},
    {73264, -80}, {72944, -79}, {72628, -78}, {72316, -78}, {72005, -77}, {71697, -76}, {71393, -76}, {71090, -75},
    {70789, -74}, {70493, -74}, {70197, -73}, {69906, -73}, {69615, -72}, {69327, -71}, {69042, -71}, {68759, -70},
    {68479, -70}, {68200, -69}, {67925, -69}, {67650, -68}, {67378, -67}, {67109, -67}, {66841, -66}, {66577, -66},
    {66313, -65}, {66052, -65}, {65793, -64},
}};

inline float ge_reciprocal(float w) {
    uint32_t bits = 0;
    std::memcpy(&bits, &w, sizeof(bits));
    const int32_t exponent = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127;
    if (exponent < -100 || exponent > 100) return 1.0f / w;
    const uint32_t fraction = (bits >> 8) & 0x7FFFu;
    const auto& [start, slope] = kReciprocal[fraction >> 8];
    const int32_t steps = (64 * start + 63 + slope * static_cast<int32_t>(fraction & 255u)) >> 7;
    return std::copysign(static_cast<float>(steps) * power_of_two(-16 - exponent), w);
}

/// std::isfinite without a call into the library.
inline bool is_finite(float v) { return v - v == 0.0f; }

} // namespace anypsp::gpu
