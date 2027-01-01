#include "gpu/software_rasterizer.hpp"

#include "gpu/ge_math.hpp"
#include "gpu/shape_drawer.hpp"
#include "gpu/worker_pool.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <thread>
#include <tuple>
#include <utility>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define ANYPSP_GPU_SSE2 1
#else
#define ANYPSP_GPU_SSE2 0
#endif

namespace anypsp::gpu {
namespace {

/// Widens a color channel the way the GE does: the top bits fill up the low ones.
uint32_t expand5(uint32_t v) { v &= 0x1Fu; return (v << 3) | (v >> 2); }
uint32_t expand6(uint32_t v) { v &= 0x3Fu; return (v << 2) | (v >> 4); }

} // namespace

std::vector<uint8_t> unswizzle_16x8(const uint8_t* src, uint32_t row_bytes, uint32_t height, uint32_t wide_bytes) {
    if (!src || row_bytes < 16u || (row_bytes % 16u) != 0u || height == 0u) {
        return {};
    }
    if (wide_bytes == 0u) wide_bytes = row_bytes;
    std::vector<uint8_t> dst(static_cast<size_t>(wide_bytes) * height, 0);
    const uint32_t row_blocks = row_bytes / 16u;
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t block_y = y / 8u;
        const uint32_t in_block_y = y % 8u;
        for (uint32_t bx = 0; bx < wide_bytes / 16u; ++bx) {
            const uint32_t block_idx = block_y * row_blocks + bx;
            const size_t src_off = static_cast<size_t>(block_idx) * 128u + in_block_y * 16u;
            const size_t dst_off = static_cast<size_t>(y) * wide_bytes + bx * 16u;
            std::memcpy(dst.data() + dst_off, src + src_off, 16u);
        }
    }
    return dst;
}

uint32_t decode_rgb565(uint16_t raw) {
    return 0xFF000000u | (expand5(raw >> 11) << 16) | (expand6(raw >> 5) << 8) | expand5(raw);
}

uint32_t decode_rgba5551(uint16_t raw) {
    const uint32_t a = (raw & 0x8000u) ? 255u : 0u;
    return (a << 24) | (expand5(raw >> 10) << 16) | (expand5(raw >> 5) << 8) | expand5(raw);
}

uint32_t decode_rgba4444(uint16_t raw) {
    const uint32_t r = ((raw >> 0) & 0xFu) * 17u;
    const uint32_t g = ((raw >> 4) & 0xFu) * 17u;
    const uint32_t b = ((raw >> 8) & 0xFu) * 17u;
    const uint32_t a = ((raw >> 12) & 0xFu) * 17u;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

uint32_t transform_clut_index(uint32_t index, uint32_t clut_format) {
    const uint32_t palette_format = clut_format & 0x3u;
    // The GE CLUT buffer is 1 KiB: 256 RGBA8888 entries or 512 16-bit entries.
    const uint32_t wrap_mask = (palette_format == 3u) ? 0xFFu : 0x1FFu;
    const uint32_t shift = (clut_format >> 2) & 0x1Fu;
    const uint32_t mask = (clut_format >> 8) & 0xFFu;
    const uint32_t start = ((clut_format >> 16) & 0x1Fu) << 4;
    return ((index >> shift) & mask) | (start & wrap_mask);
}

std::vector<uint32_t> decode_clut_t4(const uint8_t* indices, uint32_t width, uint32_t height,
                                     const uint32_t* clut16) {
    const size_t count = static_cast<size_t>(width) * height;
    std::vector<uint32_t> out(count, 0);
    for (size_t i = 0; i < count; ++i) {
        const uint8_t byte = indices[i / 2];
        const uint8_t idx = (i % 2 == 0) ? (byte & 0x0Fu) : ((byte >> 4) & 0x0Fu);
        out[i] = clut16[idx];
    }
    return out;
}

std::vector<uint32_t> decode_clut_t8(const uint8_t* indices, uint32_t width, uint32_t height,
                                     const uint32_t* clut256) {
    const size_t count = static_cast<size_t>(width) * height;
    std::vector<uint32_t> out(count, 0);
    for (size_t i = 0; i < count; ++i) {
        out[i] = clut256[indices[i]];
    }
    return out;
}

namespace {

using Vec3 = std::array<float, 3>;

float dot3(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

Vec3 normalized(const Vec3& v) {
    const float len = std::sqrt(dot3(v, v));
    if (!(len > 0.0f)) return v;
    return {v[0] / len, v[1] / len, v[2] / len};
}

Vec3 transform_point(const float* m, const Vec3& v) {
    return {m[0] * v[0] + m[3] * v[1] + m[6] * v[2] + m[9],
            m[1] * v[0] + m[4] * v[1] + m[7] * v[2] + m[10],
            m[2] * v[0] + m[5] * v[1] + m[8] * v[2] + m[11]};
}

Vec3 rotate(const float* m, const Vec3& v) {
    return {m[0] * v[0] + m[3] * v[1] + m[6] * v[2], m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
            m[2] * v[0] + m[5] * v[1] + m[8] * v[2]};
}

/// Powers of lights.
float ge_pow(float base, float exponent) {
    if (exponent <= 0.0f) return 1.0f;
    if (!(base > 0.0f)) return 0.0f;
    const float log = ge_log2(base) * exponent;
    const float whole = std::floor(log);
    return std::ldexp(1.0f + log - whole, static_cast<int>(std::max(whole, -64.0f)));
}

/// The GE computes with 24-bit floats: the low 8 bits of the mantissa are missing.
float ge_float(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    bits &= 0xFFFFFF00u;
    std::memcpy(&v, &bits, sizeof(bits));
    return v;
}

/// A product of two such numbers. In double, where nothing is rounded before the bits are cut off.
float ge_product(float a, float b) {
    const double product = static_cast<double>(a) * static_cast<double>(b);
    uint64_t bits = 0;
    std::memcpy(&bits, &product, sizeof(bits));
    if (((bits >> 52) & 0x7FFu) == 0x7FFu) return static_cast<float>(product);
    bits &= ~((uint64_t{1} << 37) - 1u);
    double cut = 0.0;
    std::memcpy(&cut, &bits, sizeof(cut));
    return static_cast<float>(cut);
}

using Factors = SoftwareGeBackend::Factors;

/// Gets four numbers ready for ge_row().
Factors factors(const std::array<float, 4>& v) {
    Factors f;
    for (size_t i = 0; i < 4; ++i) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v[i], sizeof(bits));
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if (exponent == 0u) continue; // counts as 0
        f.value[i] = v[i];
        f.exponent[i] = static_cast<int32_t>(exponent);
    }
    return f;
}

double double_power_of_two(int32_t exponent) {
    const uint64_t bits = static_cast<uint64_t>(exponent + 1023) << 52;
    double power = 0.0;
    std::memcpy(&power, &bits, sizeof(power));
    return power;
}

/// The sum of four products as the GE forms a row of a matrix, measured by the author of PPSSPP's software renderer (GEMath.h,
/// probes 32, 34, 35 and 42): every product keeps 16 or 17 bits, all are cut to the steps of the one with the largest
/// exponents, and the exact sum of that is cut to 16 bits.
float ge_row(const Factors& a, const Factors& b) {
    const int32_t largest = std::max(std::max(a.exponent[0] + b.exponent[0], a.exponent[1] + b.exponent[1]),
                                     std::max(a.exponent[2] + b.exponent[2], a.exponent[3] + b.exponent[3]));
    if (largest <= 0) return 0.0f;
    const int32_t step = largest - 2 * 127 - 15;
    const double steps = double_power_of_two(-step); // in one
    int32_t sum = 0;
    for (size_t i = 0; i < 4; ++i) sum += static_cast<int32_t>(a.value[i] * b.value[i] * steps);
    return sum == 0 ? 0.0f : ge_float(static_cast<float>(sum * double_power_of_two(step)));
}

/// Four rows with the same first factors: ge_row() of `a` with each of `b`.
std::array<float, 4> ge_rows(const Factors& a, const std::array<Factors, 4>& b) {
    std::array<float, 4> out;
#if ANYPSP_GPU_SSE2
    // Every corner of every triangle comes through here, so all four are done at once.
    const __m128i zero = _mm_setzero_si128();
    std::array<__m128i, 4> exponent;
    for (size_t i = 0; i < 4; ++i) exponent[i] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b[i].exponent.data()));
    const __m128i low01 = _mm_unpacklo_epi32(exponent[0], exponent[1]), low23 = _mm_unpacklo_epi32(exponent[2], exponent[3]);
    const __m128i high01 = _mm_unpackhi_epi32(exponent[0], exponent[1]), high23 = _mm_unpackhi_epi32(exponent[2], exponent[3]);
    const auto sum_of = [&](const __m128i& row, size_t i) { return _mm_add_epi32(row, _mm_set1_epi32(a.exponent[i])); };
    // They fit into 16 bits, and SSE2 only has the larger one of those.
    const __m128i largest = _mm_max_epi16(_mm_max_epi16(sum_of(_mm_unpacklo_epi64(low01, low23), 0), sum_of(_mm_unpackhi_epi64(low01, low23), 1)),
                                          _mm_max_epi16(sum_of(_mm_unpacklo_epi64(high01, high23), 2), sum_of(_mm_unpackhi_epi64(high01, high23), 3)));
    const __m128i some = _mm_cmpgt_epi32(largest, zero), step = _mm_sub_epi32(largest, _mm_set1_epi32(2 * 127 + 15));
    const __m128i steps_bits = _mm_slli_epi32(_mm_sub_epi32(_mm_set1_epi32(1023), step), 20);
    const __m128i step_bits = _mm_slli_epi32(_mm_add_epi32(step, _mm_set1_epi32(1023)), 20);
    const auto two = [&](const __m128i& steps, const __m128i& one, const Factors& first, const Factors& second) {
        __m128i sum = zero;
        for (size_t i = 0; i < 4; ++i) {
            const __m128d factor = _mm_set_pd(second.value[i], first.value[i]);
            sum = _mm_add_epi32(sum, _mm_cvttpd_epi32(_mm_mul_pd(_mm_mul_pd(factor, _mm_set1_pd(a.value[i])), _mm_castsi128_pd(steps))));
        }
        return _mm_cvtpd_ps(_mm_mul_pd(_mm_cvtepi32_pd(sum), _mm_castsi128_pd(one)));
    };
    const __m128 low = two(_mm_unpacklo_epi32(zero, steps_bits), _mm_unpacklo_epi32(zero, step_bits), b[0], b[1]);
    const __m128 high = two(_mm_unpackhi_epi32(zero, steps_bits), _mm_unpackhi_epi32(zero, step_bits), b[2], b[3]);
    const __m128i cut = _mm_and_si128(_mm_castps_si128(_mm_movelh_ps(low, high)), _mm_and_si128(some, _mm_set1_epi32(~0xFF)));
    _mm_storeu_ps(out.data(), _mm_castsi128_ps(cut));
#else
    for (size_t i = 0; i < 4; ++i) out[i] = ge_row(a, b[i]);
#endif
    return out;
}

/// Two to the power of `exponent`, which must give a normal number.
float power_of_two(int32_t exponent) {
    const uint32_t bits = static_cast<uint32_t>(exponent + 127) << 23;
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

/// The exponent in the bits of a float: 0 for 1.0 to 2.0.
int32_t exponent_of(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return static_cast<int32_t>((bits >> 23) & 0xFFu) - 127;
}

/// Adds like the GE, which first cuts both numbers to the precision of the larger one.
float ge_add(float a, float b) {
    if (b == 0.0f) return a;
    const float larger = std::max(std::fabs(a), std::fabs(b));
    if (!(larger > 1.0e-30f) || !is_finite(a) || !is_finite(b)) {
        if (!(larger > 0.0f) || !is_finite(larger)) return a + b;
        int exponent = 0;
        std::frexp(larger, &exponent);
        const float step = std::ldexp(1.0f, exponent - 16);
        return (std::trunc(a / step) + std::trunc(b / step)) * step;
    }
    // Both fit into 16 bits when counted in steps.
    const int32_t exponent = exponent_of(larger) - 15;
    const float step = power_of_two(exponent), per_step = 1.0f / step;
    return static_cast<float>(static_cast<int32_t>(a * per_step) + static_cast<int32_t>(b * per_step)) * step;
}

/// How the GE works out 1 / w: 128 straight pieces, each with its start in steps of 1 / 2^17 and its slope. Every value was
/// measured on a PSP by the author of PPSSPP's software renderer (GPU/Software/GEMath.cpp, GPL 2 or later).
constexpr std::array<std::array<int32_t, 2>, 128> kReciprocal = {{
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

float ge_reciprocal(float w) {
    uint32_t bits = 0;
    std::memcpy(&bits, &w, sizeof(bits));
    const int32_t exponent = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127;
    if (exponent < -100 || exponent > 100) return 1.0f / w;
    const uint32_t fraction = (bits >> 8) & 0x7FFFu;
    const auto& [start, slope] = kReciprocal[fraction >> 8];
    const int32_t steps = (64 * start + 63 + slope * static_cast<int32_t>(fraction & 255u)) >> 7;
    return std::copysign(static_cast<float>(steps) * power_of_two(-16 - exponent), w);
}

/// A NaN counts as an infinity with its sign.
float nan_to_infinity(float v) { return std::isnan(v) ? std::copysign(INFINITY, v) : v; }

/// Decodes one 4x4 GE DXT block. The GE stores the index rows before the two
/// endpoint colors, and the alpha block after the color block.
void decode_dxt_block(const uint8_t* src, uint32_t format, uint32_t out[16]) {
    const auto rd16 = [](const uint8_t* p) { return static_cast<uint32_t>(p[0] | (p[1] << 8)); };
    const uint32_t c0 = rd16(src + 4), c1 = rd16(src + 6);
    const auto expand = [](uint32_t c) -> std::array<uint32_t, 3> {
        return {((c >> 11) & 0x1Fu) << 3, ((c >> 5) & 0x3Fu) << 2, (c & 0x1Fu) << 3};
    };
    const auto a = expand(c0), b = expand(c1);
    std::array<uint32_t, 4> colors{};
    colors[0] = pack_rgba(a[0], a[1], a[2], 255u);
    colors[1] = pack_rgba(b[0], b[1], b[2], 255u);
    if (c0 > c1) {
        colors[2] = pack_rgba((2 * a[0] + b[0]) / 3, (2 * a[1] + b[1]) / 3, (2 * a[2] + b[2]) / 3, 255u);
        colors[3] = pack_rgba((a[0] + 2 * b[0]) / 3, (a[1] + 2 * b[1]) / 3, (a[2] + 2 * b[2]) / 3, 255u);
    } else {
        colors[2] = pack_rgba((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2, 255u);
        colors[3] = 0u;
    }
    std::array<uint32_t, 8> alphas{};
    uint64_t alpha_bits = 0;
    if (format == 10u) {
        for (int i = 0; i < 6; ++i) alpha_bits |= static_cast<uint64_t>(src[8 + i]) << (8 * i);
        const uint32_t a0 = src[14], a1 = src[15];
        alphas[0] = a0;
        alphas[1] = a1;
        for (uint32_t i = 2; i < 8; ++i) {
            if (a0 > a1) alphas[i] = ((8u - i) * a0 + (i - 1u) * a1) / 7u;
            else alphas[i] = i < 6u ? ((6u - i) * a0 + (i - 1u) * a1) / 5u : (i == 6u ? 0u : 255u);
        }
    }
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 4; ++x) {
            uint32_t c = colors[(src[y] >> (x * 2u)) & 3u];
            const uint32_t i = y * 4u + x;
            if (format == 9u) {
                const uint32_t nibble = (rd16(src + 8 + y * 2u) >> (x * 4u)) & 0xFu;
                c = (c & 0x00FFFFFFu) | (nibble << 28);
            } else if (format == 10u) {
                c = (c & 0x00FFFFFFu) | (alphas[(alpha_bits >> (3u * i)) & 7u] << 24);
            }
            out[i] = c;
        }
    }
}

VertexLayout vertex_layout(uint32_t type) {
    VertexLayout l;
    l.tex_fmt = type & 3u;
    l.color_fmt = (type >> 2) & 7u;
    l.normal_fmt = (type >> 5) & 3u;
    l.pos_fmt = (type >> 7) & 3u;
    l.weight_fmt = (type >> 9) & 3u;
    l.weight_count = l.weight_fmt ? ((type >> 14) & 7u) + 1u : 0u;
    l.morph_count = ((type >> 18) & 7u) + 1u;
    constexpr uint32_t kSize[4] = {0, 1, 2, 4};
    uint32_t cur = 0, align = 1;
    const auto place = [&](uint32_t size, uint32_t count) {
        if (size == 0) return cur;
        align = std::max(align, size);
        cur = (cur + size - 1u) & ~(size - 1u);
        const uint32_t at = cur;
        cur += size * count;
        return at;
    };
    l.weight_off = place(kSize[l.weight_fmt], l.weight_count);
    l.tex_off = place(kSize[l.tex_fmt], 2);
    l.color_off = place(l.color_fmt == 7u ? 4u : (l.color_fmt >= 4u ? 2u : 0u), 1);
    l.normal_off = place(kSize[l.normal_fmt], 3);
    l.pos_off = place(kSize[l.pos_fmt], 3);
    l.morph_stride = (cur + align - 1u) & ~(align - 1u);
    l.stride = l.morph_stride * l.morph_count;
    return l;
}

float read_component(const uint8_t* p, uint32_t fmt, uint32_t index, bool raw, bool is_signed = true) {
    switch (fmt) {
    case 1: {
        const float v = is_signed ? static_cast<float>(static_cast<int8_t>(p[index])) : static_cast<float>(p[index]);
        return raw ? v : v / 128.0f;
    }
    case 2: {
        uint16_t bits = 0;
        std::memcpy(&bits, p + index * 2u, 2);
        const float v = is_signed ? static_cast<float>(static_cast<int16_t>(bits)) : static_cast<float>(bits);
        return raw ? v : v / 32768.0f;
    }
    case 3: {
        float v = 0.0f;
        std::memcpy(&v, p + index * 4u, 4);
        return v;
    }
    default: return 0.0f;
    }
}

} // namespace

uint32_t ge_vertex_size(uint32_t vertex_type) { return vertex_layout(vertex_type).stride; }

namespace {
constexpr uint32_t kVramSize = 0x00200000u;
}

SoftwareGeBackend::~SoftwareGeBackend() = default;

SoftwareGeBackend::SoftwareGeBackend(uint32_t width, uint32_t height)
    : width_(width), height_(height),
      fb_(static_cast<size_t>(width) * height, 0),
      z_buf_(static_cast<size_t>(width) * height, 1.0f),
      scissor_x1_(width > 0 ? static_cast<int32_t>(width - 1) : 0),
      scissor_y1_(height > 0 ? static_cast<int32_t>(height - 1) : 0) {
    world_mtx_ = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    view_mtx_  = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    texgen_mtx_ = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    proj_mtx_  = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
    vp_x_scale_ = static_cast<float>(width) * 0.5f;
    vp_y_scale_ = -static_cast<float>(height) * 0.5f;
    vp_x_pos_ = 2048.0f;
    vp_y_pos_ = 2048.0f;
    offset_x_ = 2048.0f - static_cast<float>(width) * 0.5f;
    offset_y_ = 2048.0f - static_cast<float>(height) * 0.5f;
    // Register values that make a list without setup commands draw plainly.
    regs_[0x2C] = 0x3F8000u;                 // first morph weight = 1.0
    regs_[0x48] = regs_[0x49] = 0x3F8000u;   // texture scale = 1.0
    regs_[0x55] = regs_[0x56] = 0xFFFFFFu;   // ambient/diffuse material
    regs_[0x58] = 0xFFu;                     // ambient material alpha
    regs_[0xC9] = 0x100u;                    // modulate, texture alpha used
    regs_[0xD2] = 3u;                        // 8888 target
    regs_[0xD7] = 0xFFFFu;                   // max depth
    regs_[0xDE] = 5u;                        // depth <=
    regs_[0xDF] = 0x32u;                     // src alpha, 1 - src alpha
}

void SoftwareGeBackend::set_memory_reader(std::function<uint32_t(uint32_t)> read_u32) {
    flush();
    read_u32_ = std::move(read_u32);
    host_ = nullptr;
    texture_dirty_ = true;
}

void SoftwareGeBackend::set_host_memory(std::function<uint8_t*(uint32_t, size_t)> host) {
    flush();
    host_ = std::move(host);
    texture_dirty_ = true;
}

namespace {
/// VRAM and its mirrors take 8 MB and then start again.
uint32_t wrap_vram(uint32_t addr) {
    return (addr & 0x0F000000u) == 0x04000000u ? 0x04000000u | (addr & 0x007FFFFFu) : addr;
}
} // namespace

/// Writes in units of 32 bytes, because two of the VRAM mirrors are only contiguous that far.
bool SoftwareGeBackend::store_bytes(uint32_t addr, const uint8_t* src, size_t size) {
    finish_drawing_to(addr, size);
    if (drawer_) drawer_->memory_changed();
    fingerprints_.clear();
    for (size_t done = 0; done < size;) {
        const uint32_t at = addr + static_cast<uint32_t>(done);
        const size_t part = std::min<size_t>(32u - (at & 31u), size - done);
        uint8_t* p = host_(wrap_vram(at), part);
        if (!p) return false;
        std::memcpy(p, src + done, part);
        done += part;
    }
    return true;
}

/// Memory that can be read in one piece, or nullptr.
const uint8_t* SoftwareGeBackend::direct(uint32_t addr, size_t size) {
    if (!host_) return nullptr;
    finish_drawing_to(addr, size);
    return host_(addr, size);
}

/// Draws the waiting shapes when they can change this part of video memory.
void SoftwareGeBackend::draw_waiting_in(uint32_t start, size_t size) {
    const auto touches = [&](const Range& range) { return start < range.end && start + size > range.start; };
    // The mirrors show the same memory in other orders.
    if (start + size > kVramSize || touches(color_range()) || touches(depth_range())) draw_waiting();
}

/// Brings memory up to date when waiting shapes or the graphics card have something newer.
void SoftwareGeBackend::finish_drawing_to(uint32_t addr, size_t size) {
    if (!is_waiting() || (addr & 0x0F000000u) != 0x04000000u) return;
    const uint32_t start = addr & 0x007FFFFFu;
    draw_waiting_in(start, size);
    if (start + size > kVramSize) read_back(0, kVramSize);
    else read_back(start, start + static_cast<uint32_t>(size));
}

bool SoftwareGeBackend::fetch(uint32_t addr, void* dst, size_t size) {
    finish_drawing_to(addr, size);
    if (host_) {
        if (const uint8_t* p = host_(addr, size)) {
            std::memcpy(dst, p, size);
            return true;
        }
        auto* out = static_cast<uint8_t*>(dst);
        for (size_t done = 0; done < size;) {
            const uint32_t at = addr + static_cast<uint32_t>(done);
            const size_t part = std::min<size_t>(32u - (at & 31u), size - done);
            const uint8_t* p = host_(wrap_vram(at), part);
            if (!p) return false;
            std::memcpy(out + done, p, part);
            done += part;
        }
        return true;
    }
    if (!read_u32_) return false;
    auto* out = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < size;) {
        const uint32_t at = addr + static_cast<uint32_t>(i);
        const uint32_t word = read_u32_(at & ~3u);
        for (uint32_t b = at & 3u; b < 4u && i < size; ++b, ++i) {
            out[i] = static_cast<uint8_t>(word >> (b * 8u));
        }
    }
    return true;
}

float SoftwareGeBackend::reg_float(uint32_t index) const { return ge_f24_to_f32(regs_[index]); }

namespace {

/// ANYPSP_TRACE_GFX=commands also prints every command of the display lists.
bool trace_commands() {
    static const bool wanted = [] {
        const char* value = std::getenv("ANYPSP_TRACE_GFX");
        return value && std::string_view(value) == "commands";
    }();
    return wanted;
}

} // namespace

void SoftwareGeBackend::on_command(const GeCommand& cmd) {
    if (trace_commands()) std::fprintf(stderr, "[TRACE_GFX]     %02X %06X\n", cmd.opcode, cmd.data);
    if (std::exchange(regs_[cmd.opcode], cmd.data) != cmd.data) state_changed_ = true;
    timing_.on_command(cmd.opcode, regs_);
    const auto matrix = [&](auto& m, uint32_t& index, bool transform = true) {
        if (index < m.size()) m[index++] = ge_f24_to_f32(cmd.data);
        if (transform) has_3d_transform_ = true;
    };
    switch (static_cast<GeCmd>(cmd.opcode)) {
    case GeCmd::VertexType: vertex_type_ = cmd.data; break;
    case GeCmd::AlphaBlendEnable: set_blend_enabled((cmd.data & 1u) != 0); break;
    case GeCmd::ZTestEnable: set_z_test_enabled((cmd.data & 1u) != 0); break;
    case GeCmd::BoneMatrixNum: bone_idx_ = cmd.data & 0x7Fu; break;
    case GeCmd::BoneMatrixData: matrix(bone_mtx_, bone_idx_, false); break;
    case GeCmd::WorldMatrixNum: world_idx_ = cmd.data & 0xFu; break;
    case GeCmd::WorldMatrixData: matrix(world_mtx_, world_idx_); break;
    case GeCmd::ViewMatrixNum: view_idx_ = cmd.data & 0xFu; break;
    case GeCmd::ViewMatrixData: matrix(view_mtx_, view_idx_); break;
    case GeCmd::ProjMatrixNum: proj_idx_ = cmd.data & 0xFu; break;
    case GeCmd::ProjMatrixData: matrix(proj_mtx_, proj_idx_); break;
    case GeCmd::TexGenMatrixNum: texgen_idx_ = cmd.data & 0xFu; break;
    case GeCmd::TexGenMatrixData: matrix(texgen_mtx_, texgen_idx_, false); break;
    case GeCmd::ViewportXScale: vp_x_scale_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportYScale: vp_y_scale_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportZScale: vp_z_scale_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportXPos: vp_x_pos_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportYPos: vp_y_pos_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportZPos: vp_z_pos_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::OffsetX: offset_x_ = static_cast<float>(cmd.data & 0xFFFFu) / 16.0f; break;
    case GeCmd::OffsetY: offset_y_ = static_cast<float>(cmd.data & 0xFFFFu) / 16.0f; break;
    case GeCmd::FrameBufPtr: target_bound_ = state_changed_ = true; break;
    case GeCmd::ZBufPtr: depth_bound_ = state_changed_ = true; break;
    case GeCmd::TextureMapEnable:
        texture_enabled_ = (cmd.data & 1u) != 0;
        texture_dirty_ = true;
        break;
    case GeCmd::LoadClut:
        // The GE copies the palette now; the program may reuse its memory later.
        clut_loaded_ = fetch(clut_address(), clut_ram_.data(),
                             std::min<size_t>((cmd.data & 0x3Fu) * 32u, clut_ram_.size()));
        texture_dirty_ = true;
        break;
    case GeCmd::TexAddr0:
    case GeCmd::TexBufWidth0:
    case GeCmd::ClutAddr:
    case GeCmd::ClutAddrUpper:
    case GeCmd::TexSize0:
    case GeCmd::TexMode:
    case GeCmd::TexFormat:
    case GeCmd::ClutFormat:
    case GeCmd::TexFlush:
        texture_dirty_ = true;
        break;
    case GeCmd::Region2:
        region_x1_ = static_cast<int32_t>(cmd.data & 0x3FFu);
        region_y1_ = static_cast<int32_t>((cmd.data >> 10) & 0x3FFu);
        break;
    case GeCmd::Scissor1:
        scissor_x0_ = static_cast<int32_t>(cmd.data & 0x3FFu);
        scissor_y0_ = static_cast<int32_t>((cmd.data >> 10) & 0x3FFu);
        break;
    case GeCmd::Scissor2:
        scissor_x1_ = static_cast<int32_t>(cmd.data & 0x3FFu);
        scissor_y1_ = static_cast<int32_t>((cmd.data >> 10) & 0x3FFu);
        break;
    case GeCmd::TransferStart: transfer_block(); break;
    default:
        if (cmd.opcode == 0xF7u) immediate_vertex(cmd.data);
        if (cmd.opcode >= 0xA0u && cmd.opcode <= 0xC6u) texture_dirty_ = true; // other mip levels and the filter
        break;
    }
}

void SoftwareGeBackend::transfer_block() {
    if (!host_) return;
    const uint32_t bpp = (regs_[0xEA] & 1u) ? 4u : 2u;
    const uint32_t src = (regs_[0xB2] & 0xFFFFF0u) | ((regs_[0xB3] & 0xFF0000u) << 8);
    const uint32_t dst = (regs_[0xB4] & 0xFFFFF0u) | ((regs_[0xB5] & 0xFF0000u) << 8);
    const uint32_t src_stride = regs_[0xB3] & 0x7F8u, dst_stride = regs_[0xB5] & 0x7F8u;
    const uint32_t sx = regs_[0xEB] & 0x3FFu, sy = (regs_[0xEB] >> 10) & 0x3FFu;
    const uint32_t dx = regs_[0xEC] & 0x3FFu, dy = (regs_[0xEC] >> 10) & 0x3FFu;
    const uint32_t w = (regs_[0xEE] & 0x3FFu) + 1u, h = ((regs_[0xEE] >> 10) & 0x3FFu) + 1u;
    const uint32_t row_size = w * bpp;
    // The GE copies 64 bytes at a time, which shows when a row is copied over its own later part.
    constexpr uint32_t kChunk = 64;
    const uint32_t distance = (dst + (dy * dst_stride + dx) * bpp) - (src + (sy * src_stride + sx) * bpp);
    const uint32_t chunk = distance != 0 && distance < row_size ? kChunk : row_size;
    // Everything at once, because each wait for the graphics card takes long.
    finish_drawing_to(src + (sy * src_stride + sx) * bpp, size_t{h - 1u} * src_stride * bpp + row_size);
    finish_drawing_to(dst + (dy * dst_stride + dx) * bpp, size_t{h - 1u} * dst_stride * bpp + row_size);
    std::vector<uint8_t> bytes(chunk);
    bool valid = true;
    for (uint32_t y = 0; y < h && valid; ++y) {
        const uint32_t from = src + ((sy + y) * src_stride + sx) * bpp;
        const uint32_t to = dst + ((dy + y) * dst_stride + dx) * bpp;
        for (uint32_t at = 0; at < row_size && valid; at += chunk) {
            const size_t size = std::min(chunk, row_size - at);
            valid = fetch(from + at, bytes.data(), size) && store_bytes(to + at, bytes.data(), size);
        }
    }
    texture_dirty_ = true;
}

uint32_t SoftwareGeBackend::decode_color(uint32_t col_fmt, uint32_t raw) const {
    switch (col_fmt) {
    case 4: return decode_rgb565(static_cast<uint16_t>(raw));   // GU_COLOR_5650
    case 5: return decode_rgba5551(static_cast<uint16_t>(raw)); // GU_COLOR_5551
    case 6: return decode_rgba4444(static_cast<uint16_t>(raw)); // GU_COLOR_4444
    case 7: return raw;                                         // GU_COLOR_8888
    default: return 0xFFFFFFFFu;
    }
}

uint32_t SoftwareGeBackend::clut_address() const {
    return (regs_[0xB0] & 0x00FFFFF0u) | ((regs_[0xB1] << 8) & 0x0F000000u);
}

namespace {

/// Fingerprint of a block of memory, 32 bytes per step.
std::array<uint64_t, 2> hash_bytes(const uint8_t* p, size_t size) {
    constexpr uint64_t kA = 0x9E3779B97F4A7C15u, kB = 0xC2B2AE3D27D4EB4Fu;
    std::array<uint64_t, 4> lane{size, kA, kB, ~static_cast<uint64_t>(size)};
    const auto step = [&](const uint8_t* at) {
        std::array<uint64_t, 4> word;
        std::memcpy(word.data(), at, sizeof(word));
        for (size_t i = 0; i < 4; ++i) {
            lane[i] = (lane[i] ^ word[i]) * kA;
            lane[i] ^= lane[i] >> 29;
        }
    };
    size_t done = 0;
    for (; done + 32u <= size; done += 32u) step(p + done);
    if (done < size) {
        std::array<uint8_t, 32> rest{};
        std::memcpy(rest.data(), p + done, size - done);
        step(rest.data());
    }
    const auto mix = [](uint64_t a, uint64_t b) {
        a = (a ^ (b >> 31) ^ (b << 33)) * kB;
        return a ^ (a >> 32);
    };
    return {mix(mix(mix(lane[0], lane[1]), lane[2]), lane[3]), mix(mix(mix(lane[3], lane[1]), lane[0]), lane[2])};
}

} // namespace

/// Decodes the texture and, when the filter uses them, its smaller copies.
bool SoftwareGeBackend::decode_texture() {
    texture_dirty_ = false;
    texture_valid_ = false;
    mips_.fill(nullptr);
    state_changed_ = true;
    mip_count_ = 0;
    if (!texture_enabled_ || (!read_u32_ && !host_)) return false;
    const bool uses_mips = (regs_[0xC6] & 4u) != 0u;
    const uint32_t count = uses_mips ? ((regs_[0xC2] >> 16) & 7u) + 1u : 1u;
    while (mip_count_ < count && (mips_[mip_count_] = find_mip(mip_count_))) ++mip_count_;
    texture_valid_ = mip_count_ != 0u;
    return texture_valid_;
}

/// Decodes a mip level, unless the same data was decoded with the same settings before.
std::shared_ptr<const MipLevel> SoftwareGeBackend::find_mip(uint32_t level) {
    // Coordinates may use sizes up to 32768, but only 512 texels are read in each direction.
    const uint32_t w = 1u << std::min(regs_[0xB8u + level] & 0xFu, 9u);
    const uint32_t h = 1u << std::min((regs_[0xB8u + level] >> 8) & 0xFu, 9u);
    const uint32_t fmt = regs_[0xC3] & 0xFu;
    const uint32_t addr = (regs_[0xA0u + level] & 0x00FFFFF0u) | ((regs_[0xA8u + level] << 8) & 0x0F000000u);
    if (addr == 0 || fmt > 10u) return nullptr;
    constexpr uint32_t kBits[11] = {16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8};
    const bool dxt = fmt >= 8u;
    const uint32_t rows = dxt ? (h + 3u) / 4u : h;
    const bool swizzled = (regs_[0xC2] & 1u) != 0u && !dxt;
    // Rows begin every 16 bytes or a multiple of it. A texture that is wider than they are goes on in the following memory.
    const auto bytes_of = [&](uint32_t texels) {
        return dxt ? ((texels + 3u) / 4u) * (fmt == 8u ? 8u : 16u) : (texels * kBits[fmt] + 7u) / 8u;
    };
    const uint32_t buf_width = regs_[0xA8u + level] & 0x7FFu;
    const uint32_t row_bytes = std::max(16u, dxt ? bytes_of(buf_width) : bytes_of(buf_width) & ~15u);
    const uint32_t wide_bytes = std::max(row_bytes, (bytes_of(w) + 15u) & ~15u);
    const uint32_t stored_rows = swizzled ? (rows + 7u) & ~7u : rows;
    // The last rows may run past mapped memory when the size is rounded up.
    const uint32_t last_rows = swizzled ? 8u : 1u;
    const size_t size = static_cast<size_t>(row_bytes) * (stored_rows - last_rows) + size_t{wide_bytes} * last_rows;
    if (drawer_ && host_ && fmt <= 3u && !swizzled && (addr & 0x0F000000u) == 0x04000000u) {
        const uint32_t start = addr & 0x007FFFFFu;
        const uint8_t* vram = start + size <= kVramSize ? host_(0x04000000u, kVramSize) : nullptr;
        if (vram) {
            draw_waiting_in(start, size);
            if (auto mip = drawer_->copy_texture({start, row_bytes, fmt, w, h}, vram)) return mip;
        }
    }
    const uint8_t* data = direct(addr, size);
    std::vector<uint8_t> copy;
    if (!data) {
        copy.resize(size);
        for (size_t at = 0; at < size; at += row_bytes) {
            if (!fetch(addr + static_cast<uint32_t>(at), copy.data() + at, std::min<size_t>(row_bytes, size - at))) {
                if (at == 0) return nullptr;
                break;
            }
        }
        data = copy.data();
    }

    const uint32_t clut_format = regs_[0xC5];
    const uint32_t pal_fmt = clut_format & 3u;
    // Each smaller copy can have its own palette behind that of the one before (probe 90 of PPSSPP's author).
    const bool own_palettes = (regs_[0xC2] & 0x100u) != 0u && (regs_[0xC6] & 4u) != 0u;
    const uint32_t behind = !own_palettes ? 0u : fmt == 4u ? level * 16u : fmt == 5u && pal_fmt != 3u ? level * 256u : 0u;
    const auto palette_entry = [&](uint32_t index) -> uint32_t {
        const uint32_t slot = (transform_clut_index(index, clut_format) + behind) & (pal_fmt == 3u ? 0xFFu : 0x1FFu);
        const uint32_t size = pal_fmt == 3u ? 4u : 2u;
        uint32_t raw = 0;
        if (clut_loaded_) {
            if ((slot + 1u) * size <= clut_ram_.size()) std::memcpy(&raw, clut_ram_.data() + slot * size, size);
        } else {
            fetch(clut_address() + slot * size, &raw, size);
        }
        return decode_color(pal_fmt + 4u, raw);
    };
    std::vector<uint32_t> palette;
    if (fmt == 4u || fmt == 5u) {
        palette.resize(fmt == 4u ? 16u : 256u);
        for (uint32_t i = 0; i < palette.size(); ++i) palette[i] = palette_entry(i);
    }

    // Formats 6 and 7 look up more colors than fit into a list, so all of the palette counts.
    const bool wide_index = fmt == 6u || fmt == 7u;
    TextureKey key{};
    key.settings = {w | (h << 16), row_bytes, fmt | (swizzled ? 0x100u : 0u), wide_index ? clut_format : 0u};
    key.data = fingerprint(addr, data, size);
    key.palette = wide_index ? hash_bytes(clut_ram_.data(), clut_ram_.size())
                             : hash_bytes(reinterpret_cast<const uint8_t*>(palette.data()), palette.size() * 4u);
    const bool cacheable = !wide_index || clut_loaded_;
    if (const auto known = textures_.find(key); cacheable && known != textures_.end()) {
        CachedMip& cached = known->second;
        cached.last_use = frames_finished_;
        if (cached.file && cached.file->done.load(std::memory_order_acquire)) {
            const auto file = std::move(cached.file);
            if (file->mip) {
                texture_bytes_ += file->mip->rgba.size() * 4u;
                texture_bytes_ -= cached.mip->rgba.size() * 4u;
                cached.mip = file->mip;
                if (texture_bytes_ > most_texture_bytes()) {
                    drop_old_textures();
                    return file->mip;
                }
            }
        }
        return cached.mip;
    }
    std::string file_name;
    std::shared_ptr<const TextureFiles::Picture> file;
    if (texture_files_ && cacheable) {
        char name[64];
        std::snprintf(name, sizeof(name), "%016llx-%016llx-%ux%u-%u", static_cast<unsigned long long>(key.data[0]),
                      static_cast<unsigned long long>(key.palette[0]), w, h, fmt);
        file_name = name;
        file = texture_files_->find(file_name, w, h); // until it is read, the program's own texture is drawn
    }
    if (swizzled) {
        copy = unswizzle_16x8(data, row_bytes, stored_rows, wide_bytes);
        data = copy.data();
    }
    const size_t next_row = swizzled ? wide_bytes : row_bytes;

    std::vector<uint32_t> rgba(static_cast<size_t>(w) * h, 0);
    if (dxt) {
        const uint32_t block = fmt == 8u ? 8u : 16u;
        for (uint32_t by = 0; by < rows; ++by) {
            for (uint32_t bx = 0; bx < (w + 3u) / 4u; ++bx) {
                uint32_t texels[16];
                decode_dxt_block(data + static_cast<size_t>(by) * row_bytes + bx * block, fmt, texels);
                for (uint32_t i = 0; i < 16u; ++i) {
                    const uint32_t x = bx * 4u + (i & 3u), y = by * 4u + (i >> 2);
                    if (x < w && y < h) rgba[static_cast<size_t>(y) * w + x] = texels[i];
                }
            }
        }
    } else {
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* row = data + y * next_row;
            uint32_t* out = rgba.data() + static_cast<size_t>(y) * w;
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t raw = 0;
                switch (fmt) {
                case 3: std::memcpy(&out[x], row + x * 4u, 4); break;
                case 4: out[x] = palette[(row[x / 2u] >> ((x & 1u) * 4u)) & 0xFu]; break;
                case 5: out[x] = palette[row[x]]; break;
                case 6: std::memcpy(&raw, row + x * 2u, 2); out[x] = palette_entry(raw); break;
                case 7: std::memcpy(&raw, row + x * 4u, 4); out[x] = palette_entry(raw); break;
                default: std::memcpy(&raw, row + x * 2u, 2); out[x] = decode_color(fmt + 4u, raw); break;
                }
            }
        }
    }
    auto mip = std::make_shared<MipLevel>();
    mip->rgba = std::move(rgba);
    mip->width = w;
    mip->height = h;
    if (!file_name.empty() && !file && texture_files_->saves()) texture_files_->save(file_name, *mip);
    if (cacheable) {
        texture_bytes_ += mip->rgba.size() * 4u;
        textures_[key] = {mip, frames_finished_, std::move(file)};
        if (texture_bytes_ > most_texture_bytes()) drop_old_textures();
    }
    return mip;
}

/// hash_bytes(), but only once as long as memory most likely stays the same. A program that writes to
/// a texture has to call the system before the GE sees that, unless it avoids the cache, for which
/// a few samples are compared.
std::array<uint64_t, 2> SoftwareGeBackend::fingerprint(uint32_t addr, const uint8_t* data, size_t size) {
    // The GE itself writes to video memory.
    if (!deferred_ || (addr & 0x0F000000u) == 0x04000000u) return hash_bytes(data, size);
    constexpr size_t kSamples = 64;
    uint64_t sample = size;
    for (size_t i = 0; i < kSamples && size >= 8u; ++i) {
        uint64_t word = 0;
        std::memcpy(&word, data + (size - 8u) * i / (kSamples - 1u), 8);
        sample = (sample ^ word) * 0x9E3779B97F4A7C15u;
        sample ^= sample >> 32;
    }
    const auto [entry, is_new] = fingerprints_.try_emplace({addr, size});
    if (is_new || entry->second.sample != sample) entry->second = {hash_bytes(data, size), sample};
    return entry->second.hash;
}

/// Forgets textures that the last pictures did not use, and all of them when that is not enough.
void SoftwareGeBackend::drop_old_textures() {
    for (const uint32_t age : {30u, 2u, 0u}) {
        std::erase_if(textures_, [&](const auto& entry) {
            if (frames_finished_ - entry.second.last_use < age) return false;
            texture_bytes_ -= entry.second.mip->rgba.size() * 4u;
            return true;
        });
        if (texture_bytes_ <= most_texture_bytes() / 2u) return;
    }
}

bool SoftwareGeBackend::sample_texture(float u, float v, uint32_t& rgba) const {
    if (!texture_valid_) return false;
    DrawState state;
    state.regs = regs_;
    state.mips = mips_;
    state.prepare();
    rgba = sample_mip(state, 0, u, v, false);
    return true;
}

void SoftwareGeBackend::decode_vertex(const VertexLayout& l, const uint8_t* raw, GeVertex& out) {
    const bool through = (vertex_type_ & (1u << 23)) != 0u;

    out = GeVertex{};
    out.has_color = l.color_fmt >= 4u;
    Vec3 pos{}, normal{};
    std::array<float, 4> color{};
    for (uint32_t m = 0; m < l.morph_count; ++m) {
        const uint8_t* p = raw + m * l.morph_stride;
        const float k = l.morph_count == 1u ? 1.0f : reg_float(0x2Cu + m);
        out.u += k * read_component(p + l.tex_off, l.tex_fmt, 0, through, false);
        out.v += k * read_component(p + l.tex_off, l.tex_fmt, 1, through, false);
        if (out.has_color) {
            uint32_t word = 0;
            std::memcpy(&word, p + l.color_off, l.color_fmt == 7u ? 4 : 2);
            const uint32_t c = decode_color(l.color_fmt, word);
            for (uint32_t i = 0; i < 4u; ++i) color[i] += k * static_cast<float>(channel(c, i * 8u));
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            normal[i] += k * read_component(p + l.normal_off, l.normal_fmt, i, false);
            // Screen-space depth is an unsigned 16-bit value.
            pos[i] += k * read_component(p + l.pos_off, l.pos_fmt, i, through, !(through && i == 2u));
        }
    }
    if (out.has_color) {
        out.color = pack_rgba(clamp_u8(color[0]), clamp_u8(color[1]), clamp_u8(color[2]), clamp_u8(color[3]));
    }
    if (l.tex_fmt != 0u) last_uv_ = {out.u, out.v};
    else std::tie(out.u, out.v) = std::tie(last_uv_[0], last_uv_[1]);
    if (l.normal_fmt != 0u) last_normal_ = normal;
    else normal = last_normal_;
    if (l.weight_count != 0u && !through) {
        Vec3 skinned{}, skinned_normal{};
        for (uint32_t b = 0; b < l.weight_count; ++b) {
            const float weight = read_component(raw + l.weight_off, l.weight_fmt, b, false, false);
            const Vec3 bp = transform_point(bone_mtx_.data() + b * 12u, pos);
            const Vec3 bn = rotate(bone_mtx_.data() + b * 12u, normal);
            for (uint32_t i = 0; i < 3u; ++i) {
                skinned[i] += weight * bp[i];
                skinned_normal[i] += weight * bn[i];
            }
        }
        pos = skinned;
        normal = skinned_normal;
    }
    out.x = pos[0];
    out.y = pos[1];
    out.z = pos[2];
    out.nx = normal[0];
    out.ny = normal[1];
    out.nz = normal[2];
    if (through) { // screen-space coordinates are in texels
        out.u /= static_cast<float>(1u << (regs_[0xB8] & 0xFu));
        out.v /= static_cast<float>(1u << ((regs_[0xB8] >> 8) & 0xFu));
    }
}

void SoftwareGeBackend::light_vertex(const GeVertex& in, const Vec3& world, const Vec3& normal,
                                     ClipVertex& out) const {
    const auto material = [&](uint32_t reg, uint32_t update_bit) {
        return (in.has_color && (regs_[0x53] & update_bit)) ? in.color : regs_[reg];
    };
    const uint32_t ambient = material(0x55, 1u), diffuse = material(0x56, 2u), specular = material(0x57, 4u);
    const uint32_t alpha_material = (in.has_color && (regs_[0x53] & 1u)) ? channel(in.color, 24) : regs_[0x58] & 0xFFu;
    // One light's part of a channel. The strength counts in steps of 1/256.
    const auto lit = [](uint32_t light, uint32_t surface, uint32_t shift, float strength) {
        const float product = static_cast<float>(mul_channel(channel(light, shift), channel(surface, shift)));
        return static_cast<uint32_t>(std::clamp(product * strength * (256.0f / 255.0f) + 0.001f, 0.0f, 255.0f));
    };
    std::array<uint32_t, 3> primary{}, secondary{};
    for (uint32_t i = 0; i < 3u; ++i) {
        primary[i] = channel(regs_[0x54], i * 8u) + mul_channel(channel(regs_[0x5C], i * 8u), channel(ambient, i * 8u));
    }

    for (uint32_t light = 0; light < 4u; ++light) {
        if (!(regs_[0x18u + light] & 1u)) continue;
        const uint32_t mode = regs_[0x5Fu + light];
        const uint32_t component = mode & 3u, type = (mode >> 8) & 3u;
        Vec3 to_light{reg_float(0x63u + light * 3u), reg_float(0x64u + light * 3u), reg_float(0x65u + light * 3u)};
        float scale = 1.0f;
        if (type != 0u) {
            for (uint32_t i = 0; i < 3u; ++i) to_light[i] -= world[i];
            const float d2 = dot3(to_light, to_light);
            const float falloff = reg_float(0x7Bu + light * 3u) +
                                  reg_float(0x7Cu + light * 3u) * ge_float(std::sqrt(d2)) +
                                  reg_float(0x7Du + light * 3u) * d2;
            scale = falloff == 0.0f ? 1.0f : std::clamp(1.0f / falloff, 0.0f, 1.0f);
        }
        to_light = normalized(to_light);
        if (type == 2u) {
            // Infinite directions behave like very long ones.
            const auto axis = [&](uint32_t reg) { return std::clamp(nan_to_infinity(reg_float(reg)), -1.0e15f, 1.0e15f); };
            const Vec3 dir = normalized({axis(0x6Fu + light * 3u), axis(0x70u + light * 3u), axis(0x71u + light * 3u)});
            const float angle = dot3(dir, to_light);
            const float cutoff = nan_to_infinity(reg_float(0x8Bu + light));
            scale *= angle >= cutoff ? ge_pow(angle, nan_to_infinity(reg_float(0x87u + light))) : 0.0f;
        }
        const uint32_t la = regs_[0x8Fu + light * 3u], ld = regs_[0x90u + light * 3u], ls = regs_[0x91u + light * 3u];
        const float toward = dot3(to_light, normal);
        float facing = std::max(0.0f, toward);
        if (component == 2u) facing = ge_pow(facing, reg_float(0x5B));
        float shine = 0.0f;
        if (component == 1u && toward >= 0.0f) {
            const Vec3 half = normalized({to_light[0] + view_mtx_[2], to_light[1] + view_mtx_[5],
                                          to_light[2] + view_mtx_[8]});
            shine = ge_pow(dot3(half, normal), reg_float(0x5B));
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            primary[i] += lit(la, ambient, i * 8u, scale) + lit(ld, diffuse, i * 8u, scale * facing);
            secondary[i] += lit(ls, specular, i * 8u, scale * shine);
        }
    }
    const bool separate = (regs_[0x5E] & 1u) != 0u;
    for (uint32_t i = 0; i < 3u; ++i) {
        const uint32_t c = separate ? primary[i] : primary[i] + secondary[i];
        out.color[i] = static_cast<float>(std::min(c, 255u));
        out.specular[i] = separate ? static_cast<float>(std::min(secondary[i], 255u)) : 0.0f;
    }
    out.color[3] = static_cast<float>(mul_channel(regs_[0x5D] & 0xFFu, alpha_material));
}

SoftwareGeBackend::ClipVertex SoftwareGeBackend::to_clip(const GeVertex& in) const {
    ClipVertex out;
    const Vec3 model{in.x, in.y, in.z};
    const Factors place = factors({ge_float(model[0]), ge_float(model[1]), ge_float(model[2]), 1.0f});
    const auto [x, y, z, w] = ge_rows(place, to_clip_mtx_);
    out.x = x;
    out.y = y;
    out.z = z;
    out.w = w;
    if (regs_[0x1F] & 1u) out.fog = ge_product(ge_float(ge_add(ge_row(place, eye_depth_), reg_float(0xCD))), reg_float(0xCE));

    Vec3 normal{in.nx, in.ny, in.nz};
    if (regs_[0x51] & 1u) normal = {-normal[0], -normal[1], -normal[2]};
    const uint32_t map_mode = regs_[0xC0] & 3u;
    const bool lit = (regs_[0x17] & 1u) != 0u;
    const Vec3 world_normal = lit || map_mode == 2u ? normalized(rotate(world_mtx_.data(), normal)) : Vec3{};
    if (map_mode == 1u) { // texture matrix
        Vec3 source = model;
        switch ((regs_[0xC0] >> 8) & 3u) {
        case 1: source = {in.u, in.v, 0.0f}; break;
        case 2: source = normalized(normal); break;
        case 3: source = normal; break;
        default: break;
        }
        const Vec3 uvq = transform_point(texgen_mtx_.data(), source);
        out.u = uvq[0];
        out.v = uvq[1];
        out.q = uvq[2];
    } else if (map_mode == 2u) { // environment map: two lights act as the S and T axes
        const auto axis = [&](uint32_t light) {
            Vec3 dir = normalized({reg_float(0x63u + light * 3u), reg_float(0x64u + light * 3u),
                                   reg_float(0x65u + light * 3u)});
            if ((regs_[0x5Fu + light] & 3u) == 1u) { // lights with highlights use the half vector
                dir = normalized({dir[0] + view_mtx_[2], dir[1] + view_mtx_[5], dir[2] + view_mtx_[8]});
            }
            return (1.0f + dot3(dir, world_normal)) * 0.5f;
        };
        out.u = axis(regs_[0xC1] & 3u);
        out.v = axis((regs_[0xC1] >> 8) & 3u);
    } else {
        out.u = in.u * reg_float(0x48) + reg_float(0x4A);
        out.v = in.v * reg_float(0x49) + reg_float(0x4B);
    }

    if (lit) {
        light_vertex(in, transform_point(world_mtx_.data(), model), world_normal, out);
    } else {
        const uint32_t c = in.has_color ? in.color : (regs_[0x55] | (regs_[0x58] << 24));
        for (uint32_t i = 0; i < 4u; ++i) out.color[i] = static_cast<float>(channel(c, i * 8u));
    }
    return out;
}

/// Multiplies the three matrices into one. Call it before to_clip() when they may have changed.
void SoftwareGeBackend::combine_matrices() {
    // Entry [column][row]: what ge_row() needs for one result.
    using Columns = std::array<std::array<float, 4>, 4>;
    const auto columns = [](const std::array<float, 12>& m) {
        Columns c{};
        for (size_t row = 0; row < 4; ++row) {
            for (size_t column = 0; column < 3; ++column) c[column][row] = m[row * 3 + column];
        }
        c[3][3] = 1.0f;
        return c;
    };
    const auto multiply = [](const Columns& a, const Columns& b) {
        Columns c{};
        for (size_t row = 0; row < 4; ++row) {
            const Factors line = factors({a[0][row], a[1][row], a[2][row], a[3][row]});
            for (size_t column = 0; column < 4; ++column) c[column][row] = ge_row(line, factors(b[column]));
        }
        return c;
    };
    Columns projection{};
    for (size_t row = 0; row < 4; ++row) {
        for (size_t column = 0; column < 4; ++column) projection[column][row] = proj_mtx_[row * 4 + column];
    }
    const Columns to_eye = multiply(columns(world_mtx_), columns(view_mtx_));
    eye_depth_ = factors(to_eye[2]);
    const Columns all = multiply(to_eye, projection);
    for (size_t column = 0; column < 4; ++column) to_clip_mtx_[column] = factors(all[column]);
}

/// The GE only knows places to a sixteenth of a pixel.
static float on_grid(float v) { return std::floor(v * 16.0f) / 16.0f; }

ScreenVertex SoftwareGeBackend::to_screen(const ClipVertex& c) const {
    ScreenVertex s;
    const float inv_w = 1.0f / c.w;
    const float ge_inv_w = ge_reciprocal(ge_float(c.w));
    const auto place = [&](float v, float scale, float center) {
        return ge_add(ge_product(ge_product(ge_float(v), ge_inv_w), scale), center);
    };
    s.x = on_grid(place(c.x, vp_x_scale_, vp_x_pos_)) - offset_x_;
    s.y = on_grid(place(c.y, vp_y_scale_, vp_y_pos_)) - offset_y_;
    s.z = std::floor(place(c.z, vp_z_scale_, vp_z_pos_));
    if ((regs_[0x1C] & 1u) != 0u) s.z = std::clamp(s.z, 0.0f, 65535.0f); // each corner, not each pixel
    s.u = c.u * inv_w;
    s.v = c.v * inv_w;
    s.q = c.q * inv_w;
    s.color = c.color;
    s.specular = c.specular;
    s.fog = c.fog;
    return s;
}

ScreenVertex SoftwareGeBackend::from_through(const GeVertex& in) const {
    ScreenVertex s;
    s.x = on_grid(in.x);
    s.y = on_grid(in.y);
    s.z = in.z;
    s.u = in.u * in.inv_w;
    s.v = in.v * in.inv_w;
    s.q = in.inv_w;
    const uint32_t c = in.has_color ? in.color : (regs_[0x55] | (regs_[0x58] << 24));
    for (uint32_t i = 0; i < 4u; ++i) s.color[i] = static_cast<float>(channel(c, i * 8u));
    return s;
}

bool SoftwareGeBackend::read_vertices(uint32_t count, uint32_t vaddr, uint32_t iaddr, std::vector<GeVertex>& out) {
    const uint32_t index_fmt = (vertex_type_ >> 11) & 3u;
    const VertexLayout layout = vertex_layout(vertex_type_);
    const uint32_t stride = layout.stride;
    constexpr uint32_t kLargestVertex = 512;
    if ((!read_u32_ && !host_) || count == 0 || vaddr == 0 || stride == 0 || stride > kLargestVertex ||
        layout.pos_fmt == 0u) {
        return false;
    }
    std::vector<uint8_t> indices;
    if (index_fmt != 0u && iaddr != 0u) {
        indices.resize(static_cast<size_t>(count) << (index_fmt - 1u));
        if (!fetch(iaddr, indices.data(), indices.size())) return false;
    }
    const auto index_of = [&](uint32_t i) {
        if (indices.empty()) return i & 0xFFFFu;
        uint32_t index = 0;
        const size_t size = size_t{1} << (index_fmt - 1u);
        std::memcpy(&index, indices.data() + i * size, size);
        return index & 0xFFFFu;
    };
    uint32_t low = 0, high = std::min(count - 1u, 0xFFFFu);
    if (!indices.empty()) {
        low = 0xFFFFu;
        high = 0;
        for (uint32_t i = 0; i < count; ++i) {
            low = std::min(low, index_of(i));
            high = std::max(high, index_of(i));
        }
    }
    // All of them in one piece, if memory allows.
    const uint8_t* block = direct(vaddr + low * stride, static_cast<size_t>(high - low + 1u) * stride);
    std::array<uint8_t, kLargestVertex> single{};
    out.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t index = index_of(i);
        if (!block && !fetch(vaddr + index * stride, single.data(), stride)) return false;
        decode_vertex(layout, block ? block + static_cast<size_t>(index - low) * stride : single.data(), out[i]);
    }
    return true;
}

void SoftwareGeBackend::on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr, uint32_t iaddr) {
    ++prims_received_;
    std::vector<GeVertex> verts;
    if (read_vertices(vertex_count, vaddr, iaddr, verts)) draw_vertices(prim_type, verts);
    timing_.on_vertices(regs_, vertex_type_, ge_vertex_size(vertex_type_), vertex_count, vaddr);
}

namespace {

/// Weights of the four control points around one step along a curve.
struct CurveStep {
    uint32_t first = 0; // control point
    std::array<float, 4> weight{};
    std::array<float, 4> slope{};
    float at = 0.0f; // position, counted in patches
};

std::vector<CurveStep> bezier_steps(uint32_t points, uint32_t division) {
    const uint32_t patches = (points - 1u) / 3u;
    std::vector<CurveStep> steps;
    for (uint32_t i = 0; i <= patches * division; ++i) {
        const uint32_t patch = std::min(i / division, patches - 1u);
        const float t = static_cast<float>(i - patch * division) / static_cast<float>(division), n = 1.0f - t;
        steps.push_back({patch * 3u,
                         {n * n * n, 3.0f * t * n * n, 3.0f * t * t * n, t * t * t},
                         {-n * n, n * n - 2.0f * t * n, 2.0f * t * n - t * t, t * t},
                         static_cast<float>(patch) + t});
    }
    return steps;
}

/// Cubic B-spline. Bits 0 and 1 of `type` make the curve reach its first and last control point.
std::vector<CurveStep> spline_steps(uint32_t points, uint32_t division, uint32_t type) {
    const uint32_t patches = points - 3u;
    std::vector<float> knots(points + 4u);
    for (uint32_t i = 0; i < knots.size(); ++i) {
        float knot = static_cast<float>(i) - 3.0f;
        if (type & 1u) knot = std::max(knot, 0.0f);
        if (type & 2u) knot = std::min(knot, static_cast<float>(patches));
        knots[i] = knot;
    }
    std::vector<CurveStep> steps;
    for (uint32_t i = 0; i <= patches * division; ++i) {
        const uint32_t patch = std::min(i / division, patches - 1u);
        const float t = static_cast<float>(patch) + static_cast<float>(i - patch * division) / static_cast<float>(division);
        const uint32_t span = patch + 3u;
        CurveStep step{patch, {1.0f}, {}, t};
        for (uint32_t degree = 1; degree <= 3u; ++degree) {
            std::array<float, 4> next{};
            for (uint32_t k = 0; k < degree; ++k) {
                const float low = knots[span + 1u + k - degree], high = knots[span + 1u + k];
                const float part = step.weight[k] / (high - low);
                next[k] += part * (high - t);
                next[k + 1u] += part * (t - low);
                if (degree == 3u) {
                    step.slope[k] -= part;
                    step.slope[k + 1u] += part;
                }
            }
            step.weight = next;
        }
        steps.push_back(step);
    }
    return steps;
}

} // namespace

void SoftwareGeBackend::on_curve(bool spline, uint32_t data, uint32_t vaddr, uint32_t iaddr) {
    ++prims_received_;
    const uint32_t columns = data & 0xFFu, rows = (data >> 8) & 0xFFu;
    std::vector<GeVertex> points;
    if (columns < 4u || rows < 4u || !read_vertices(columns * rows, vaddr, iaddr, points)) return;
    const uint32_t across = std::max(1u, regs_[0x36] & 0x7Fu), down = std::max(1u, (regs_[0x36] >> 8) & 0x7Fu);
    const auto u_steps = spline ? spline_steps(columns, across, (data >> 16) & 3u) : bezier_steps(columns, across);
    const auto v_steps = spline ? spline_steps(rows, down, (data >> 18) & 3u) : bezier_steps(rows, down);
    const bool has_uv = (vertex_type_ & 3u) != 0u;
    const float facing = (regs_[0x38] & 1u) != 0u ? -1.0f : 1.0f;

    const auto width = static_cast<uint32_t>(u_steps.size()), height = static_cast<uint32_t>(v_steps.size());
    std::vector<GeVertex> grid;
    grid.reserve(static_cast<size_t>(width) * height);
    for (const CurveStep& sv : v_steps) {
        for (const CurveStep& su : u_steps) {
            GeVertex out;
            out.u = out.v = 0.0f;
            out.has_color = points[0].has_color;
            Vec3 along_u{}, along_v{};
            std::array<float, 4> color{};
            for (uint32_t j = 0; j < 4u; ++j) {
                for (uint32_t i = 0; i < 4u; ++i) {
                    const GeVertex& p = points[static_cast<size_t>(sv.first + j) * columns + su.first + i];
                    const Vec3 at{p.x, p.y, p.z};
                    const float k = su.weight[i] * sv.weight[j];
                    out.x += k * p.x;
                    out.y += k * p.y;
                    out.z += k * p.z;
                    out.u += k * p.u;
                    out.v += k * p.v;
                    for (uint32_t c = 0; c < 4u; ++c) color[c] += k * static_cast<float>(channel(p.color, c * 8u));
                    for (uint32_t c = 0; c < 3u; ++c) {
                        along_u[c] += su.slope[i] * sv.weight[j] * at[c];
                        along_v[c] += su.weight[i] * sv.slope[j] * at[c];
                    }
                }
            }
            out.color = pack_rgba(clamp_u8(color[0]), clamp_u8(color[1]), clamp_u8(color[2]), clamp_u8(color[3]));
            if (!has_uv) {
                out.u = su.at;
                out.v = sv.at;
            }
            const Vec3 normal = normalized({along_u[1] * along_v[2] - along_u[2] * along_v[1],
                                            along_u[2] * along_v[0] - along_u[0] * along_v[2],
                                            along_u[0] * along_v[1] - along_u[1] * along_v[0]});
            out.nx = normal[0] * facing;
            out.ny = normal[1] * facing;
            out.nz = normal[2] * facing;
            grid.push_back(out);
        }
    }

    const auto draw_line = [&](uint32_t start, uint32_t count, uint32_t step) {
        std::vector<GeVertex> line;
        for (uint32_t i = 0; i < count; ++i) line.push_back(grid[start + i * step]);
        draw_vertices(2u, line);
    };
    switch (regs_[0x37] & 3u) {
    case 1:
        for (uint32_t y = 0; y < height; ++y) draw_line(y * width, width, 1u);
        for (uint32_t x = 0; x < width; ++x) draw_line(x, height, width);
        break;
    case 2: draw_vertices(0u, grid); break;
    default:
        for (uint32_t y = 0; y + 1u < height; ++y) {
            std::vector<GeVertex> strip;
            for (uint32_t x = 0; x < width; ++x) {
                strip.push_back(grid[static_cast<size_t>(y) * width + x]); // the order decides which side is culled
                strip.push_back(grid[static_cast<size_t>(y + 1u) * width + x]);
            }
            draw_vertices(4u, strip);
        }
        break;
    }
    timing_.on_patches(regs_, spline ? (columns - 3u) * (rows - 3u) : (columns - 1u) / 3u * ((rows - 1u) / 3u));
}

bool SoftwareGeBackend::on_bounding_box(uint32_t vertex_count, uint32_t vaddr, uint32_t iaddr) {
    timing_.on_bounding_box(vertex_type_, ge_vertex_size(vertex_type_), vertex_count, vaddr);
    // The GE works in blocks of 256 vertices after a first, shorter one. Only the last block but
    // one decides, or the only one.
    const uint32_t rest = vertex_count & 0xFFu;
    const uint32_t blocks = (vertex_count + 255u) / 256u;
    if (blocks == 0u) return false;
    const uint32_t first = rest != 0u ? rest : 256u;
    const uint32_t skipped = blocks <= 2u ? 0u : first + (blocks - 3u) * 256u;
    const uint32_t count = blocks <= 2u ? first : 256u;
    if (const uint32_t index_fmt = (vertex_type_ >> 11) & 3u; index_fmt != 0u && iaddr != 0u) {
        iaddr += skipped << (index_fmt - 1u);
    } else {
        vaddr += skipped * ge_vertex_size(vertex_type_);
    }
    const auto uv = last_uv_;
    const auto normal = last_normal_;
    std::vector<GeVertex> verts;
    const bool readable = read_vertices(count, vaddr, iaddr, verts);
    last_uv_ = uv;
    last_normal_ = normal;
    if (!readable || (vertex_type_ & (1u << 23)) != 0u) return true;

    // Edges of the drawing area in the GE's 4096 x 4096 space. Beyond that space nothing is outside.
    const auto coordinate = [this](uint32_t reg, uint32_t shift) { return static_cast<float>((regs_[reg] >> shift) & 0x3FFu); };
    const float left = offset_x_ + std::max(coordinate(0xD4, 0), coordinate(0x15, 0)) - 1.0f;
    const float top = offset_y_ + std::max(coordinate(0xD4, 10), coordinate(0x15, 10)) - 1.0f;
    const float right = offset_x_ + std::min(coordinate(0xD5, 0), coordinate(0x16, 0)) + 1.0f;
    const float bottom = offset_y_ + std::min(coordinate(0xD5, 10), coordinate(0x16, 10)) + 1.0f;
    const bool depth = (regs_[0x1C] & 1u) != 0u;
    uint32_t outside = 0x3Fu;
    combine_matrices();
    for (const GeVertex& in : verts) {
        const ClipVertex v = to_clip(in);
        const float x = v.x * vp_x_scale_ + v.w * vp_x_pos_, y = v.y * vp_y_scale_ + v.w * vp_y_pos_;
        uint32_t sides = 0;
        if (left >= 0.0f && x < left * v.w) sides |= 1u;
        if (right < 4096.0f && x > right * v.w) sides |= 2u;
        if (top >= 0.0f && y < top * v.w) sides |= 4u;
        if (bottom < 4096.0f && y > bottom * v.w) sides |= 8u;
        if (depth && v.z < -v.w) sides |= 16u;
        if (depth && v.z > v.w) sides |= 32u;
        outside &= sides;
    }
    return outside == 0u;
}

void SoftwareGeBackend::draw_vertices(uint32_t prim_type, const std::vector<GeVertex>& verts) {
    begin_draw((vertex_type_ & (1u << 23)) != 0u || !has_3d_transform_);
    std::vector<ClipVertex> clip;
    std::vector<Corner> corners;
    const bool depth_clamp = (regs_[0x1C] & 1u) != 0u;
    if (!through_) {
        clip.reserve(verts.size());
        corners.reserve(verts.size());
        combine_matrices();
        for (const auto& v : verts) {
            const ClipVertex& c = clip.emplace_back(to_clip(v));
            Corner& corner = corners.emplace_back();
            corner.sides = (c.x > c.w ? 1u : 0u) | (c.x < -c.w ? 2u : 0u) | (c.y > c.w ? 4u : 0u) | (c.y < -c.w ? 8u : 0u) |
                           (c.z > c.w ? 16u : 0u) | (c.z < -c.w ? 32u : 0u);
            corner.behind = !(c.z + c.w >= 0.0f);
            corner.screen = to_screen(c);
            corner.in_space = in_drawing_space(corner.screen);
        }
    }
    constexpr float kMinW = 1.0e-5f;
    // The GE drops primitives that lie on one side of the view volume altogether.
    const auto beyond_one_side = [&](std::initializer_list<size_t> of) {
        uint32_t sides = 0x3Fu;
        for (const size_t i : of) sides &= corners[i].sides;
        return sides != 0u && target_bound_;
    };
    const auto visible = [&](std::initializer_list<size_t> of) {
        if (through_) return true;
        if (beyond_one_side(of)) return false;
        for (const size_t i : of) {
            if (!(clip[i].w > kMinW) || !corners[i].in_space) return false;
        }
        return true;
    };
    const auto screen = [&](size_t i) { return through_ ? from_through(verts[i]) : corners[i].screen; };
    // `flip` marks triangles whose strip order reverses their winding.
    const auto triangle = [&](size_t a, size_t b, size_t c, bool flip) {
        if (flip) std::swap(a, b);
        const bool flat = (regs_[0x50] & 1u) == 0u && shade_mode_set();
        const size_t last = flip && c < a ? a : c;
        if (through_) {
            ScreenVertex s[3] = {screen(a), screen(b), screen(c)};
            if (flat) s[0].color = s[1].color = s[2].color = screen(last).color;
            add_triangle(s[0], s[1], s[2], true);
            return;
        }
        if (beyond_one_side({a, b, c})) return;
        // Without depth clamping one corner outside of the depth range is enough to lose the triangle.
        if (!depth_clamp && !visible({a, b, c})) return;
        if (!depth_clamp || (!corners[a].behind && !corners[b].behind && !corners[c].behind)) {
            // Nothing to cut.
            if (!corners[a].in_space || !corners[b].in_space || !corners[c].in_space) return;
            ScreenVertex s[3] = {corners[a].screen, corners[b].screen, corners[c].screen};
            if (flat) s[0].color = s[1].color = s[2].color = corners[last].screen.color;
            add_triangle(s[0], s[1], s[2], true);
            return;
        }
        ClipVertex t[3] = {clip[a], clip[b], clip[c]};
        if (flat) t[0].color = t[1].color = t[2].color = clip[last].color;
        clip_triangle(t, flip);
    };

    const size_t n = verts.size();
    switch (prim_type) {
    case 0: // GU_POINTS
        for (size_t i = 0; i < n; ++i) if (visible({i})) {
            add_point(screen(i));
        }
        break;
    case 1: // GU_LINES
        for (size_t i = 0; i + 1 < n; i += 2) if (visible({i, i + 1})) add_line(screen(i), screen(i + 1));
        break;
    case 2: // GU_LINE_STRIP
        for (size_t i = 0; i + 1 < n; ++i) if (visible({i, i + 1})) add_line(screen(i), screen(i + 1));
        break;
    case 3: // GU_TRIANGLES
        for (size_t i = 0; i + 2 < n; i += 3) triangle(i, i + 1, i + 2, false);
        break;
    case 4: // GU_TRIANGLE_STRIP
        for (size_t i = 0; i + 2 < n; ++i) triangle(i, i + 1, i + 2, (i & 1u) != 0u);
        break;
    case 5: // GU_TRIANGLE_FAN
        for (size_t i = 1; i + 1 < n; ++i) triangle(0, i, i + 1, false);
        break;
    case 6: // GU_SPRITES
        for (size_t i = 0; i + 1 < n; i += 2) if (visible({i, i + 1})) add_sprite(screen(i), screen(i + 1));
        break;
    default:
        break;
    }
    end_draw();
}

/// `flipped` tells that the first two corners changed places.
void SoftwareGeBackend::clip_triangle(const ClipVertex (&in)[3], bool flipped) {
    // The near plane is the only one that the GE cuts triangles at, and only while it clamps
    // depth. Everything else is either drawn as a whole or not at all.
    // The numbers, and where a cut triangle is split in two, were measured by the author of PPSSPP's software
    // renderer (Clipper.cpp, probes 43 to 47 and 136).
    const auto crossing = [](const ClipVertex& inside, const ClipVertex& outside) {
        const float to_inside = ge_float(ge_add(ge_float(inside.z), ge_float(inside.w)));
        const float to_outside = ge_float(ge_add(ge_float(outside.z), ge_float(outside.w)));
        const float t = ge_product(to_inside, ge_reciprocal(ge_float(ge_add(to_inside, -to_outside))));
        const auto mix = [t](float a, float b) {
            a = ge_float(a);
            return ge_float(ge_add(ge_product(t, ge_float(ge_add(ge_float(b), -a))), a));
        };
        ClipVertex r;
        r.x = mix(inside.x, outside.x); r.y = mix(inside.y, outside.y); r.z = mix(inside.z, outside.z); r.w = mix(inside.w, outside.w);
        r.u = mix(inside.u, outside.u); r.v = mix(inside.v, outside.v); r.q = mix(inside.q, outside.q);
        const int32_t part = static_cast<int32_t>(t * 256.0f + 0.5f);
        const auto mix_bytes = [part](float a, float b) {
            const auto byte = [](float v) { return static_cast<int32_t>(clamp_u8(v)); };
            return static_cast<float>((byte(a) * (256 - part) + byte(b) * part) >> 8);
        };
        r.fog = mix_bytes(inside.fog * 256.0f, outside.fog * 256.0f) / 256.0f;
        for (size_t i = 0; i < 4; ++i) r.color[i] = mix_bytes(inside.color[i], outside.color[i]);
        for (size_t i = 0; i < 3; ++i) r.specular[i] = mix_bytes(inside.specular[i], outside.specular[i]);
        return r;
    };
    const auto add = [&](const ClipVertex& a, const ClipVertex& b, const ClipVertex& c) {
        const ScreenVertex s[3] = {to_screen(a), to_screen(b), to_screen(c)};
        if (!in_drawing_space(s[0]) || !in_drawing_space(s[1]) || !in_drawing_space(s[2])) return;
        if (flipped) add_triangle(s[1], s[0], s[2], true);
        else add_triangle(s[0], s[1], s[2], true);
    };
    const std::array<const ClipVertex*, 3> v = {&in[flipped ? 1 : 0], &in[flipped ? 0 : 1], &in[2]}; // as the program gave them
    std::array<bool, 3> outside{};
    for (size_t i = 0; i < 3; ++i) outside[i] = v[i]->z < -v[i]->w;
    const auto count = std::count(outside.begin(), outside.end(), true);
    for (size_t i = 0; i < 3; ++i) {
        const ClipVertex &next = *v[(i + 1) % 3], &before = *v[(i + 2) % 3];
        if (count == 1 && outside[i]) {
            const ClipVertex b = crossing(next, *v[i]);
            add(before, crossing(before, *v[i]), b);
            add(before, b, next);
        } else if (count == 2 && !outside[i]) {
            add(*v[i], crossing(*v[i], next), crossing(*v[i], before));
        }
    }
}

/// The GE has no space to draw in beyond 4096 x 4096 pixels. Depth has to fit as well unless it is clamped.
bool SoftwareGeBackend::in_drawing_space(const ScreenVertex& v) const {
    if (!target_bound_) return true;
    const float x = v.x + offset_x_, y = v.y + offset_y_;
    if (!(x >= 0.0f && x <= 4096.0f && y >= 0.0f && y <= 4096.0f)) return false;
    return (regs_[0x1C] & 1u) != 0u || (v.z >= 0.0f && v.z < 65536.0f);
}

/// Adds the vertex described by registers 0xF0 to 0xF9. Its position is already in the drawing space.
void SoftwareGeBackend::immediate_vertex(uint32_t data) {
    const uint32_t type = (data >> 8) & 7u;
    if (type != 7u) { // 7 goes on with the primitive
        immediate_.clear();
        immediate_type_ = type;
    }
    ScreenVertex v;
    v.x = static_cast<float>(regs_[0xF0] & 0xFFFFu) / 16.0f - offset_x_;
    v.y = static_cast<float>(regs_[0xF1] & 0xFFFFu) / 16.0f - offset_y_;
    v.z = static_cast<float>(regs_[0xF2] & 0xFFFFu);
    v.q = reg_float(0xF5) != 0.0f ? reg_float(0xF5) : 1.0f;
    v.u = reg_float(0xF3);
    v.v = reg_float(0xF4);
    v.fog = static_cast<float>(regs_[0xF8] & 0xFFu) / 256.0f;
    for (uint32_t i = 0; i < 3u; ++i) {
        v.color[i] = static_cast<float>(channel(regs_[0xF6], i * 8u));
        v.specular[i] = static_cast<float>(channel(regs_[0xF9], i * 8u));
    }
    v.color[3] = static_cast<float>(data & 0xFFu);
    immediate_.push_back(v);

    begin_draw(false);
    const size_t n = immediate_.size();
    const auto last = [&](size_t back) -> const ScreenVertex& { return immediate_[n - 1u - back]; };
    switch (immediate_type_) {
    case 0: add_point(v); break;
    case 1: if (n % 2u == 0u) add_line(last(1), last(0)); break;
    case 2: if (n >= 2u) add_line(last(1), last(0)); break;
    case 3: if (n % 3u == 0u) add_triangle(last(2), last(1), last(0), true); break;
    case 4:
        if (n >= 3u && n % 2u != 0u) add_triangle(last(2), last(1), last(0), true);
        else if (n >= 3u) add_triangle(last(1), last(2), last(0), true);
        break;
    case 5: if (n >= 3u) add_triangle(immediate_[0], last(1), last(0), true); break;
    default: if (n % 2u == 0u) add_sprite(last(1), last(0)); break;
    }
    end_draw();
}

void SoftwareGeBackend::on_finish() {
    draw_waiting();
    fingerprints_.clear();
    ++frames_finished_;
    if (texture_files_) texture_dirty_ = true; // a picture may have been read in the meantime
}

void SoftwareGeBackend::clear(uint32_t rgba, float depth) {
    flush();
    std::fill(fb_.begin(), fb_.end(), rgba);
    std::fill(z_buf_.begin(), z_buf_.end(), depth);
}

Target SoftwareGeBackend::find_target() const {
    Target target;
    target.rows = static_cast<int32_t>(height_);
    target.columns = static_cast<int32_t>(width_);
    if (!renders_to_memory()) return target;
    constexpr uint32_t kVram = 0x04000000u;
    const auto surface = [&](uint32_t ptr_reg, uint32_t width_reg, uint32_t bpp, uint32_t& stride) -> uint8_t* {
        const uint32_t offset = regs_[ptr_reg] & 0x1FFFF0u;
        const uint32_t pixels = regs_[width_reg] & 0x7FCu;
        stride = pixels * bpp;
        if (stride == 0u) return nullptr;
        // Only whole rows that fit behind the pointer are drawable.
        target.rows = std::min(target.rows, static_cast<int32_t>((kVramSize - offset) / stride));
        target.columns = std::min(target.columns, static_cast<int32_t>(pixels));
        return host_(kVram + offset, kVramSize - offset);
    };
    target.rows = target.columns = 1024;
    target.format = regs_[0xD2] & 3u;
    target.color = surface(0x9C, 0x9D, target.format == 3u ? 4u : 2u, target.color_stride);
    if (depth_bound_ && (z_test_enabled_ || (regs_[0xD3] & 0x401u) == 0x401u)) {
        target.depth = surface(0x9E, 0x9F, 2u, target.depth_stride);
    }
    if (!target.color) target.rows = 0;
    return target;
}

/// The state for one draw. Shapes that were added before stay valid.
void SoftwareGeBackend::begin_draw(bool through) {
    if (texture_dirty_) decode_texture();
    through_ = through;
    if (!state_changed_ && !states_.empty() && states_.back()->through == through) return;
    const Target target = find_target();
    if (!shapes_.empty()) {
        // Rows of one target only belong to one thread. Rows of another may lie across them.
        const Target& last = states_.back()->target;
        const bool same_depth = !target.depth || !depth_ || (target.depth == depth_ && target.depth_stride == depth_stride_);
        if (target.color != last.color || target.color_stride != last.color_stride || !same_depth) draw_waiting();
    }
    if (target.depth) {
        depth_ = target.depth;
        depth_start_ = regs_[0x9E] & 0x1FFFF0u;
        depth_stride_ = target.depth_stride;
    }
    if (shapes_.empty()) states_.clear();
    auto state = std::make_unique<DrawState>();
    state->regs = regs_;
    state->target = target;
    state->host = &host_;
    state->surface = fb_.data();
    state->surface_depth = z_buf_.data();
    state->surface_width = width_;
    state->scissor_x0 = scissor_x0_;
    state->scissor_y0 = scissor_y0_;
    state->scissor_x1 = std::min(scissor_x1_, region_x1_);
    state->scissor_y1 = std::min(scissor_y1_, region_y1_);
    state->through = through;
    state->blend = blend_enabled_;
    state->z_test = z_test_enabled_;
    state->textured = texture_enabled_ && texture_valid_;
    state->mips = mips_;
    state->mip_count = mip_count_;
    if (const auto& p = proj_mtx_; !through && p[11] == -1.0f && p[3] == 0.0f && p[7] == 0.0f && p[15] == 0.0f) {
        state->eye = {std::fabs(vp_x_scale_ * p[0]), std::fabs(vp_y_scale_ * p[5]), vp_x_pos_ - offset_x_, vp_y_pos_ - offset_y_,
                      vp_z_pos_ - vp_z_scale_ * p[10], vp_z_scale_ * p[14]};
        uint32_t brightest = 0;
        for (uint32_t light = 0; light < 4u && (regs_[0x17] & 1u) != 0u; ++light) {
            const uint32_t color = regs_[0x90u + light * 3u];
            const uint32_t brightness = channel(color, 0) + channel(color, 8) + channel(color, 16);
            if (!(regs_[0x18u + light] & 1u) || ((regs_[0x5Fu + light] >> 8) & 3u) != 0u || brightness <= brightest) continue;
            const Vec3 way = normalized({reg_float(0x63u + light * 3u), reg_float(0x64u + light * 3u), reg_float(0x65u + light * 3u)});
            if (!(dot3(way, way) > 0.5f)) continue;
            brightest = brightness;
            sun_ = way;
            sun_seen_ = frames_finished_;
        }
        // Programs set a light only for the things that need it, which are not always in the picture.
        constexpr uint32_t kRemembered = 120;
        if (sun_ != Vec3{} && frames_finished_ - sun_seen_ <= kRemembered) {
            const auto& m = view_mtx_;
            const Vec3 seen = normalized({m[0] * sun_[0] + m[3] * sun_[1] + m[6] * sun_[2], m[1] * sun_[0] + m[4] * sun_[1] + m[7] * sun_[2],
                                          m[2] * sun_[0] + m[5] * sun_[1] + m[8] * sun_[2]});
            if (dot3(seen, seen) > 0.5f) {
                state->sun = {std::copysign(1.0f, vp_x_scale_ * p[0]) * seen[0], std::copysign(1.0f, vp_y_scale_ * p[5]) * seen[1], -seen[2]};
                state->sun_is_set = brightest != 0u;
            }
        }
    }
    state->prepare();
    states_.push_back(std::move(state));
    state_changed_ = false;
}

void SoftwareGeBackend::end_draw() {
    constexpr size_t kMostShapes = 1u << 14;
    if (!deferred_ || shapes_.size() >= kMostShapes) draw_waiting();
}

void SoftwareGeBackend::add(const Shape& shape) {
    if (waiting_cost_ == 0) rows_ = {shape.y0, shape.y1};
    rows_ = {std::min(rows_[0], shape.y0), std::max(rows_[1], shape.y1)};
    waiting_cost_ += shape.cost();
    timing_.on_shape(shape);
    shapes_.push_back(shape);
}

void SoftwareGeBackend::add_point(const ScreenVertex& a) {
    if (Shape shape; make_point(*states_.back(), a, shape)) add(shape);
}
void SoftwareGeBackend::add_line(const ScreenVertex& a, const ScreenVertex& b) {
    if (Shape shape; make_line(*states_.back(), a, b, shape)) add(shape);
}
void SoftwareGeBackend::add_sprite(const ScreenVertex& a, const ScreenVertex& b) {
    if (Shape shape; make_sprite(*states_.back(), a, b, shape)) add(shape);
}
void SoftwareGeBackend::add_triangle(const ScreenVertex& a, const ScreenVertex& b, const ScreenVertex& c, bool cull) {
    if (Shape shape; make_triangle(*states_.back(), a, b, c, cull, shape)) add(shape);
}

/// Video memory that the waiting shapes may write to.
SoftwareGeBackend::Range SoftwareGeBackend::color_range() const {
    if (shapes_.empty() || !states_.back()->target.color) return {};
    const uint32_t start = states_.back()->regs[0x9C] & 0x1FFFF0u, stride = states_.back()->target.color_stride;
    return {start + static_cast<uint32_t>(rows_[0]) * stride, start + static_cast<uint32_t>(rows_[1] + 1) * stride};
}

SoftwareGeBackend::Range SoftwareGeBackend::depth_range() const {
    if (shapes_.empty() || !depth_) return {};
    const uint32_t start = depth_start_ + static_cast<uint32_t>(rows_[0]) * depth_stride_;
    const uint32_t end = depth_start_ + static_cast<uint32_t>(rows_[1] + 1) * depth_stride_;
    return {start & ~(depth_block_ - 1u), (end + depth_block_ - 1u) & ~(depth_block_ - 1u)};
}

void SoftwareGeBackend::set_threads(uint32_t threads) {
    flush();
    pool_ = std::make_unique<WorkerPool>(std::max(1u, threads));
}

void SoftwareGeBackend::set_drawer(std::unique_ptr<ShapeDrawer> drawer) {
    flush();
    texture_dirty_ = true; // the old one may have it
    drawer_ = std::move(drawer);
}

void SoftwareGeBackend::set_texture_files(std::unique_ptr<TextureFiles> files) {
    flush();
    texture_files_ = std::move(files);
    textures_.clear();
    texture_bytes_ = 0;
    texture_dirty_ = true;
}

bool SoftwareGeBackend::is_waiting() const { return !shapes_.empty() || (drawer_ && drawer_->has_news()); }

void SoftwareGeBackend::flush() {
    draw_waiting();
    if (!drawer_) return;
    read_back(0, kVramSize);
    drawer_->memory_changed(); // from here on programs write without telling
}

void SoftwareGeBackend::read_back(uint32_t start, uint32_t end) {
    if (!drawer_ || !drawer_->has_news()) return;
    if (uint8_t* vram = host_ ? host_(0x04000000u, kVramSize) : nullptr) drawer_->read_back(start, end, vram);
}

ShapeDrawer* SoftwareGeBackend::finished_drawer(uint32_t& scale, bool smooth, const uint8_t*& vram) {
    uint8_t* memory = drawer_ && host_ ? host_(0x04000000u, kVramSize) : nullptr;
    if (!memory) return nullptr;
    draw_waiting();
    vram = memory;
    scale = drawer_->set_quality(scale, smooth, memory);
    return scale != 0u ? drawer_.get() : nullptr;
}

/// False when the CPU has to draw.
bool SoftwareGeBackend::draw_on_card() {
    if (!drawer_ || !host_ || !states_.back()->target.color) return false;
    const uint8_t* vram = host_(0x04000000u, kVramSize);
    if (!vram || !drawer_->draw(shapes_.data(), shapes_.size(), depth_width_, vram)) return false;
    pixels_written_ += static_cast<uint32_t>(waiting_cost_);
    return true;
}

/// Draws all waiting shapes. The picture is cut into groups of rows, and each group is drawn by one
/// thread in the order of the shapes, so the result does not depend on the number of threads.
void SoftwareGeBackend::draw_waiting() {
    if (!shapes_.empty()) {
        constexpr uint64_t kWorthSharing = 6000; // pixels
        const Range color = color_range(), depth = depth_range();
        const bool overlap = color.start < depth.end && depth.start < color.end;
        if (overlap || !draw_on_card()) {
            read_back(0, kVramSize);
            if (drawer_) drawer_->read_textures();
            if (overlap || waiting_cost_ < kWorthSharing) {
                PixelWriter writer;
                for (const Shape& shape : shapes_) writer.draw(shape, shape.y0, shape.y1);
                pixels_written_ += writer.written();
            } else {
                draw_in_groups();
            }
            if (drawer_) drawer_->memory_changed();
        }
    }
    shapes_.clear();
    states_.clear();
    waiting_cost_ = 0;
    depth_ = nullptr;
    state_changed_ = true;
}

void SoftwareGeBackend::draw_in_groups() {
    constexpr int32_t kRows = 8;
    if (!pool_) {
        // Half of the processors, so that the program and sound have room.
        pool_ = std::make_unique<WorkerPool>(std::clamp(std::thread::hardware_concurrency() / 2u, 1u, 8u));
    }
    const int32_t first = rows_[0] / kRows, last = rows_[1] / kRows;
    groups_.resize(std::max(groups_.size(), static_cast<size_t>(last - first + 1)));
    for (uint32_t i = 0; i < shapes_.size(); ++i) {
        for (int32_t g = shapes_[i].y0 / kRows; g <= shapes_[i].y1 / kRows; ++g) {
            groups_[static_cast<size_t>(g - first)].push_back(i);
        }
    }
    std::atomic<uint32_t> written{0};
    pool_->run(static_cast<uint32_t>(last - first + 1), [&](uint32_t g) {
        PixelWriter writer;
        const int32_t top = (first + static_cast<int32_t>(g)) * kRows;
        for (const uint32_t i : groups_[g]) writer.draw(shapes_[i], top, top + kRows - 1);
        groups_[g].clear();
        written += writer.written();
    });
    pixels_written_ += written;
}

void SoftwareGeBackend::set_pixel(int32_t x, int32_t y, uint32_t rgba) {
    const bool z_test = z_test_enabled_;
    set_z_test_enabled(false);
    set_pixel_depth(x, y, 0.0f, rgba);
    set_z_test_enabled(z_test);
}

void SoftwareGeBackend::set_pixel_depth(int32_t x, int32_t y, float z, uint32_t rgba) {
    flush();
    begin_draw(through_);
    PixelWriter writer;
    writer.write_pixel(*states_.back(), x, y, z, rgba);
    pixels_written_ += writer.written();
}

uint32_t SoftwareGeBackend::get_pixel(int32_t x, int32_t y) const {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ || static_cast<uint32_t>(y) >= height_) return 0;
    return fb_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)];
}

void SoftwareGeBackend::fill_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba) {
    const bool z_test = z_test_enabled_, blend = blend_enabled_;
    set_z_test_enabled(false);
    set_blend_enabled(false);
    flush();
    begin_draw(through_);
    const DrawState& state = *states_.back();
    PixelWriter writer;
    for (int32_t y = std::max(0, std::min(y0, y1)); y < std::min(state.target.rows, std::max(y0, y1)); ++y) {
        for (int32_t x = std::max(0, std::min(x0, x1)); x < std::min(state.target.columns, std::max(x0, x1)); ++x) {
            writer.write_pixel(state, x, y, 0.0f, rgba);
        }
    }
    pixels_written_ += writer.written();
    set_z_test_enabled(z_test);
    set_blend_enabled(blend);
}

void SoftwareGeBackend::draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba) {
    ScreenVertex a, b;
    a.x = static_cast<float>(x0); a.y = static_cast<float>(y0);
    b.x = static_cast<float>(x1); b.y = static_cast<float>(y1);
    for (uint32_t i = 0; i < 4u; ++i) a.color[i] = b.color[i] = static_cast<float>(channel(rgba, i * 8u));
    begin_draw(through_);
    add_line(a, b);
    end_draw();
}

void SoftwareGeBackend::draw_triangle(const GeVertex& v0, const GeVertex& v1, const GeVertex& v2) {
    begin_draw(true);
    add_triangle(from_through(v0), from_through(v1), from_through(v2), false);
    end_draw();
}

bool SoftwareGeBackend::save_ppm(const std::string& path) const {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs << "P6\n" << width_ << " " << height_ << "\n255\n";
    for (uint32_t px : fb_) {
        const char rgb[3] = {
            static_cast<char>((px >> 0) & 0xFFu),
            static_cast<char>((px >> 8) & 0xFFu),
            static_cast<char>((px >> 16) & 0xFFu),
        };
        ofs.write(rgb, 3);
    }
    return ofs.good();
}

} // namespace anypsp::gpu
