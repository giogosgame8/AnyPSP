#include "runtime/vfpu.hpp"

#include "mips/decoder.hpp"
#include "runtime/diagnostics.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/vfpu_fast.hpp"
#include "runtime/vfpu_tables.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <stdexcept>

// The register addressing, operations and prefix rules follow the public-domain
// vfpu-docs reference (https://github.com/pspdev/vfpu-docs). Corner cases follow
// behaviour measured on real hardware.

namespace anypsp::vfpu {
namespace {

using Vec = std::array<uint32_t, 4>;

constexpr uint32_t kSign = 0x80000000u;
constexpr uint32_t kOne = 0x3F800000u;
constexpr uint32_t kNan = 0x7F800001u;
constexpr uint32_t kInf = 0x7F800000u;

constexpr uint32_t kRevision = 0x7772CEABu;

// Prefix register fields: swizzle in bits 0-7, then one bit per lane for each of these.
constexpr uint32_t kAbsShift = 8u;
constexpr uint32_t kConstShift = 12u;
constexpr uint32_t kNegShift = 16u;

constexpr uint32_t swizzle(uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    return x | (y << 2) | (z << 4) | (w << 6);
}

constexpr uint32_t kIdentity = swizzle(0, 1, 2, 3);

float to_float(uint32_t bits) { return std::bit_cast<float>(bits); }
uint32_t to_bits(float value) { return std::bit_cast<uint32_t>(value); }

bool is_nan(uint32_t bits) { return (bits & ~kSign) > kInf; }
bool is_inf(uint32_t bits) { return (bits & ~kSign) == kInf; }
bool is_zero(uint32_t bits) { return (bits & kInf) == 0u; } // denormals count as zero

uint32_t flush(uint32_t bits) { return is_zero(bits) ? (bits & kSign) : bits; }
float input(uint32_t bits) { return to_float(flush(bits)); }

uint32_t result(float value) {
    const uint32_t bits = to_bits(value);
    return is_nan(bits) ? kNan : flush(bits);
}

uint32_t add(uint32_t a, uint32_t b) { return result(input(a) + input(b)); }
uint32_t sub(uint32_t a, uint32_t b) { return result(input(a) - input(b)); }

// Products and quotients that are not numbers keep the sign of the operation.
uint32_t mul(uint32_t a, uint32_t b) {
    const uint32_t bits = result(fast::above_zero(input(a) * input(b), static_cast<double>(input(a)) * static_cast<double>(input(b))));
    return is_nan(bits) ? (kNan | ((a ^ b) & kSign)) : bits;
}

uint32_t div(uint32_t a, uint32_t b) {
    const uint32_t bits = result(fast::above_zero(input(a) / input(b), static_cast<double>(input(a)) / static_cast<double>(input(b))));
    return is_nan(bits) ? (kNan | ((a ^ b) & kSign)) : bits;
}

/// Sum of four products, see fast::finish_dot().
uint32_t dot(const Vec& a, const Vec& b) {
    const auto floats = std::bit_cast<std::array<std::array<float, 4>, 2>>(std::array{a, b});
    constexpr fast::Elements kAll = fast::vector_elements(0, 4);
    return to_bits(fast::dot(fast::load<kAll>(floats[0].data()), fast::load<kAll>(floats[1].data())));
}

/// Position on the number line, with NaNs outside the infinities.
int32_t order_key(uint32_t bits) {
    bits = flush(bits);
    const int32_t magnitude = static_cast<int32_t>(bits & ~kSign);
    return (bits & kSign) ? -magnitude : magnitude;
}

uint32_t min_of(uint32_t s, uint32_t t) { return order_key(s) < order_key(t) ? s : t; }
uint32_t max_of(uint32_t s, uint32_t t) { return order_key(s) > order_key(t) ? s : t; }

uint32_t saturate(uint32_t bits, uint32_t mode) {
    if (mode != 1u && mode != 3u) return bits;
    if (is_nan(bits)) return bits;
    const float value = to_float(bits);
    if (value > 1.0f) return kOne;
    if (mode == 1u) return (bits & kSign) ? 0u : bits;
    return value < -1.0f ? (kOne | kSign) : bits;
}

// ---------------------------------------------------------------------------
// Scalar functions, each from the 128 pieces of vfpu_tables.hpp. Results keep 22 bits of mantissa.

/// `index`: 7 bits that choose the piece and 16 bits for the place in it. The square only sees 10 of those.
int32_t on_piece(const Piece& piece, uint32_t index) {
    const auto place = static_cast<int32_t>(index & 0xFFFFu), distance = std::abs((place >> 6) - 512);
    return piece.start + static_cast<int32_t>((int64_t{piece.slope} * place) >> 17) + ((piece.curve * ((distance * distance + 255) >> 8)) >> 9);
}

/// The bits of a float that is `exponent` powers of two larger than the pieces say.
uint32_t from_pieces(const Pieces& pieces, uint32_t index, int32_t exponent) {
    const Piece& piece = pieces[(index >> 16) & 0x7Fu];
    return (static_cast<uint32_t>((piece.exponent - 1 + exponent) * (1 << 23)) + static_cast<uint32_t>(on_piece(piece, index))) & ~3u;
}

/// value / 2^fraction_bits without rounding. The value has at most 24 bits that are not 0.
uint32_t from_fixed(uint64_t value, int32_t fraction_bits, uint32_t sign) {
    if (value == 0u) return sign;
    const int32_t top = 63 - std::countl_zero(value);
    const uint64_t mantissa = top <= 23 ? value << (23 - top) : value >> (top - 23);
    return sign | (static_cast<uint32_t>(top - fraction_bits + 127) << 23) | (static_cast<uint32_t>(mantissa) & 0x7FFFFFu);
}

uint32_t shifted(uint32_t value, int32_t left) { return left >= 0 ? value << left : value >> -left; }

int32_t exponent_bits(uint32_t s) { return static_cast<int32_t>((s >> 23) & 0xFFu); }

uint32_t reciprocal(uint32_t s) {
    const uint32_t sign = s & kSign;
    if (is_nan(s)) return kNan | sign;
    if (is_zero(s)) return kInf | sign;
    if ((s & ~kSign) > 0x7E800000u) return sign; // too small to be a normal number
    return sign | from_pieces(kReciprocalPieces, s, 127 - exponent_bits(s));
}

uint32_t reciprocal_root(uint32_t s) {
    if (is_nan(s)) return kNan | (s & kSign);
    if (is_zero(s)) return kInf | (s & kSign);
    if (s & kSign) return kNan | kSign;
    if (is_inf(s)) return 0u;
    const uint32_t half = (s + 0x800000u) >> 1; // two powers of two share the pieces
    return from_pieces(kInverseRootPieces, half, 64 - exponent_bits(half));
}

uint32_t root(uint32_t s) {
    if (is_zero(s)) return 0u;
    if (is_nan(s) || (s & kSign)) return kNan;
    if (is_inf(s)) return s;
    const uint32_t half = (s + 0x800000u) >> 1;
    return from_pieces(kRootPieces, half, exponent_bits(half) - 64);
}

constexpr uint32_t kQuarter = 1u << 23; // of a turn, as sine() and cosine() count

/// Of an angle up to a quarter turn, with 28 bits behind the point.
uint32_t quarter_sine(uint32_t angle) {
    if (angle == 0u) return 0u;
    if (angle == kQuarter) return 1u << 28;
    const uint32_t from_end = kQuarter - angle;
    const Piece& piece = kSinePieces[from_end >> 16];
    return shifted(static_cast<uint32_t>(on_piece(piece, from_end)) & ~3u, piece.exponent - 122);
}

/// The magnitude of an angle, less than a full turn. Large ones lose their bits in an odd way.
uint32_t reduce_angle(uint32_t s) {
    const int32_t exponent = exponent_bits(s) - 127;
    const uint32_t mantissa = (s & 0x7FFFFFu) | 0x800000u;
    if (exponent < 0) return exponent < -23 ? 0u : mantissa >> -exponent;
    if ((exponent >= 25 && exponent < 32) || ((exponent + 127) & 0x9F) == 0x9F) return 0u;
    return (mantissa << (exponent & 31)) & (4u * kQuarter - 1u);
}

uint32_t sine(uint32_t s) {
    const uint32_t sign = s & kSign;
    if (is_nan(s) || is_inf(s)) return kNan | sign;
    const uint32_t angle = reduce_angle(s), flip = (angle & (2u * kQuarter)) ? kSign : 0u, half = angle & (2u * kQuarter - 1u);
    return from_fixed(quarter_sine(half > kQuarter ? 2u * kQuarter - half : half), 28, sign ^ flip);
}

uint32_t cosine(uint32_t s) {
    if (is_nan(s) || is_inf(s)) return kNan;
    const uint32_t angle = reduce_angle(s), half = angle & (2u * kQuarter - 1u);
    const bool second = half >= kQuarter, flip = ((angle & (2u * kQuarter)) != 0u) != second;
    return from_fixed(quarter_sine(second ? half - kQuarter : kQuarter - half), 28, flip ? kSign : 0u);
}

uint32_t arcsine(uint32_t s) {
    const uint32_t sign = s & kSign, size = s & ~kSign;
    if (size > kOne) return kNan | sign;
    if (size == kOne) return kOne | sign;
    const int32_t exponent = exponent_bits(s) - 127;
    const uint32_t x = exponent < -23 ? 0u : ((s & 0x7FFFFFu) | 0x800000u) >> -exponent;
    if (x == 0u) return sign;
    const Piece& piece = kArcsinePieces[x >> 16];
    const uint32_t value = static_cast<uint32_t>(on_piece(piece, x)) & (x >> 16 ? ~3u : ~1u);
    return from_fixed(shifted(value, piece.exponent - 120), 30, sign);
}

/// 2^s, or 2^-s.
uint32_t exponential(uint32_t s, bool negate) {
    if (is_nan(s)) return kNan;
    if (is_zero(s)) return kOne;
    const bool negative = ((s & kSign) != 0u) != negate;
    const uint32_t size = s & ~kSign;
    if (negative && size >= 0x42FC0000u) return 0u; // from -126 on
    if (size >= 0x43000000u) return kInf;
    const int32_t exponent = exponent_bits(s) - 127;
    const uint32_t mantissa = (s & 0x7FFFFFu) | 0x800000u;
    // Whole numbers and 23 bits behind the point. Negative ones are always one step too low.
    auto x = static_cast<int32_t>(exponent >= 0 ? mantissa << exponent : exponent < -23 ? 0u : mantissa >> -exponent);
    if (negative) x = -x - 1;
    const uint32_t part = static_cast<uint32_t>(x) & 0x7FFFFFu;
    const uint32_t power = part ? from_pieces(kPowerPieces, part, 0) : kOne;
    return power + (static_cast<uint32_t>(x) & 0xFF800000u);
}

uint32_t logarithm(uint32_t s) {
    if (is_zero(s)) return kInf | kSign;
    if (is_nan(s) || (s & kSign)) return kNan;
    if (is_inf(s)) return s;
    // The larger the exponent, the fewer bits are left for the rest, and the coefficients lose theirs as well.
    const int32_t exponent = exponent_bits(s) - 127;
    const int32_t lost = exponent < 0 ? 7 : exponent < 2 ? 0 : 31 - std::countl_zero(static_cast<uint32_t>(exponent));
    const int32_t keep = -(1 << lost);
    const Piece& piece = kLogarithmPieces[(s >> 16) & 0x7Fu];
    const auto place = static_cast<int32_t>(s & 0xFFFFu), distance = std::abs((place >> 6) - 512);
    const int32_t curve = piece.curve < 0 ? -(-piece.curve & keep) : (piece.curve & keep);
    const int32_t start = (piece.start + 2 * (piece.curve - curve)) & keep;
    const int32_t bend = ((curve * ((distance * distance + 255) >> 8)) >> 9) & keep;
    const int64_t sum = int64_t{start + bend} * (1 << 17) + int64_t{piece.slope & (4 * keep)} * place;
    const int64_t step = -(int64_t{4 << lost} << 17);
    const int64_t part = exponent >= 0 ? (sum & step) : -(-sum & step);
    const int64_t value = int64_t{exponent} * (int64_t{1} << 41) + part;
    return from_fixed(static_cast<uint64_t>(std::abs(value)), 41, exponent < 0 ? kSign : 0u);
}

// ---------------------------------------------------------------------------
// Conversions

uint32_t half_to_float(uint32_t half) {
    const uint32_t exponent = (half >> 10) & 0x1Fu;
    const uint32_t mantissa = half & 0x3FFu;
    const uint32_t sign = (half & 0x8000u) << 16;
    if (exponent == 0u) return sign;
    if (exponent == 31u) return sign | kInf | mantissa;
    return sign | ((exponent + 112u) << 23) | (mantissa << 13);
}

uint32_t float_to_half(uint32_t bits) {
    const uint32_t exponent = (bits >> 23) & 0xFFu;
    const uint32_t mantissa = bits & 0x7FFFFFu;
    const uint32_t sign = (bits >> 16) & 0x8000u;
    if (exponent == 255u) return sign | 0x7C00u | (mantissa & 0x3FFu);
    if (exponent <= 112u) return sign;
    if (exponent >= 143u) return sign | 0x7C00u;
    return sign | ((exponent - 112u) << 10) | (mantissa >> 13);
}

uint32_t float_to_int(uint32_t bits, uint32_t scale, uint32_t rounding) {
    if (is_nan(bits)) return 0x7FFFFFFFu;
    double value = std::ldexp(static_cast<double>(input(bits)), static_cast<int>(scale));
    switch (rounding) {
    case 0: value = std::nearbyint(value); break;
    case 1: value = std::trunc(value); break;
    case 2: value = std::ceil(value); break;
    default: value = std::floor(value); break;
    }
    if (value >= 2147483647.0) return 0x7FFFFFFFu;
    if (value <= -2147483648.0) return 0x80000000u;
    return static_cast<uint32_t>(static_cast<int32_t>(value));
}

uint32_t int_to_float(uint32_t bits, uint32_t scale) {
    const float value = static_cast<float>(static_cast<int32_t>(bits));
    return to_bits(std::ldexp(value, -static_cast<int>(scale)));
}

uint32_t wrap_exponent(uint32_t bits, uint32_t exponent) {
    const uint32_t current = (bits >> 23) & 0xFFu;
    if (current == 0u || current == 0xFFu) return bits | (exponent << 23);
    uint32_t mantissa = (bits & 0x7FFFFFu) | 0x800000u;
    if (exponent > current) mantissa >>= (exponent - current) & 0xFu;
    else mantissa <<= (current - exponent) & 0xFu;
    return (bits & kSign) | (mantissa & 0x7FFFFFu) | (exponent << 23);
}

uint32_t pack_colour(uint32_t format, uint32_t low, uint32_t high) {
    const auto pack = [format](uint32_t c) -> uint32_t {
        const uint32_t r = c & 0xFFu;
        const uint32_t g = (c >> 8) & 0xFFu;
        const uint32_t b = (c >> 16) & 0xFFu;
        const uint32_t a = c >> 24;
        switch (format) {
        case 1: return (r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | ((a >> 4) << 12);
        case 2: return (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a >> 7) << 15);
        default: return (r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11);
        }
    };
    return pack(low) | (pack(high) << 16);
}

constexpr std::array<uint32_t, 32> kConstants{
    0x00000000u, 0x7F7FFFFFu, 0x3FB504F3u, 0x3F3504F3u, 0x3F906EBBu, 0x3F22F983u, 0x3EA2F983u,
    0x3F490FDBu, 0x3FC90FDBu, 0x40490FDBu, 0x402DF854u, 0x3FB8AA3Bu, 0x3EDE5BD9u, 0x3F317218u,
    0x40135D8Eu, 0x40C90FDBu, 0x3F060A92u, 0x3E9A209Bu, 0x40549A78u, 0x3F5DB3D7u};

// ---------------------------------------------------------------------------
// Random numbers: the sum of a congruential generator, a xorshift generator and an
// add-with-carry generator. The state lives in RCX0-7, half a word in each register,
// with the carry spread over bits 16-19 of all eight.

struct RandomState {
    uint32_t x = 0, y = 0, z = 0, w = 0, carry = 0;
};

RandomState load_random(const VfpuControl& control) {
    const auto word = [&control](size_t i) {
        return (control.rcx[i] & 0xFFFFu) | ((control.rcx[i + 4] & 0xFFFFu) << 16);
    };
    RandomState state{word(0), word(1), word(2), word(3), 0u};
    for (size_t i = 0; i < 8; ++i) state.carry |= ((control.rcx[i] >> 16) & 0xFu) << (4u * i);
    return state;
}

void store_random(VfpuControl& control, const RandomState& state) {
    const std::array<uint32_t, 4> words{state.x, state.y, state.z, state.w};
    for (size_t i = 0; i < 8; ++i) {
        const uint32_t half = (i < 4) ? (words[i] & 0xFFFFu) : (words[i - 4] >> 16);
        control.rcx[i] = kOne | (((state.carry >> (4u * i)) & 0xFu) << 16) | half;
    }
}

uint32_t next_random(VfpuControl& control) {
    RandomState s = load_random(control);
    s.x = s.x * 69069u + 1u;
    s.y ^= s.y << 13;
    s.y ^= s.y >> 17;
    s.y ^= s.y << 5;
    // Unlike in the usual form of this generator, the carry comes from z + w / 2 + carry.
    const uint32_t sum = (s.w << 1) + s.z + s.carry;
    s.carry = static_cast<uint32_t>((static_cast<uint64_t>(s.z) + (s.w >> 1) + s.carry) >> 32);
    s.z = s.w;
    s.w = sum;
    store_random(control, s);
    return s.x + s.y + s.w;
}

// ---------------------------------------------------------------------------
// Execution of one instruction

class Unit {
public:
    Unit(CpuContext* ctx, uint32_t raw)
        : ctx_(*ctx), raw_(raw), n_(1u + ((raw >> 7) & 1u) + ((raw >> 14) & 2u)),
          vd_(raw & 0x7Fu), vs_((raw >> 8) & 0x7Fu), vt_((raw >> 16) & 0x7Fu) {}

    void run();

private:
    CpuContext& ctx_;
    uint32_t raw_;
    uint32_t n_;
    uint32_t vd_;
    uint32_t vs_;
    uint32_t vt_;
    uint32_t invalid_lanes_ = 0; // lanes whose source swizzle selects past the vector

    [[noreturn]] void unknown() const;

    uint32_t reg(uint32_t index) const { return to_bits(ctx_.vf[index]); }
    void set_reg(uint32_t index, uint32_t bits) { ctx_.vf[index] = to_float(bits); }

    Vec load(uint32_t reg_no, uint32_t n) const {
        Vec v{};
        for (uint32_t i = 0; i < n; ++i) v[i] = reg(vector_index(reg_no, n, i));
        return v;
    }

    /// Applies a source prefix. A lane that selects an element past the vector reads zero
    /// and, when it is one of the lanes of the instruction, makes its result zero.
    Vec apply(uint32_t prefix, const Vec& v, uint32_t n) {
        static constexpr std::array<uint32_t, 8> constants{
            0x00000000u, 0x3F800000u, 0x40000000u, 0x3F000000u,
            0x40400000u, 0x3EAAAAABu, 0x3E800000u, 0x3E2AAAABu};
        Vec out{};
        for (uint32_t i = 0; i < 4u; ++i) {
            const uint32_t element = (prefix >> (2u * i)) & 3u;
            const uint32_t abs = (prefix >> (kAbsShift + i)) & 1u;
            uint32_t bits = 0;
            if ((prefix >> (kConstShift + i)) & 1u) {
                bits = constants[element + 4u * abs];
            } else {
                if (element >= n) {
                    if (i < n) invalid_lanes_ |= 1u << i;
                    continue;
                }
                bits = v[element];
                if (abs) bits &= ~kSign;
            }
            if ((prefix >> (kNegShift + i)) & 1u) bits ^= kSign;
            out[i] = bits;
        }
        return out;
    }

    /// Replaces the swizzle of a prefix, which is how the hardware builds the
    /// instructions that reorder their operands.
    static uint32_t reorder(uint32_t prefix, uint32_t swz) { return (prefix & ~0xFFu) | swz; }

    Vec source(uint32_t reg_no, uint32_t prefix) {
        return apply(prefix, load(reg_no, n_), n_);
    }
    Vec s() { return source(vs_, ctx_.vfpu.pfxs); }
    Vec t() { return source(vt_, ctx_.vfpu.pfxt); }

    void write_lane(uint32_t index, uint32_t lane, uint32_t bits) {
        const uint32_t prefix = ctx_.vfpu.pfxd;
        if ((prefix >> (8u + lane)) & 1u) return;
        set_reg(index, saturate(bits, (prefix >> (2u * lane)) & 3u));
    }

    void store(const Vec& v, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) write_lane(vector_index(vd_, n, i), i, v[i]);
    }
    void store(const Vec& v) { store(v, n_); }

    bool valid(uint32_t lane) const { return ((invalid_lanes_ >> lane) & 1u) == 0u; }

    /// Element-by-element operation with full prefix support.
    template <typename F> void each(F op) {
        const Vec a = s();
        const Vec b = t();
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) out[i] = valid(i) ? op(a[i], b[i]) : 0u;
        store(out);
    }

    template <typename F> void each_unary(F op) {
        const Vec a = s();
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) out[i] = valid(i) ? op(a[i]) : 0u;
        store(out);
    }

    /// Operation the hardware runs one element at a time. Only the last element sees
    /// the prefixes, and it takes them from the first lane.
    template <typename F> void serial(F op) {
        const Vec a = load(vs_, n_);
        const Vec b = load(vt_, n_);
        const uint32_t last = n_ - 1u;
        std::array<uint32_t, 4> out{};
        for (uint32_t i = 0; i < last; ++i) out[i] = op(a[i], b[i]);
        out[last] = op(apply(ctx_.vfpu.pfxs, {a[last]}, 1u)[0],
                       apply(ctx_.vfpu.pfxt, {b[last]}, 1u)[0]);
        if (!valid(0u)) out[last] = 0u;
        for (uint32_t i = 0; i < last; ++i) set_reg(vector_index(vd_, n_, i), out[i]);
        write_lane(vector_index(vd_, n_, last), 0u, out[last]);
    }

    template <typename F> void serial_unary(F op) {
        ctx_.vfpu.pfxt = VfpuControl::kDefaultSwizzle;
        serial([op](uint32_t a, uint32_t) { return op(a); });
    }

    void store_single(uint32_t bits) { write_lane(single_index(vd_), 0u, bits); }

    void group_add();
    void group_mul();
    void group_compare();
    void group_misc();
    void group_matrix();
    void group_prefix();
    void misc_unary(uint32_t op);
    void misc_convert(uint32_t op);
    void misc_reduce(uint32_t op);
    void compare();
    void conditional_move();
    void rotate();
    void quaternion_product();
    void cross_product();
    void matrix_product();
    void transform(uint32_t dim);
    void coprocessor_move();
    void memory();

    void end() {
        ctx_.vfpu.pfxs = VfpuControl::kDefaultSwizzle;
        ctx_.vfpu.pfxt = VfpuControl::kDefaultSwizzle;
        ctx_.vfpu.pfxd = 0u;
    }
};

void Unit::unknown() const {
    std::ostringstream oss;
    oss << "Unimplemented VFPU instruction (raw=0x" << std::hex << std::uppercase
        << std::setw(8) << std::setfill('0') << raw_ << ") at PC=0x" << std::setw(8) << ctx_.pc;
    if (ctx_.diagnostics) {
        ctx_.diagnostics->record_error(ctx_, "unknown_instruction", oss.str());
    }
    throw std::runtime_error(oss.str());
}

void Unit::group_add() {
    switch ((raw_ >> 23) & 7u) {
    case 0: each(add); break;
    case 1: each(sub); break;
    case 2:
        serial([](uint32_t a, uint32_t b) {
            if (is_zero(a) || is_nan(a) || is_inf(a)) return a;
            return (a & 0x807FFFFFu) | (((b + 127u) & 0xFFu) << 23);
        });
        break;
    case 7: serial(div); break;
    default: unknown();
    }
}

void Unit::group_mul() {
    const VfpuControl& control = ctx_.vfpu;
    switch ((raw_ >> 23) & 7u) {
    case 0: each(mul); break;
    case 1: store_single(dot(s(), t())); break;
    case 2: {
        const Vec a = s();
        const Vec b = apply(reorder(control.pfxt, 0u), {reg(single_index(vt_))}, 1u);
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) out[i] = mul(a[i], b[i]);
        store(out);
        break;
    }
    case 4: {
        // Homogeneous dot product: the last element of S is replaced by 1.
        const uint32_t last = n_ - 1u;
        uint32_t prefix = control.pfxs & ~(3u << (2u * last));
        prefix |= (1u << (2u * last)) | (1u << (kConstShift + last));
        store_single(dot(source(vs_, prefix), t()));
        break;
    }
    case 5: {
        const Vec a = source(vs_, reorder(control.pfxs, swizzle(1, 2, 0, 3)));
        const Vec b = source(vt_, reorder(control.pfxt, swizzle(2, 0, 1, 3)));
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) out[i] = mul(a[i], b[i]);
        store(out);
        break;
    }
    case 6:
        store_single(dot(source(vs_, control.pfxs | (2u << kNegShift)),
                         source(vt_, (control.pfxt & ~0xFu) | 1u)));
        break;
    default: unknown();
    }
}

void Unit::compare() {
    const Vec a = s();
    const Vec b = t();
    const uint32_t condition = raw_ & 0xFu;
    uint32_t lanes = 0;
    for (uint32_t i = 0; i < n_; ++i) {
        const float x = input(a[i]);
        const float y = input(b[i]);
        bool value = false;
        switch (condition & 7u) {
        case 0: value = (condition & 8u) && x == 0.0f; break;
        case 1: value = (condition & 8u) ? is_nan(a[i]) : x == y; break;
        case 2: value = (condition & 8u) ? is_inf(a[i]) : x < y; break;
        case 3: value = (condition & 8u) ? (is_nan(a[i]) || is_inf(a[i])) : x <= y; break;
        case 4: value = !(condition & 8u) || x != 0.0f; break;
        case 5: value = (condition & 8u) ? !is_nan(a[i]) : x != y; break;
        case 6: value = (condition & 8u) ? !is_inf(a[i]) : x >= y; break;
        default: value = (condition & 8u) ? !(is_nan(a[i]) || is_inf(a[i])) : x > y; break;
        }
        if (value) lanes |= 1u << i;
    }
    const uint32_t all = (1u << n_) - 1u;
    ctx_.vfpu.cc = (ctx_.vfpu.cc & ~(all | 0x30u)) | lanes | (lanes ? 0x10u : 0u) |
                   (lanes == all ? 0x20u : 0u);
}

void Unit::group_compare() {
    switch ((raw_ >> 23) & 7u) {
    case 0: compare(); break;
    case 2: each(min_of); break;
    case 3: each(max_of); break;
    case 5:
        each([](uint32_t a, uint32_t b) {
            const int32_t x = order_key(a);
            const int32_t y = order_key(b);
            return x < y ? (kOne | kSign) : x > y ? kOne : 0u;
        });
        break;
    case 6: each([](uint32_t a, uint32_t b) { return input(a) >= input(b) ? kOne : 0u; }); break;
    case 7: each([](uint32_t a, uint32_t b) { return input(a) < input(b) ? kOne : 0u; }); break;
    default: unknown();
    }
}

void Unit::misc_unary(uint32_t op) {
    const VfpuControl& control = ctx_.vfpu;
    const auto copy = [this](uint32_t prefix) { store(source(vs_, prefix)); };
    // Writes constants: the S prefix can still change their sign or select their inverse.
    const auto constant = [this, &control](uint32_t swz) {
        store(apply((control.pfxs & ~0xFFu) | swz | (0xFu << kConstShift), {}, 0u));
    };
    switch (op) {
    case 0x00: copy(control.pfxs); break;
    case 0x01: copy(control.pfxs | (0xFu << kAbsShift)); break;
    case 0x02: copy(control.pfxs | (0xFu << kNegShift)); break;
    case 0x03: { // vidt: the lane is chosen by the position in the matrix
        const uint32_t lane = vd_ & (n_ == 4u ? 3u : 1u);
        constant(1u << (2u * lane));
        break;
    }
    case 0x04: ctx_.vfpu.pfxd |= 0x55u; copy(control.pfxs); break;
    case 0x05: ctx_.vfpu.pfxd |= 0xFFu; copy(control.pfxs); break;
    case 0x06: constant(0u); break;
    case 0x07: constant(0x55u); break;
    case 0x10: serial_unary(reciprocal); break;
    case 0x11: serial_unary(reciprocal_root); break;
    case 0x12: serial_unary(sine); break;
    case 0x13: serial_unary(cosine); break;
    case 0x14: serial_unary([](uint32_t a) { return exponential(a, false); }); break;
    case 0x15: serial_unary(logarithm); break;
    case 0x16: serial_unary(root); break;
    case 0x17: serial_unary(arcsine); break;
    case 0x18: serial_unary([](uint32_t a) { return reciprocal(a) ^ kSign; }); break;
    case 0x1A: serial_unary([](uint32_t a) { return sine(a) ^ kSign; }); break;
    case 0x1C: serial_unary([](uint32_t a) { return exponential(a, true); }); break;
    default: unknown();
    }
}

void Unit::misc_convert(uint32_t op) {
    const Vec a = s();
    Vec out{};
    switch (op) {
    case 0x32: // vf2h
        for (uint32_t i = 0; i < 4u; ++i) out[i / 2u] |= float_to_half(a[i]) << (16u * (i & 1u));
        store(out, n_ > 2u ? 2u : 1u);
        break;
    case 0x33: // vh2f
        for (uint32_t i = 0; i < 4u; ++i) out[i] = half_to_float((a[i / 2u] >> (16u * (i & 1u))));
        store(out, n_ > 1u ? 4u : 2u);
        break;
    case 0x36: // vsbz
        serial_unary([](uint32_t v) {
            if (is_zero(v) || is_nan(v)) return v;
            return (v & 0x7FFFFFu) | kOne;
        });
        break;
    case 0x37: // vlgb
        serial_unary([](uint32_t v) {
            if (is_zero(v)) return kInf | kSign;
            if (is_nan(v)) return kNan;
            if (is_inf(v)) return kInf;
            return to_bits(static_cast<float>(static_cast<int32_t>((v >> 23) & 0xFFu) - 127));
        });
        break;
    case 0x38: // vuc2ifs
        for (uint32_t i = 0; i < 4u; ++i) {
            const uint32_t byte = (a[0] >> (8u * i)) & 0xFFu;
            out[i] = (byte * 0x01010101u) >> 1;
        }
        store(out, 4u);
        break;
    case 0x39: // vc2i
        for (uint32_t i = 0; i < 4u; ++i) out[i] = (a[0] >> (8u * i)) << 24;
        store(out, 4u);
        break;
    case 0x3A: // vus2i
        for (uint32_t i = 0; i < 4u; ++i) out[i] = ((a[i / 2u] >> (16u * (i & 1u))) & 0xFFFFu) << 15;
        store(out, n_ > 1u ? 4u : 2u);
        break;
    case 0x3B: // vs2i
        for (uint32_t i = 0; i < 4u; ++i) out[i] = (a[i / 2u] >> (16u * (i & 1u))) << 16;
        store(out, n_ > 1u ? 4u : 2u);
        break;
    case 0x3C: // vi2uc
        for (uint32_t i = 0; i < 4u; ++i) out[0] |= ((a[i] & kSign) ? 0u : a[i] >> 23) << (8u * i);
        store(out, 1u);
        break;
    case 0x3D: // vi2c
        for (uint32_t i = 0; i < 4u; ++i) out[0] |= (a[i] >> 24) << (8u * i);
        store(out, 1u);
        break;
    case 0x3E: // vi2us
        for (uint32_t i = 0; i < 4u; ++i) {
            out[i / 2u] |= ((a[i] & kSign) ? 0u : a[i] >> 15) << (16u * (i & 1u));
        }
        store(out, n_ > 2u ? 2u : 1u);
        break;
    case 0x3F: // vi2s
        for (uint32_t i = 0; i < 4u; ++i) out[i / 2u] |= (a[i] >> 16) << (16u * (i & 1u));
        store(out, n_ > 2u ? 2u : 1u);
        break;
    default: unknown();
    }
}

void Unit::misc_reduce(uint32_t op) {
    const VfpuControl& control = ctx_.vfpu;
    // Sorts keep the order of the first operand when the two values are equal.
    const auto sort = [this](std::array<uint32_t, 4> first, std::array<uint32_t, 4> second,
                             uint32_t minimum_lanes) {
        const Vec a = s();
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) {
            const uint32_t x = a[first[i]];
            const uint32_t y = a[second[i]];
            out[i] = ((minimum_lanes >> i) & 1u) ? min_of(x, y) : max_of(x, y);
        }
        store(out);
    };
    const auto butterfly = [this, &control](uint32_t negated, uint32_t swz) {
        const Vec a = source(vs_, control.pfxs | (negated << kNegShift));
        const Vec b = source(vs_, reorder(control.pfxt, swz));
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) out[i] = add(a[i], b[i]);
        store(out);
    };
    // Sum with a constant weight in every lane.
    const auto weighted_sum = [this, &control](uint32_t element, bool inverse) {
        uint32_t prefix = reorder(control.pfxt, element * 0x55u) | (0xFu << kConstShift);
        if (inverse) prefix |= 0xFu << kAbsShift;
        store_single(dot(s(), apply(prefix, {}, 0u)));
    };
    switch (op) {
    case 0x40: sort({1, 1, 3, 3}, {0, 0, 2, 2}, 0x5u); break;
    case 0x41: sort({3, 2, 2, 3}, {0, 1, 1, 0}, 0x3u); break;
    case 0x42: butterfly(0xAu, swizzle(1, 0, 3, 2)); break;
    case 0x43: butterfly(0xCu, swizzle(2, 3, 0, 1)); break;
    case 0x44: { // vocp: 1 - x
        const Vec a = source(vs_, control.pfxs | (0xFu << kNegShift));
        const Vec b = apply(reorder(control.pfxt, 0x55u) | (0xFu << kConstShift), {}, 0u);
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) out[i] = add(a[i], b[i]);
        store(out);
        break;
    }
    case 0x45: { // vsocp: 1 - x and x, saturated
        const Vec a = s();
        Vec out{};
        for (uint32_t i = 0; i < 2u; ++i) {
            out[2u * i] = add(kOne, a[i] ^ kSign);
            out[2u * i + 1u] = add(0u, a[i]);
        }
        ctx_.vfpu.pfxd |= 0x55u;
        store(out, n_ > 1u ? 4u : 2u);
        break;
    }
    case 0x46: weighted_sum(1u, false); break;
    case 0x47:
        if (n_ == 1u) weighted_sum(0u, false);
        else if (n_ == 2u) weighted_sum(3u, false);
        else weighted_sum(n_ == 3u ? 1u : 2u, true);
        break;
    case 0x48: sort({0, 0, 2, 2}, {1, 1, 3, 3}, 0xAu); break;
    case 0x49: sort({0, 1, 1, 0}, {3, 2, 2, 3}, 0xCu); break;
    case 0x4A:
        each_unary([](uint32_t a) {
            if (is_zero(a)) return 0u;
            return kOne | (a & kSign);
        });
        break;
    default: unknown();
    }
}

void Unit::conditional_move() {
    const uint32_t selector = (raw_ >> 16) & 7u;
    const bool wanted = ((raw_ >> 19) & 1u) == 0u;
    const Vec a = s();
    const Vec old = load(vd_, n_);
    Vec out{};
    for (uint32_t i = 0; i < n_; ++i) {
        const uint32_t bit = selector == 6u ? i : selector;
        const bool value = condition(&ctx_, bit);
        out[i] = (value == wanted) ? a[i] : old[i];
    }
    store(out);
}

void Unit::group_misc() {
    const uint32_t op = (raw_ >> 16) & 0x3FFu;
    VfpuControl& control = ctx_.vfpu;
    if (op >= 0x300u) { // vwbn
        const uint32_t exponent = op & 0xFFu;
        serial_unary([exponent](uint32_t a) { return wrap_exponent(a, exponent); });
        return;
    }
    if (op >= 0x2A0u && op < 0x2C0u) {
        conditional_move();
        return;
    }
    if (op >= 0x200u && op < 0x2A0u) {
        const uint32_t scale = op & 0x1Fu;
        const uint32_t kind = (op >> 5) & 7u;
        const Vec a = s();
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) {
            out[i] = kind == 4u ? int_to_float(a[i], scale) : float_to_int(a[i], scale, kind);
        }
        if (kind != 4u) control.pfxd &= 0xF00u; // integers are masked but not saturated
        store(out);
        return;
    }
    if (op >= 0x60u && op < 0x80u) { // vcst
        const uint32_t value = kConstants[op & 0x1Fu];
        store({value, value, value, value});
        return;
    }
    switch (op) {
    case 0x20: { // vrnds
        const uint32_t seed = s()[0];
        store_random(control, {seed, seed, seed, seed, seed});
        break;
    }
    case 0x21:
    case 0x22:
    case 0x23:
        // The first number drawn goes to the last lane.
        for (uint32_t i = n_; i-- > 0u;) {
            uint32_t bits = next_random(control);
            if (op == 0x22u) bits = (bits & 0x7FFFFFu) | kOne;
            else if (op == 0x23u) bits = (bits & 0x7FFFFFu) | 0x40000000u;
            const uint32_t index = vector_index(vd_, n_, i);
            if (i == n_ - 1u) write_lane(index, 0u, bits);
            else set_reg(index, bits);
        }
        break;
    case 0x50: // vmfvc
        store_single(read_control(&ctx_, 128u + vs_));
        break;
    case 0x51: // vmtvc
        write_control(&ctx_, 128u + vd_, s()[0]);
        break;
    case 0x59:
    case 0x5A:
    case 0x5B: { // vt4444, vt5551, vt5650
        const Vec a = s();
        store({pack_colour(op & 3u, a[0], a[1]), pack_colour(op & 3u, a[2], a[3])},
              n_ > 2u ? 2u : 1u);
        break;
    }
    default:
        if (op < 0x20u) misc_unary(op);
        else if (op < 0x40u) misc_convert(op);
        else misc_reduce(op);
    }
}

void Unit::rotate() {
    const uint32_t imm = (raw_ >> 16) & 0x1Fu;
    const uint32_t cos_lane = imm & 3u;
    const uint32_t sin_lane = (imm >> 2) & 3u;
    const uint32_t negate = (imm & 0x10u) ? kSign : 0u;
    const uint32_t angle = reg(single_index(vs_));
    uint32_t sin_value = sine(apply(ctx_.vfpu.pfxs, {angle}, 1u)[0]) ^ negate;
    if (!valid(0u)) sin_value = 0u;
    for (uint32_t i = 0; i < n_; ++i) {
        const uint32_t index = vector_index(vd_, n_, i);
        if (i == sin_lane || cos_lane == sin_lane) write_lane(index, 0u, sin_value);
        else set_reg(index, 0u);
    }
    // The angle is read again for the cosine, and may have been overwritten.
    if (cos_lane < n_) set_reg(vector_index(vd_, n_, cos_lane), cosine(reg(single_index(vs_))));
}

void Unit::cross_product() {
    // Each element is a dot product that reads the registers again, from z to x, so an
    // output that overlaps an input changes the elements after it. Only z is prefixed.
    static constexpr std::array<uint32_t, 3> s_order{
        swizzle(1, 2, 0, 3), swizzle(2, 0, 1, 3), swizzle(0, 1, 2, 3)};
    static constexpr std::array<uint32_t, 3> t_order{
        swizzle(2, 1, 0, 3), swizzle(0, 2, 1, 3), swizzle(1, 0, 2, 3)};
    for (uint32_t i = 3u; i-- > 0u;) {
        const bool last = i == 2u;
        const uint32_t ps = last ? ctx_.vfpu.pfxs : VfpuControl::kDefaultSwizzle;
        const uint32_t pt = last ? ctx_.vfpu.pfxt : VfpuControl::kDefaultSwizzle;
        Vec a = apply(reorder(ps, s_order[i]) | (2u << kNegShift), load(vs_, 3u), 3u);
        Vec b = apply(reorder(pt, t_order[i]), load(vt_, 3u), 3u);
        a[2] = a[3] = b[2] = b[3] = 0u;
        const uint32_t bits = dot(a, b);
        const uint32_t index = vector_index(vd_, 3u, i);
        if (last) write_lane(index, 0u, bits);
        else set_reg(index, bits);
    }
}

void Unit::quaternion_product() {
    static constexpr std::array<uint32_t, 4> t_order{
        swizzle(3, 2, 1, 0), swizzle(2, 3, 0, 1), swizzle(1, 0, 3, 2), swizzle(0, 1, 2, 3)};
    static constexpr std::array<uint32_t, 4> negated{0x4u, 0x1u, 0x2u, 0x7u};
    for (uint32_t i = 0; i < 4u; ++i) {
        const bool last = i == 3u;
        const uint32_t ps = last ? ctx_.vfpu.pfxs : VfpuControl::kDefaultSwizzle;
        const uint32_t pt = last ? ctx_.vfpu.pfxt : VfpuControl::kDefaultSwizzle;
        const Vec a = apply(reorder(ps, kIdentity) | (negated[i] << kNegShift), load(vs_, 4u), 4u);
        const Vec b = apply(last ? pt : reorder(pt, t_order[i]), load(vt_, 4u), 4u);
        const uint32_t bits = dot(a, b);
        const uint32_t index = vector_index(vd_, 4u, i);
        if (last) write_lane(index, 0u, bits);
        else set_reg(index, bits);
    }
}

void Unit::matrix_product() {
    std::array<Vec, 4> out{};
    for (uint32_t row = 0; row < n_; ++row) {
        for (uint32_t col = 0; col < n_; ++col) {
            Vec a{};
            Vec b{};
            for (uint32_t k = 0; k < n_; ++k) {
                a[k] = reg(matrix_index(vs_, n_, col, k));
                b[k] = reg(matrix_index(vt_, n_, row, k));
            }
            if (row == n_ - 1u && col == n_ - 1u) {
                a = apply(ctx_.vfpu.pfxs, a, n_);
                b = apply(ctx_.vfpu.pfxt, b, n_);
            }
            out[row][col] = dot(a, b);
        }
    }
    for (uint32_t row = 0; row < n_; ++row) {
        for (uint32_t col = 0; col < n_; ++col) {
            const uint32_t index = matrix_index(vd_, n_, row, col);
            if (row == n_ - 1u && col == n_ - 1u) write_lane(index, 0u, out[row][col]);
            else set_reg(index, out[row][col]);
        }
    }
}

/// vtfm (size >= dim) and vhtfm (size < dim, where the missing last element of the
/// vector counts as 1).
void Unit::transform(uint32_t dim) {
    Vec vector{};
    const uint32_t present = n_ < dim ? n_ : dim;
    for (uint32_t k = 0; k < present; ++k) vector[k] = reg(vector_index(vt_, dim, k));
    if (n_ < dim) vector[dim - 1u] = kOne;
    Vec out{};
    for (uint32_t i = 0; i < dim; ++i) {
        Vec row{};
        for (uint32_t k = 0; k < dim; ++k) row[k] = reg(matrix_index(vs_, dim, i, k));
        Vec b = vector;
        if (i == dim - 1u) {
            row = apply(ctx_.vfpu.pfxs, row, dim);
            b = apply(ctx_.vfpu.pfxt, b, dim);
        }
        out[i] = dot(row, b);
    }
    for (uint32_t i = 0; i < dim; ++i) {
        const uint32_t index = vector_index(vd_, dim, i);
        if (i == dim - 1u) write_lane(index, 0u, out[i]);
        else set_reg(index, out[i]);
    }
}

void Unit::group_matrix() {
    const uint32_t op = (raw_ >> 23) & 7u;
    // Fills the output matrix from `value`; the last vector sees the prefixes.
    const auto fill = [this](auto vector_of) {
        std::array<Vec, 4> out{};
        for (uint32_t v = 0; v < n_; ++v) {
            const bool last = v == n_ - 1u;
            out[v] = vector_of(v, last ? ctx_.vfpu.pfxs : VfpuControl::kDefaultSwizzle,
                               last ? ctx_.vfpu.pfxt : VfpuControl::kDefaultSwizzle);
        }
        for (uint32_t v = 0; v < n_; ++v) {
            for (uint32_t i = 0; i < n_; ++i) {
                const uint32_t index = matrix_index(vd_, n_, v, i);
                if (v == n_ - 1u) write_lane(index, i, out[v][i]);
                else set_reg(index, out[v][i]);
            }
        }
    };
    const auto matrix_vector = [this](uint32_t reg_no, uint32_t v) {
        Vec out{};
        for (uint32_t i = 0; i < n_; ++i) out[i] = reg(matrix_index(reg_no, n_, v, i));
        return out;
    };
    const auto constant = [this](uint32_t prefix, uint32_t swz) {
        return apply((prefix & ~0xFFu) | swz | (0xFu << kConstShift), {}, 0u);
    };

    switch (op) {
    case 0: matrix_product(); return;
    case 1: transform(2u); return;
    case 2: transform(3u); return;
    case 3: transform(4u); return;
    case 4: {
        const uint32_t factor = reg(single_index(vt_));
        fill([&](uint32_t v, uint32_t ps, uint32_t pt) {
            const Vec a = apply(ps, matrix_vector(vs_, v), n_);
            const Vec b = apply(reorder(pt, 0u), {factor}, 1u);
            Vec out{};
            for (uint32_t i = 0; i < n_; ++i) out[i] = mul(a[i], b[i]);
            return out;
        });
        return;
    }
    case 5:
        if (n_ == 4u) quaternion_product();
        else if (n_ == 3u) cross_product();
        else store({});
        return;
    case 7: break;
    default: unknown();
    }

    if (((raw_ >> 21) & 3u) == 1u) {
        rotate();
        return;
    }
    switch ((raw_ >> 16) & 0x7Fu) {
    case 0:
        fill([&](uint32_t v, uint32_t ps, uint32_t) {
            return apply(ps, matrix_vector(vs_, v), n_);
        });
        break;
    case 3:
        fill([&](uint32_t v, uint32_t ps, uint32_t) { return constant(ps, 1u << (2u * v)); });
        break;
    case 6: fill([&](uint32_t, uint32_t ps, uint32_t) { return constant(ps, 0u); }); break;
    case 7: fill([&](uint32_t, uint32_t ps, uint32_t) { return constant(ps, 0x55u); }); break;
    default: unknown();
    }
}

void Unit::group_prefix() {
    switch ((raw_ >> 24) & 3u) {
    case 0: ctx_.vfpu.pfxs = raw_ & 0xFFFFFu; return;
    case 1: ctx_.vfpu.pfxt = raw_ & 0xFFFFFu; return;
    case 2: ctx_.vfpu.pfxd = raw_ & 0xFFFu; return;
    default: break;
    }
    const uint32_t imm = raw_ & 0xFFFFu;
    const uint32_t bits =
        (raw_ & 0x00800000u)
            ? half_to_float(imm)
            : to_bits(static_cast<float>(static_cast<int16_t>(imm)));
    write_lane(single_index(vt_), 0u, bits);
    end();
}

void Unit::coprocessor_move() {
    uint32_t& gpr = ctx_.r[(raw_ >> 16) & 31u];
    const bool control = (raw_ & 0x80u) != 0u;
    switch ((raw_ >> 21) & 31u) {
    case 3: gpr = control ? read_control(&ctx_, 128u + vd_) : reg(single_index(vd_)); break;
    case 7:
        if (control) write_control(&ctx_, 128u + vd_, gpr);
        else set_reg(single_index(vd_), gpr);
        break;
    default: unknown();
    }
    ctx_.r[0] = 0u;
}

void Unit::memory() {
    GuestMemory& mem = *ctx_.mem;
    const uint32_t address = ctx_.r[(raw_ >> 21) & 31u] +
                             static_cast<uint32_t>(static_cast<int32_t>(
                                 static_cast<int16_t>(raw_ & 0xFFFCu)));
    const uint32_t base = (raw_ >> 16) & 31u;
    const uint32_t single = single_index(base | ((raw_ & 3u) << 5));
    const uint32_t quad = base | ((raw_ & 1u) << 5);
    const uint32_t word = (address >> 2) & 3u;
    const uint32_t line = address & ~15u;
    const auto lane = [quad](uint32_t i) { return vector_index(quad, 4u, i); };
    switch (raw_ >> 26) {
    case 0x32: set_reg(single, mem.read_u32(address)); break;
    case 0x3A: mem.write_u32(address, reg(single)); break;
    case 0x36:
        for (uint32_t i = 0; i < 4u; ++i) set_reg(lane(i), mem.read_u32(line + 4u * i));
        break;
    case 0x3E:
        for (uint32_t i = 0; i < 4u; ++i) mem.write_u32(line + 4u * i, reg(lane(i)));
        break;
    case 0x35:
        if (raw_ & 2u) { // lvr.q: from the address to the end of its line
            for (uint32_t i = 0; i + word < 4u; ++i) {
                set_reg(lane(i), mem.read_u32(address + 4u * i));
            }
        } else { // lvl.q: from the start of the line to the address
            for (uint32_t i = 0; i <= word; ++i) {
                set_reg(lane(3u - i), mem.read_u32(address - 4u * i));
            }
        }
        break;
    default: // 0x3D
        if (raw_ & 2u) {
            for (uint32_t i = 0; i + word < 4u; ++i) mem.write_u32(address + 4u * i, reg(lane(i)));
        } else {
            for (uint32_t i = 0; i <= word; ++i) {
                mem.write_u32(address - 4u * i, reg(lane(3u - i)));
            }
        }
        break;
    }
}

void Unit::run() {
    switch (raw_ >> 26) {
    case 0x12: coprocessor_move(); return;
    case 0x32:
    case 0x35:
    case 0x36:
    case 0x3A:
    case 0x3D:
    case 0x3E: memory(); return;
    case 0x37: group_prefix(); return;
    case 0x3F: // vnop, vsync, vflush
        if ((raw_ >> 24) != 0xFFu) unknown();
        return;
    case 0x18: group_add(); break;
    case 0x19: group_mul(); break;
    case 0x1B: group_compare(); break;
    case 0x34: group_misc(); break;
    case 0x3C: group_matrix(); break;
    default: unknown();
    }
    end();
}

} // namespace

/// Infinities and NaNs behave as in ordinary addition.
float dot_special(const float* a, const float* b) {
    // As a constant, Visual C++ would turn it into another one.
    static volatile uint32_t nan_bits = kNan;
    int infinite = 0;
    for (size_t i = 0; i < 4; ++i) {
        const uint32_t x = to_bits(a[i]), y = to_bits(b[i]);
        if (is_nan(x) || is_nan(y) || (is_inf(x) && is_zero(y)) || (is_zero(x) && is_inf(y))) return to_float(nan_bits);
        if (!is_inf(x) && !is_inf(y)) continue;
        const int sign = ((x ^ y) & kSign) ? -1 : 1;
        if (infinite == -sign) return to_float(nan_bits);
        infinite = sign;
    }
    return to_float(infinite < 0 ? kInf | kSign : kInf);
}

uint32_t read_control(const CpuContext* ctx, uint32_t reg) {
    const VfpuControl& control = ctx->vfpu;
    switch (reg) {
    case 128: return control.pfxs;
    case 129: return control.pfxt;
    case 130: return control.pfxd;
    case 131: return control.cc;
    case 132: return control.inf4;
    case 135: return kRevision;
    default: break;
    }
    if (reg >= 136u && reg < 144u) return control.rcx[reg - 136u];
    return 0u;
}

void write_control(CpuContext* ctx, uint32_t reg, uint32_t value) {
    VfpuControl& control = ctx->vfpu;
    switch (reg) {
    case 128: control.pfxs = value & 0xFFFFFu; return;
    case 129: control.pfxt = value & 0xFFFFFu; return;
    case 130: control.pfxd = value & 0xFFFu; return;
    case 131: control.cc = value & 0x3Fu; return;
    case 132: control.inf4 = value; return;
    default: break;
    }
    if (reg >= 136u && reg < 144u) control.rcx[reg - 136u] = kOne | (value & 0xFFFFFu);
}

void execute(CpuContext* ctx, uint32_t raw) { Unit(ctx, raw).run(); }

} // namespace anypsp::vfpu
