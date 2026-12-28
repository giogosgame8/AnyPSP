#pragma once

#include "runtime/cpu_context.hpp"

#include <bit>
#include <cmath>
#include <cstdint>

namespace anypsp {

constexpr uint32_t FPU_CONDITION_BIT = 0x00800000u; // FCR31.C, tested by bc1f/bc1t

inline void set_fpu_condition(CpuContext* ctx, bool value) {
    if (value) ctx->fcr31 |= FPU_CONDITION_BIT;
    else ctx->fcr31 &= ~FPU_CONDITION_BIT;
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

} // namespace anypsp
