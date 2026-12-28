#pragma once

#include "runtime/cpu_context.hpp"

#include <bit>
#include <cmath>
#include <cstdint>

namespace anypsp {

constexpr uint32_t FPU_CONDITION_BIT = 0x00800000u; // FCR31.C, tested by bc1f/bc1t
constexpr uint32_t FPU_FLUSH_BIT = 0x01000000u;     // FCR31.FS
constexpr uint32_t FPU_WRITABLE_BITS = 0x0183FFFFu;
constexpr uint32_t FPU_REVISION = 0x00003351u;      // FCR0
constexpr uint32_t FPU_NAN = 0x7FC00000u;           // result of invalid operations

/// Bits that need the exact implementation: a rounding mode other than nearest, or FS.
constexpr uint32_t FPU_SPECIAL_MODE = FPU_FLUSH_BIT | 3u;

enum class FpuOp : uint8_t { Add, Sub, Mul, Div, Sqrt, CvtSW };

/// Exact versions, which honour the rounding mode and FS and record the cause and
/// sticky flag bits in FCR31. Recompiled code uses them in functions that read FCR31.
float fpu_exact(CpuContext* ctx, FpuOp op, float a, float b = 0.0f);

/// A NaN operand is passed on with its quiet bit set. Otherwise the operation itself was
/// invalid.
inline float fpu_nan(float a, float b = 0.0f) {
    const uint32_t bits = a != a ? std::bit_cast<uint32_t>(a) | 0x00400000u
                          : b != b ? std::bit_cast<uint32_t>(b) | 0x00400000u : FPU_NAN;
    return std::bit_cast<float>(bits);
}

inline float fpu_result(float value, float a, float b = 0.0f) {
    return value == value ? value : fpu_nan(a, b);
}

inline bool fpu_default_mode(const CpuContext* ctx) {
    return (ctx->fcr31 & FPU_SPECIAL_MODE) == 0u;
}

inline float fpu_add(CpuContext* ctx, float a, float b) {
    return fpu_default_mode(ctx) ? fpu_result(a + b, a, b) : fpu_exact(ctx, FpuOp::Add, a, b);
}
inline float fpu_sub(CpuContext* ctx, float a, float b) {
    return fpu_default_mode(ctx) ? fpu_result(a - b, a, b) : fpu_exact(ctx, FpuOp::Sub, a, b);
}
inline float fpu_mul(CpuContext* ctx, float a, float b) {
    return fpu_default_mode(ctx) ? fpu_result(a * b, a, b) : fpu_exact(ctx, FpuOp::Mul, a, b);
}
inline float fpu_div(CpuContext* ctx, float a, float b) {
    return fpu_default_mode(ctx) ? fpu_result(a / b, a, b) : fpu_exact(ctx, FpuOp::Div, a, b);
}
inline float fpu_sqrt(CpuContext* ctx, float a) {
    return fpu_default_mode(ctx) ? fpu_result(std::sqrt(a), a) : fpu_exact(ctx, FpuOp::Sqrt, a);
}

/// cvt.s.w: the source register holds the bits of an integer.
inline float fpu_cvt_s(CpuContext* ctx, float bits) {
    return fpu_default_mode(ctx) ? static_cast<float>(std::bit_cast<int32_t>(bits))
                                 : fpu_exact(ctx, FpuOp::CvtSW, bits);
}

inline float fpu_abs(float a) {
    return std::bit_cast<float>(std::bit_cast<uint32_t>(a) & 0x7FFFFFFFu);
}
inline float fpu_neg(float a) {
    return std::bit_cast<float>(std::bit_cast<uint32_t>(a) ^ 0x80000000u);
}

inline void set_fpu_condition(CpuContext* ctx, bool value) {
    if (value) ctx->fcr31 |= FPU_CONDITION_BIT;
    else ctx->fcr31 &= ~FPU_CONDITION_BIT;
}

/// c.cond.s: bit 0 of the condition accepts unordered operands, bit 1 equal ones and
/// bit 2 a smaller first operand. Bit 3 only selects signalling.
inline bool fpu_compare(uint32_t condition, float a, float b) {
    if (a != a || b != b) return (condition & 1u) != 0u;
    return ((condition & 2u) != 0u && a == b) || ((condition & 4u) != 0u && a < b);
}

/// Reads of the control registers. Only FCR0 and FCR31 hold anything.
inline uint32_t fpu_read_control(const CpuContext* ctx, uint32_t reg) {
    if (reg == 31u) return ctx->fcr31;
    return reg == 0u ? FPU_REVISION : 0u;
}

inline void fpu_write_control(CpuContext* ctx, uint32_t reg, uint32_t value) {
    if (reg == 31u) ctx->fcr31 = value & FPU_WRITABLE_BITS;
}

/// Converts an already rounded value to the integer bits the FPU stores in the
/// destination register. Out-of-range values saturate and NaN becomes INT_MAX.
inline float fpu_int_bits(float rounded) {
    int32_t i = INT32_MAX;
    if (rounded < -2147483648.0f) i = INT32_MIN;
    else if (rounded < 2147483648.0f) i = static_cast<int32_t>(rounded);
    return std::bit_cast<float>(i);
}

/// cvt.w.s: rounds with the mode selected in FCR31 bits 0-1.
inline float fpu_cvt_w(const CpuContext* ctx, float v) {
    switch (ctx->fcr31 & 3u) {
    case 1: return fpu_int_bits(::truncf(v));
    case 2: return fpu_int_bits(::ceilf(v));
    case 3: return fpu_int_bits(::floorf(v));
    default: return fpu_int_bits(::rintf(v));
    }
}

/// div and divu, with the values the hardware leaves in LO and HI for a zero divisor.
inline void cpu_div(CpuContext* ctx, uint32_t rs, uint32_t rt) {
    const int32_t n = static_cast<int32_t>(rs);
    const int32_t d = static_cast<int32_t>(rt);
    if (d == 0) {
        ctx->lo = n < 0 ? 1u : 0xFFFFFFFFu;
        ctx->hi = rs;
    } else if (n == INT32_MIN && d == -1) {
        ctx->lo = rs;
        ctx->hi = 0u;
    } else {
        ctx->lo = static_cast<uint32_t>(n / d);
        ctx->hi = static_cast<uint32_t>(n % d);
    }
}

inline void cpu_divu(CpuContext* ctx, uint32_t rs, uint32_t rt) {
    if (rt == 0u) {
        ctx->lo = rs <= 0xFFFFu ? 0xFFFFu : 0xFFFFFFFFu;
        ctx->hi = rs;
    } else {
        ctx->lo = rs / rt;
        ctx->hi = rs % rt;
    }
}

} // namespace anypsp
