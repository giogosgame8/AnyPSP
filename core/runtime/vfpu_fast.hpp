#pragma once

// The vector instructions that games use most, for recompiled code. Everything about an instruction
// is known while the program is compiled, so what remains are loads, the arithmetic and stores.
// The results are the same as those of vfpu::execute(), which does all the other instructions, and
// these ones after a prefix.
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/vfpu.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>

#if (defined(_M_X64) || defined(__SSE2__)) && !defined(ANYPSP_VFPU_PLAIN)
#define ANYPSP_VFPU_SSE 1
#include <emmintrin.h>
#endif

namespace anypsp::vfpu {

/// The dot product of the hardware when an input is infinite or no number.
float dot_special(const float* a, const float* b);

namespace fast {

constexpr uint32_t kSignBit = 0x80000000u, kExponent = 0x7F800000u, kNanBits = 0x7F800001u;

/// The elements of an operand in CpuContext::vf.
struct Elements {
    std::array<uint32_t, 4> at{};
    uint32_t count = 0;
    constexpr bool in_a_row() const {
        for (uint32_t i = 1; i < count; ++i) {
            if (at[i] != at[0] + i) return false;
        }
        return true;
    }
};
constexpr Elements vector_elements(uint32_t reg, uint32_t n) {
    Elements e;
    e.count = n;
    for (uint32_t i = 0; i < n; ++i) e.at[i] = vector_index(reg, n, i);
    return e;
}
constexpr Elements matrix_elements(uint32_t reg, uint32_t n, uint32_t v) {
    Elements e;
    e.count = n;
    for (uint32_t i = 0; i < n; ++i) e.at[i] = matrix_index(reg, n, v, i);
    return e;
}

/// The dot product as a PSP works it out, measured by the people of PPSSPP (Core/MIPS/MIPSVFPUUtils.cpp, GPL 2 or later): products
/// keep two bits more than a float, and the lowest stands for everything below it. They are cut to the steps of the one with
/// the largest sum of exponents and added. The sum loses the two bits, and only then it is rounded.
/// `exponent`: that largest sum, as both are in the bits of a float.
inline float finish_dot(int32_t sum, int32_t exponent) {
    const uint32_t sign = sum < 0 ? kSignBit : 0u;
    uint32_t mantissa = (sum < 0 ? 0u - static_cast<uint32_t>(sum) : static_cast<uint32_t>(sum)) >> 2;
    if (mantissa == 0u) return std::bit_cast<float>(sign);
    const int extra = 8 - std::countl_zero(mantissa); // bits beyond the 24 of a float
    if (extra > 0) mantissa = (mantissa + (1u << (extra - 1)) - 1u + ((mantissa >> extra) & 1u)) >> extra;
    else mantissa <<= -extra;
    const int32_t bits = (exponent - 128 + extra) * (1 << 23) + static_cast<int32_t>(mantissa);
    if (exponent - 127 + extra >= 255 || bits >= static_cast<int32_t>(kExponent)) return std::bit_cast<float>(sign | kExponent);
    return std::bit_cast<float>(bits < (1 << 23) ? sign : sign | static_cast<uint32_t>(bits));
}

/// `rounded` unless the exact value is below the smallest normal number. Then it is zero, even where rounding reaches that number.
inline float above_zero(float rounded, double exact) {
    constexpr double kLimit = static_cast<double>(FLT_MIN) - 0.25 * static_cast<double>(FLT_TRUE_MIN);
    return std::fabs(exact) < kLimit ? std::bit_cast<float>(std::bit_cast<uint32_t>(rounded) & kSignBit) : rounded;
}

#ifdef ANYPSP_VFPU_SSE

using Vector = __m128;

template <Elements E> Vector load(const float* vf) {
    if constexpr (E.count == 4 && E.in_a_row()) return _mm_loadu_ps(vf + E.at[0]);
    if constexpr (E.count == 1) return _mm_load_ss(vf + E.at[0]);
    const __m128 low = _mm_unpacklo_ps(_mm_load_ss(vf + E.at[0]), _mm_load_ss(vf + E.at[1]));
    if constexpr (E.count == 2) return low;
    const __m128 z = _mm_load_ss(vf + E.at[2]);
    if constexpr (E.count == 3) return _mm_movelh_ps(low, z);
    return _mm_movelh_ps(low, _mm_unpacklo_ps(z, _mm_load_ss(vf + E.at[3])));
}
template <Elements E> void store(float* vf, Vector v) {
    if constexpr (E.count == 4 && E.in_a_row()) {
        _mm_storeu_ps(vf + E.at[0], v);
        return;
    }
    _mm_store_ss(vf + E.at[0], v);
    if constexpr (E.count > 1) _mm_store_ss(vf + E.at[1], _mm_shuffle_ps(v, v, 0x55));
    if constexpr (E.count > 2) _mm_store_ss(vf + E.at[2], _mm_movehl_ps(v, v));
    if constexpr (E.count > 3) _mm_store_ss(vf + E.at[3], _mm_shuffle_ps(v, v, 0xFF));
}
inline Vector bits(uint32_t v) { return _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(v))); }
inline Vector splat(float v) { return _mm_set1_ps(v); }

/// Numbers too small for a normal float count as zero.
inline Vector flush(Vector v) {
    const __m128 exponent = _mm_and_ps(v, bits(kExponent));
    const __m128 small = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_castps_si128(exponent), _mm_setzero_si128()));
    return _mm_andnot_ps(_mm_andnot_ps(bits(kSignBit), small), v);
}
inline Vector choose(Vector mask, Vector yes, Vector no) {
    return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no));
}
inline Vector add(Vector a, Vector b) {
    const __m128 sum = _mm_add_ps(flush(a), flush(b));
    return choose(_mm_cmpunord_ps(sum, sum), bits(kNanBits), flush(sum));
}
inline Vector flip(Vector a, uint32_t mask) { return _mm_xor_ps(a, bits(mask)); }
inline Vector keep(Vector a, uint32_t mask) { return _mm_and_ps(a, bits(mask)); }

/// For products that became the smallest normal number. Some were below it, and those are zero on a PSP.
inline Vector mul_small(Vector a, Vector b, Vector product) {
    alignas(16) float p[4], x[4], y[4];
    _mm_store_ps(p, choose(_mm_cmpunord_ps(product, product), _mm_or_ps(bits(kNanBits), keep(_mm_xor_ps(a, b), kSignBit)), flush(product)));
    _mm_store_ps(x, flush(a));
    _mm_store_ps(y, flush(b));
    for (size_t i = 0; i < 4; ++i) p[i] = above_zero(p[i], static_cast<double>(x[i]) * static_cast<double>(y[i]));
    return _mm_load_ps(p);
}
inline Vector mul(Vector a, Vector b) {
    const __m128 product = _mm_mul_ps(flush(a), flush(b));
    const __m128 nan = _mm_or_ps(bits(kNanBits), _mm_and_ps(_mm_xor_ps(a, b), bits(kSignBit)));
    const __m128i smallest = _mm_cmpeq_epi32(_mm_castps_si128(keep(product, ~kSignBit)), _mm_set1_epi32(1 << 23));
    if (_mm_movemask_epi8(smallest) != 0) [[unlikely]] return mul_small(a, b, product);
    return choose(_mm_cmpunord_ps(product, product), nan, flush(product));
}

/// Element `I` becomes one.
template <uint32_t I> Vector with_one(Vector a) {
    const __m128 mask = _mm_castsi128_ps(_mm_set_epi32(I == 3 ? -1 : 0, I == 2 ? -1 : 0, I == 1 ? -1 : 0, I == 0 ? -1 : 0));
    return choose(mask, splat(1.0f), a);
}
inline Vector pair(float x, float y) { return _mm_unpacklo_ps(_mm_set_ss(x), _mm_set_ss(y)); }

inline float dot(Vector a, Vector b) {
    const __m128i x = _mm_castps_si128(a), y = _mm_castps_si128(b), low = _mm_set1_epi32(0xFF), fraction = _mm_set1_epi32(0x7FFFFF);
    const __m128i x_exponent = _mm_and_si128(_mm_srli_epi32(x, 23), low), y_exponent = _mm_and_si128(_mm_srli_epi32(y, 23), low);
    if (_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epi16(x_exponent, y_exponent), low)) != 0) [[unlikely]] {
        alignas(16) float p[4], q[4];
        _mm_store_ps(p, a);
        _mm_store_ps(q, b);
        return dot_special(p, q);
    }
    const __m128i none = _mm_setzero_si128();
    const __m128i zero = _mm_or_si128(_mm_cmpeq_epi32(x_exponent, none), _mm_cmpeq_epi32(y_exponent, none));
    const __m128i exponents = _mm_andnot_si128(zero, _mm_add_epi32(x_exponent, y_exponent));
    const __m128i one = _mm_set1_epi32(1 << 23), x_part = _mm_or_si128(_mm_and_si128(x, fraction), one), y_part = _mm_or_si128(_mm_and_si128(y, fraction), one);
    const __m128i lost = _mm_set1_epi64x((1 << 21) - 1);
    const auto shorten = [&](__m128i product) {
        return _mm_or_si128(_mm_srli_epi64(product, 21), _mm_srli_epi64(_mm_add_epi64(_mm_and_si128(product, lost), lost), 21));
    };
    // Shifting each one to the right by its own distance is a multiplication here: by 2^(31 - distance), without the lowest 31 bits.
    __m128i most = _mm_max_epi16(exponents, _mm_shuffle_epi32(exponents, 0x4E));
    most = _mm_max_epi16(most, _mm_shuffle_epi32(most, 0xB1));
    const __m128i power = _mm_max_epi16(_mm_add_epi32(_mm_sub_epi32(exponents, most), _mm_set1_epi32(127 + 31)), none);
    const __m128i factor = _mm_andnot_si128(zero, _mm_cvttps_epi32(_mm_castsi128_ps(_mm_slli_epi32(power, 23))));
    const auto align = [&](__m128i product, __m128i by) { return _mm_srli_epi64(_mm_mul_epu32(shorten(product), by), 31); };
    const __m128i even = align(_mm_mul_epu32(x_part, y_part), factor);
    const __m128i odd = align(_mm_mul_epu32(_mm_srli_epi64(x_part, 32), _mm_srli_epi64(y_part, 32)), _mm_srli_epi64(factor, 32));
    const __m128i sign = _mm_srai_epi32(_mm_xor_si128(x, y), 31);
    __m128i sum = _mm_sub_epi32(_mm_xor_si128(_mm_or_si128(even, _mm_slli_epi64(odd, 32)), sign), sign);
    sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0x4E));
    sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0xB1));
    return finish_dot(_mm_cvtsi128_si32(sum), _mm_cvtsi128_si32(most));
}

#else

using Vector = std::array<float, 4>;

template <typename F> Vector map(const Vector& a, const Vector& b, F op) {
    Vector out;
    for (size_t i = 0; i < 4; ++i) {
        out[i] = std::bit_cast<float>(op(std::bit_cast<uint32_t>(a[i]), std::bit_cast<uint32_t>(b[i])));
    }
    return out;
}
template <Elements E> Vector load(const float* vf) {
    Vector v{};
    for (uint32_t i = 0; i < E.count; ++i) v[i] = vf[E.at[i]];
    return v;
}
template <Elements E> void store(float* vf, const Vector& v) {
    for (uint32_t i = 0; i < E.count; ++i) vf[E.at[i]] = v[i];
}
inline Vector splat(float v) { return {v, v, v, v}; }
inline uint32_t flush(uint32_t v) { return (v & kExponent) == 0u ? v & kSignBit : v; }
inline float number(uint32_t v) { return std::bit_cast<float>(flush(v)); }
inline Vector add(const Vector& a, const Vector& b) {
    return map(a, b, [](uint32_t x, uint32_t y) {
        const float sum = number(x) + number(y);
        return sum != sum ? kNanBits : flush(std::bit_cast<uint32_t>(sum));
    });
}
inline Vector mul(const Vector& a, const Vector& b) {
    return map(a, b, [](uint32_t x, uint32_t y) {
        const float product = number(x) * number(y);
        if (product != product) return kNanBits | ((x ^ y) & kSignBit);
        return flush(std::bit_cast<uint32_t>(above_zero(product, static_cast<double>(number(x)) * static_cast<double>(number(y)))));
    });
}
inline Vector flip(const Vector& a, uint32_t mask) {
    return map(a, a, [mask](uint32_t x, uint32_t) { return x ^ mask; });
}
inline Vector keep(const Vector& a, uint32_t mask) {
    return map(a, a, [mask](uint32_t x, uint32_t) { return x & mask; });
}
template <uint32_t I> Vector with_one(Vector a) {
    a[I] = 1.0f;
    return a;
}
inline Vector pair(float x, float y) { return {x, y, 0.0f, 0.0f}; }
inline float dot(const Vector& a, const Vector& b) {
    std::array<int32_t, 4> product{}, sign{}, exponent{};
    for (size_t i = 0; i < 4; ++i) {
        const uint32_t x = std::bit_cast<uint32_t>(a[i]), y = std::bit_cast<uint32_t>(b[i]), ex = (x >> 23) & 0xFFu, ey = (y >> 23) & 0xFFu;
        if (ex == 0xFFu || ey == 0xFFu) return dot_special(a.data(), b.data());
        sign[i] = ((x ^ y) & kSignBit) ? -1 : 0;
        if (ex == 0u || ey == 0u) continue;
        const uint64_t whole = uint64_t{(x & 0x7FFFFFu) | 0x800000u} * ((y & 0x7FFFFFu) | 0x800000u);
        product[i] = static_cast<int32_t>((whole >> 21) | ((whole & 0x1FFFFFu) != 0u ? 1u : 0u));
        exponent[i] = static_cast<int32_t>(ex + ey);
    }
    const int32_t most = *std::max_element(exponent.begin(), exponent.end());
    int32_t sum = 0;
    for (size_t i = 0; i < 4; ++i) sum += ((product[i] >> std::min(most - exponent[i], 31)) ^ sign[i]) - sign[i];
    return finish_dot(sum, most);
}

#endif

inline bool no_prefix(const CpuContext* ctx) {
    const VfpuControl& c = ctx->vfpu;
    return ((c.pfxs ^ VfpuControl::kDefaultSwizzle) | (c.pfxt ^ VfpuControl::kDefaultSwizzle) | c.pfxd) == 0u;
}

/// The parts of an instruction.
template <uint32_t Raw> struct Fields {
    static constexpr uint32_t group = Raw >> 26, op = (Raw >> 23) & 7u, misc = (Raw >> 16) & 0x3FFu;
    static constexpr uint32_t n = 1u + ((Raw >> 7) & 1u) + ((Raw >> 14) & 2u);
    static constexpr uint32_t vd = Raw & 0x7Fu, vs = (Raw >> 8) & 0x7Fu, vt = (Raw >> 16) & 0x7Fu;
};

/// Whether vector_operation() knows an instruction.
constexpr bool is_vector_operation(uint32_t raw) {
    const uint32_t group = raw >> 26, op = (raw >> 23) & 7u, misc = (raw >> 16) & 0x3FFu;
    const uint32_t n = 1u + ((raw >> 7) & 1u) + ((raw >> 14) & 2u);
    switch (group) {
    case 0x18u: return op <= 1u;                               // vadd, vsub
    case 0x19u: return op <= 2u || (op == 4u && n > 1u);       // vmul, vdot, vscl, vhdp
    case 0x34u: return misc <= 2u || misc == 6u || misc == 7u; // vmov, vabs, vneg, vzero, vone
    case 0x3Cu:
        switch (op) {
        case 0u:
        case 4u: return n > 1u; // vmmul, vmscl
        case 5u: return n == 3u; // vcrsp
        case 7u: return ((raw >> 16) & 0x7Fu) == 0u && ((raw >> 21) & 3u) == 0u && n > 1u; // vmmov
        default: return op <= 3u; // vtfm, vhtfm
        }
    default: return false;
    }
}

template <uint32_t D, uint32_t N> void store_matrix(float* vf, const std::array<std::array<float, 4>, 4>& m) {
    for (uint32_t v = 0; v < N; ++v) {
        for (uint32_t i = 0; i < N; ++i) vf[matrix_index(D, N, v, i)] = m[v][i];
    }
}

template <uint32_t D, uint32_t S, uint32_t T, uint32_t N> void multiply_matrices(float* vf) {
    std::array<Vector, 4> a, b;
    a[0] = load<matrix_elements(S, N, 0)>(vf);
    b[0] = load<matrix_elements(T, N, 0)>(vf);
    a[1] = load<matrix_elements(S, N, 1)>(vf);
    b[1] = load<matrix_elements(T, N, 1)>(vf);
    if constexpr (N > 2) a[2] = load<matrix_elements(S, N, 2)>(vf), b[2] = load<matrix_elements(T, N, 2)>(vf);
    if constexpr (N > 3) a[3] = load<matrix_elements(S, N, 3)>(vf), b[3] = load<matrix_elements(T, N, 3)>(vf);
    std::array<std::array<float, 4>, 4> out;
    for (uint32_t v = 0; v < N; ++v) {
        for (uint32_t i = 0; i < N; ++i) out[v][i] = dot(a[i], b[v]);
    }
    store_matrix<D, N>(vf, out);
}

/// Multiplies a matrix with a vector of `N` elements. If one is missing, the last counts as 1.
template <uint32_t D, uint32_t S, uint32_t T, uint32_t Dim, uint32_t N> void transform(float* vf) {
    constexpr Elements from = [] {
        Elements e = vector_elements(T, Dim);
        e.count = N < Dim ? N : Dim;
        return e;
    }();
    Vector vector = load<from>(vf);
    if constexpr (N < Dim) vector = with_one<Dim - 1u>(vector);
    std::array<float, 4> out;
    out[0] = dot(load<matrix_elements(S, Dim, 0)>(vf), vector);
    out[1] = dot(load<matrix_elements(S, Dim, 1)>(vf), vector);
    if constexpr (Dim > 2) out[2] = dot(load<matrix_elements(S, Dim, 2)>(vf), vector);
    if constexpr (Dim > 3) out[3] = dot(load<matrix_elements(S, Dim, 3)>(vf), vector);
    for (uint32_t i = 0; i < Dim; ++i) vf[vector_index(D, Dim, i)] = out[i];
}

/// Copies a matrix, or multiplies all of it with a number.
template <uint32_t D, uint32_t S, uint32_t Factor, uint32_t N, bool Scale> void scale_matrix(float* vf) {
    const Vector factor = splat(vf[Factor]);
    const auto value = [&](Vector v) { return Scale ? mul(v, factor) : v; };
    const Vector a = value(load<matrix_elements(S, N, 0)>(vf)), b = value(load<matrix_elements(S, N, 1)>(vf));
    Vector c = a, e = a;
    if constexpr (N > 2) c = value(load<matrix_elements(S, N, 2)>(vf));
    if constexpr (N > 3) e = value(load<matrix_elements(S, N, 3)>(vf));
    store<matrix_elements(D, N, 0)>(vf, a);
    store<matrix_elements(D, N, 1)>(vf, b);
    if constexpr (N > 2) store<matrix_elements(D, N, 2)>(vf, c);
    if constexpr (N > 3) store<matrix_elements(D, N, 3)>(vf, e);
}

template <uint32_t Raw> void vector_operation(float* vf) {
    using F = Fields<Raw>;
    constexpr uint32_t n = F::n;
    constexpr Elements d = vector_elements(F::vd, n), s = vector_elements(F::vs, n), t = vector_elements(F::vt, n);
    constexpr uint32_t single_d = single_index(F::vd), single_t = single_index(F::vt);
    if constexpr (F::group == 0x18u) {
        const Vector b = load<t>(vf);
        store<d>(vf, add(load<s>(vf), F::op == 1u ? flip(b, kSignBit) : b));
    } else if constexpr (F::group == 0x19u) {
        if constexpr (F::op == 0u) store<d>(vf, mul(load<s>(vf), load<t>(vf)));
        else if constexpr (F::op == 1u) vf[single_d] = dot(load<s>(vf), load<t>(vf));
        else if constexpr (F::op == 2u) store<d>(vf, mul(load<s>(vf), splat(vf[single_t])));
        else vf[single_d] = dot(with_one<n - 1u>(load<s>(vf)), load<t>(vf));
    } else if constexpr (F::group == 0x34u) {
        if constexpr (F::misc == 0u) store<d>(vf, load<s>(vf));
        else if constexpr (F::misc == 1u) store<d>(vf, keep(load<s>(vf), ~kSignBit));
        else if constexpr (F::misc == 2u) store<d>(vf, flip(load<s>(vf), kSignBit));
        else store<d>(vf, splat(F::misc == 6u ? 0.0f : 1.0f));
    } else if constexpr (F::op == 0u) {
        multiply_matrices<F::vd, F::vs, F::vt, n>(vf);
    } else if constexpr (F::op <= 3u) {
        transform<F::vd, F::vs, F::vt, F::op + 1u, n>(vf);
    } else if constexpr (F::op == 5u) {
        // Every element reads the registers again, which matters when the result is one of them.
        const auto element = [&](uint32_t to, uint32_t a, uint32_t b) {
            vf[d.at[to]] = dot(pair(vf[s.at[a]], -vf[s.at[b]]), pair(vf[t.at[b]], vf[t.at[a]]));
        };
        element(2, 0, 1);
        element(1, 2, 0);
        element(0, 1, 2);
    } else {
        scale_matrix<F::vd, F::vs, single_t, n, F::op == 4u>(vf);
    }
}

} // namespace fast

/// Executes one vector instruction of a recompiled program, like execute().
template <uint32_t Raw> inline void run(CpuContext* ctx) {
    constexpr uint32_t group = Raw >> 26, gpr = (Raw >> 16) & 31u, move = (Raw >> 21) & 31u;
    constexpr uint32_t single = single_index(gpr | ((Raw & 3u) << 5));
    constexpr fast::Elements quad = fast::vector_elements(gpr | ((Raw & 1u) << 5), 4u);
    float* const vf = ctx->vf.data();
    [[maybe_unused]] const uint32_t address =
        ctx->r[move] + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(Raw & 0xFFFCu)));
    if constexpr (group == 0x32u) { // lv.s
        vf[single] = std::bit_cast<float>(ctx->mem->read_u32(address));
    } else if constexpr (group == 0x3Au) { // sv.s
        ctx->mem->write_u32(address, std::bit_cast<uint32_t>(vf[single]));
    } else if constexpr (group == 0x36u) { // lv.q
        if (const uint8_t* p = ctx->mem->main_memory(address & ~15u, 16u)) [[likely]] {
            std::array<float, 4> v;
            std::memcpy(v.data(), p, 16);
            fast::store<quad>(vf, fast::load<fast::vector_elements(0, 4)>(v.data()));
        } else {
            execute(ctx, Raw);
        }
    } else if constexpr (group == 0x3Eu) { // sv.q
        if (uint8_t* p = ctx->mem->main_memory(address & ~15u, 16u)) [[likely]] {
            std::array<float, 4> v;
            fast::store<fast::vector_elements(0, 4)>(v.data(), fast::load<quad>(vf));
            std::memcpy(p, v.data(), 16);
        } else {
            execute(ctx, Raw);
        }
    } else if constexpr (group == 0x12u && move == 3u && (Raw & 0x80u) == 0u) { // mfv
        if constexpr (gpr != 0u) ctx->r[gpr] = std::bit_cast<uint32_t>(vf[single_index(Raw & 0x7Fu)]);
    } else if constexpr (group == 0x12u && move == 7u && (Raw & 0x80u) == 0u) { // mtv
        vf[single_index(Raw & 0x7Fu)] = std::bit_cast<float>(ctx->r[gpr]);
    } else if constexpr (group == 0x37u && ((Raw >> 24) & 3u) == 0u) {
        ctx->vfpu.pfxs = Raw & 0xFFFFFu;
    } else if constexpr (group == 0x37u && ((Raw >> 24) & 3u) == 1u) {
        ctx->vfpu.pfxt = Raw & 0xFFFFFu;
    } else if constexpr (group == 0x37u && ((Raw >> 24) & 3u) == 2u) {
        ctx->vfpu.pfxd = Raw & 0xFFFu;
    } else if constexpr (fast::is_vector_operation(Raw)) {
        if (fast::no_prefix(ctx)) [[likely]] fast::vector_operation<Raw>(vf);
        else execute(ctx, Raw);
    } else {
        execute(ctx, Raw);
    }
}

} // namespace anypsp::vfpu
