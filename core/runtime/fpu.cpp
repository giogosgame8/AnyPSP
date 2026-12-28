#include "runtime/fpu.hpp"

#include <limits>

namespace anypsp {
namespace {

constexpr uint32_t kCauseMask = 0x0003F000u;
constexpr uint32_t kInexact = 1u;
constexpr uint32_t kUnderflow = 2u;
constexpr uint32_t kOverflow = 4u;
constexpr uint32_t kInvalid = 16u;

/// The result before rounding to single precision. `residue` has the sign of the part
/// that the double `value` could not represent.
struct Exact {
    double value = 0.0;
    int residue = 0;
};

int sign_of(double v) { return v > 0.0 ? 1 : v < 0.0 ? -1 : 0; }

Exact compute(FpuOp op, float a, float b) {
    const double x = static_cast<double>(a);
    const double y = op == FpuOp::Sub ? -static_cast<double>(b) : static_cast<double>(b);
    Exact r;
    switch (op) {
    case FpuOp::Add:
    case FpuOp::Sub: {
        r.value = x + y;
        const double t = r.value - x;
        if (std::isfinite(r.value)) r.residue = sign_of((x - (r.value - t)) + (y - t));
        break;
    }
    case FpuOp::Mul: r.value = x * y; break;
    case FpuOp::Div:
        r.value = x / y;
        if (std::isfinite(r.value) && y != 0.0) {
            r.residue = sign_of(-std::fma(r.value, y, -x)) * (y < 0.0 ? -1 : 1);
        }
        break;
    case FpuOp::Sqrt:
        r.value = std::sqrt(x);
        if (std::isfinite(r.value)) r.residue = sign_of(-std::fma(r.value, r.value, -x));
        break;
    case FpuOp::CvtSW: r.value = static_cast<double>(std::bit_cast<int32_t>(a)); break;
    }
    return r;
}

float round_to_single(const Exact& exact, uint32_t mode, bool& inexact) {
    float nearest = static_cast<float>(exact.value);
    if (std::isnan(nearest) || std::isinf(exact.value)) return nearest;
    int error = std::isinf(nearest) ? -sign_of(nearest)
                                    : sign_of(exact.value - static_cast<double>(nearest));
    if (error == 0) error = exact.residue;
    inexact = error != 0;
    if (error == 0 || mode == 0u) return nearest;
    // `nearest` is on the wrong side when it lies beyond the exact value.
    const bool up = mode == 2u || (mode == 1u && exact.value < 0.0);
    const float infinity = std::numeric_limits<float>::infinity();
    if (up && error > 0) nearest = std::nextafterf(nearest, infinity);
    if (!up && error < 0) nearest = std::nextafterf(nearest, -infinity);
    if (nearest == 0.0f) nearest = std::copysign(nearest, static_cast<float>(exact.value));
    return nearest;
}

} // namespace

float fpu_exact(CpuContext* ctx, FpuOp op, float a, float b) {
    const uint32_t mode = ctx->fcr31 & 3u;
    const Exact exact = compute(op, a, b);
    uint32_t flags = 0;
    float result = 0.0f;
    if (std::isnan(exact.value)) {
        const bool passed_on = a != a || b != b;
        flags = passed_on ? 0u : kInvalid;
        result = fpu_nan(a, b);
    } else {
        bool inexact = false;
        result = round_to_single(exact, mode, inexact);
        const double magnitude = std::fabs(exact.value);
        const bool tiny = magnitude != 0.0 &&
                          magnitude < static_cast<double>(std::numeric_limits<float>::min());
        if (inexact) flags |= kInexact;
        if (tiny && inexact) flags |= kUnderflow;
        if (inexact && magnitude > static_cast<double>(std::numeric_limits<float>::max()) &&
            (std::isinf(result) || mode != 0u)) {
            flags |= kOverflow;
        }
        const bool sum = op == FpuOp::Add || op == FpuOp::Sub;
        if (sum && result == 0.0f && !(a == 0.0f && b == 0.0f)) {
            result = mode == 3u ? -0.0f : 0.0f;
        }
        // Adding zero passes the other operand through, denormal or not.
        if (tiny && (ctx->fcr31 & FPU_FLUSH_BIT) != 0u && !(sum && (a == 0.0f || b == 0.0f))) {
            result = std::copysign(0.0f, static_cast<float>(sign_of(exact.value)));
        }
    }
    ctx->fcr31 = (ctx->fcr31 & ~kCauseMask) | (flags << 12) | (flags << 2);
    return result;
}

} // namespace anypsp
