#include "mips/decoder.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/fpu.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/interpreter.hpp"
#include "runtime/vfpu.hpp"
#include "runtime/vfpu_fast.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <random>
#include <string>

// Instruction words assembled with the public PSP toolchain. Matrix 0 holds outputs,
// matrix 1 the first operand and matrix 2 the second. Columns are 4 floats in `vf`.

namespace {

using Row = std::array<float, 4>;

struct Vfpu {
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;

    Vfpu() { ctx.mem = &mem; }
    void set(uint32_t matrix, uint32_t column, Row v) {
        for (uint32_t i = 0; i < 4; ++i) ctx.vf[matrix * 16 + column * 4 + i] = v[i];
    }
    Row get(uint32_t matrix, uint32_t column) const {
        Row v{};
        for (uint32_t i = 0; i < 4; ++i) v[i] = ctx.vf[matrix * 16 + column * 4 + i];
        return v;
    }
    uint32_t bits(uint32_t index) const { return std::bit_cast<uint32_t>(ctx.vf[index]); }
    Vfpu& run(uint32_t raw) {
        anypsp::interpret_one(&ctx, raw, 0x08900000u);
        return *this;
    }
};

void addressing_tests() {
    using anypsp::vfpu::matrix_index;
    using anypsp::vfpu::vector_index;
    EXPECT_EQ(vector_index(0x00, 4, 2), 2u);       // C000.z
    EXPECT_EQ(vector_index(0x20, 4, 2), 8u);       // R000.z is column 2
    EXPECT_EQ(vector_index(0x41, 2, 0), 6u);       // C012.x
    EXPECT_EQ(vector_index(0x40, 3, 0), 1u);       // C001.x
    EXPECT_EQ(vector_index(0x25, 4, 3), 16u + 13u); // R101.w
    EXPECT_EQ(matrix_index(0x04, 4, 1, 2), 16u + 6u);
    EXPECT_EQ(matrix_index(0x24, 4, 1, 2), 16u + 9u); // transposed
}

void arithmetic_tests() {
    Vfpu v;
    v.set(1, 0, {1, 2, 3, 4});
    v.set(2, 0, {10, 20, 30, 40});
    EXPECT_TRUE((v.run(0x60088480u).get(0, 0) == Row{11, 22, 33, 44})); // vadd.q C000,C100,C200
    EXPECT_EQ(v.run(0x64888480u).ctx.vf[0], 300.0f);                    // vdot.q
    EXPECT_EQ(v.run(0x66088480u).ctx.vf[0], 180.0f);                    // vhdp.q
    v.set(2, 0, {4, 6, 5, 0});
    v.run(0xF2888400u); // vcrsp.t
    EXPECT_EQ(v.ctx.vf[0], -8.0f);
    EXPECT_EQ(v.ctx.vf[1], 7.0f);
    EXPECT_EQ(v.ctx.vf[2], -2.0f);
    v.set(1, 0, {0, 0, 0, 1}); // the identity quaternion
    v.set(2, 0, {1, 2, 3, 4});
    EXPECT_TRUE((v.run(0xF2888480u).get(0, 0) == Row{1, 2, 3, 4})); // vqmul.q
    v.set(1, 0, {3, -1, 2, 5});
    EXPECT_TRUE((v.run(0xD0408480u).get(0, 0) == Row{-1, 3, 2, 5}));    // vsrt1.q
    EXPECT_TRUE((v.run(0xD04A8480u).get(0, 0) == Row{1, -1, 1, 1}));    // vsgn.q
    EXPECT_TRUE((v.run(0xD0048480u).get(0, 0) == Row{1, 0, 1, 1}));     // vsat0.q
    EXPECT_TRUE((v.run(0xD0058480u).get(0, 0) == Row{1, -1, 1, 1}));    // vsat1.q
    v.run(0xD0698080u); // vcst.q C000, VFPU_PI
    EXPECT_EQ(v.bits(3), 0x40490FDBu);
    v.ctx.vf[16] = 0.25f;
    v.run(0xD0450480u); // vsocp.p
    EXPECT_EQ(v.ctx.vf[0], 0.75f);
    EXPECT_EQ(v.ctx.vf[1], 0.25f);
}

void prefix_tests() {
    Vfpu v;
    v.set(1, 0, {1, 2, 3, 4});
    v.set(2, 0, {10, 20, 30, 40});
    v.run(0xDC0F00B1u); // vpfxs -y,-x,-w,-z
    v.run(0xDE000A31u); // vpfxd 0:1, m, -1:1, m
    v.set(0, 0, {7, 7, 7, 7});
    EXPECT_TRUE((v.run(0x60088480u).get(0, 0) == Row{1, 7, 1, 7}));
    // The prefixes applied once.
    EXPECT_EQ(v.ctx.vfpu.pfxs, 0xE4u);
    EXPECT_EQ(v.ctx.vfpu.pfxd, 0u);
    // A swizzle past the end of the vector gives zero.
    v.run(0xDC0000E5u).run(0x60080400u); // vpfxs y,... ; vadd.s
    EXPECT_EQ(v.ctx.vf[0], 0.0f);
    // Loads and coprocessor moves leave them pending.
    v.run(0xDD00F40Du).ctx.r[4] = 0x08900000u;
    v.run(0xD4800000u); // lvl.q
    v.run(0x48640081u); // mfvc $4, $129
    EXPECT_EQ(v.ctx.r[4], 0xF40Du);
}

void matrix_tests() {
    Vfpu v;
    for (uint32_t c = 0; c < 4; ++c) {
        for (uint32_t r = 0; r < 4; ++r) {
            v.ctx.vf[16 + c * 4 + r] = static_cast<float>(1 + c * 4 + r);
            v.ctx.vf[32 + c * 4 + r] = c == r ? 2.0f : 0.0f;
        }
    }
    v.run(0xF008A480u); // vmmul.q M000, M100, M200 (the first matrix is encoded transposed)
    EXPECT_TRUE((v.get(0, 1) == Row{10, 12, 14, 16}));
    v.set(2, 0, {1, 1, 1, 1});
    v.run(0xF1888480u); // vtfm4.q
    EXPECT_TRUE((v.get(0, 0) == Row{10, 26, 42, 58}));
    v.set(2, 0, {1, 1, 1, 0});
    v.run(0xF1888400u); // vhtfm4.q: the last element counts as 1
    EXPECT_TRUE((v.get(0, 0) == Row{10, 26, 42, 58}));
    v.ctx.vf.fill(9.0f);
    v.run(0xF3838000u); // vmidt.t
    EXPECT_TRUE((v.get(0, 1) == Row{0, 1, 0, 9}));
    v.ctx.vf[16] = 1.0f;
    v.run(0xF3A48400u); // vrot.t C000, S100, [c,s,0]
    EXPECT_EQ(v.bits(0), 0x80000000u); // cos of a quarter turn is negative zero
    EXPECT_EQ(v.ctx.vf[1], 1.0f);
    EXPECT_EQ(v.ctx.vf[2], 0.0f);
}

void conversion_tests() {
    Vfpu v;
    v.set(1, 0, {1.5f, -1.5f, 1e20f, NAN});
    v.run(0xD2248480u); // vf2iz.q C000, C100, 4
    EXPECT_EQ(v.bits(0), 24u);
    EXPECT_EQ(v.bits(1), static_cast<uint32_t>(-24));
    EXPECT_EQ(v.bits(2), 0x7FFFFFFFu);
    EXPECT_EQ(v.bits(3), 0x7FFFFFFFu);
    v.ctx.vf[16] = std::bit_cast<float>(-24);
    EXPECT_EQ(v.run(0xD2848480u).ctx.vf[0], -1.5f); // vi2f.q C000, C100, 4
    v.set(1, 0, {1.0f, -2.0f, 65536.0f, 0.5f});
    v.run(0xD0328480u); // vf2h.q
    EXPECT_EQ(v.bits(0), 0xC0003C00u);
    EXPECT_EQ(v.bits(1), 0x38007C00u);
    v.ctx.vf[16] = v.ctx.vf[0];
    v.ctx.vf[17] = v.ctx.vf[1];
    v.run(0xD0330480u); // vh2f.p
    EXPECT_EQ(v.ctx.vf[1], -2.0f);
    EXPECT_EQ(v.ctx.vf[3], 0.5f);
    for (uint32_t i = 0; i < 4; ++i) v.ctx.vf[16 + i] = std::bit_cast<float>(0x01010101u << (i * 2));
    v.run(0xD03C8480u); // vi2uc.q
    EXPECT_EQ(v.bits(0), 0x80200802u);
    v.ctx.vf[16] = std::bit_cast<float>(0xFF0000FFu); // red
    v.ctx.vf[17] = std::bit_cast<float>(0xFF00FF00u); // green
    v.run(0xD05B8480u); // vt5650.q
    EXPECT_EQ(v.bits(0), 0x07E0001Fu);
}

void compare_tests() {
    Vfpu v;
    v.ctx.vfpu.cc = 0;
    v.set(1, 0, {1, 2, NAN, 4});
    v.set(2, 0, {1, 3, 3, 3});
    v.run(0x6C088481u); // vcmp.q EQ
    EXPECT_EQ(v.ctx.vfpu.cc, 0x11u);
    v.run(0x6C088487u); // vcmp.q GT
    EXPECT_EQ(v.ctx.vfpu.cc, 0x18u);
    v.set(0, 0, {0, 0, 0, 0});
    v.run(0xD2A68480u); // vcmovt.q C000, C100, 6: by lane
    EXPECT_TRUE((v.get(0, 0) == Row{0, 0, 0, 4}));

    // addiu $2,$0,1 ; bvtl 3,+3 ; addiu $2,$2,2 ; addiu $2,$2,4 ; (skipped) ; jr $ra ; nop
    constexpr uint32_t base = 0x08910000u;
    const std::array<uint32_t, 7> code{0x24020001u, 0x490F0003u, 0x24420002u, 0x24420004u,
                                       0x24420008u, 0x03E00008u, 0x00000000u};
    v.mem.write_block(base, code.data(), sizeof(code));
    anypsp::run_interpreter(&v.ctx, base, 100);
    EXPECT_EQ(v.ctx.r[2], 3u); // taken, with its delay slot
    v.ctx.vfpu.cc = 0;
    anypsp::run_interpreter(&v.ctx, base, 100);
    EXPECT_EQ(v.ctx.r[2], 13u); // not taken: the likely form skips the delay slot
    const auto branch = anypsp::mips::decode(code[1], base + 4);
    EXPECT_TRUE(branch.has_delay_slot && branch.is_branch_likely);
    EXPECT_EQ(branch.branch_target(), base + 20u);
}

void memory_tests() {
    Vfpu v;
    constexpr uint32_t base = 0x08920000u;
    for (uint32_t i = 0; i < 8; ++i) v.mem.write_u32(base + 4 * i, 0x100u + i);
    // An unaligned load: lvl.q at address + 12 and lvr.q at the address.
    v.ctx.r[4] = base + 4 + 12;
    v.run(0xD4800000u);
    v.ctx.r[4] = base + 4;
    v.run(0xD4800002u);
    for (uint32_t i = 0; i < 4; ++i) EXPECT_EQ(v.bits(i), 0x101u + i);
}

void random_tests() {
    Vfpu v;
    v.ctx.vf[0] = std::bit_cast<float>(1u);
    v.run(0xD0200000u); // vrnds.s S000
    EXPECT_EQ(v.ctx.vfpu.rcx[0], 0x3F810001u);
    v.run(0xD0210000u); // vrndi.s S000
    EXPECT_EQ(v.bits(0), 0x00052DF3u);
    v.run(0xD0210000u);
    EXPECT_EQ(v.bits(0), 0x20618A01u);
}

void scalar_function_tests() {
    Vfpu v;
    const auto check = [&v](uint32_t raw, float input, double expected) {
        v.ctx.vf[0] = input;
        v.run(raw);
        EXPECT_TRUE(std::fabs(v.ctx.vf[0] - expected) <= std::fabs(expected) * 0x1p-20);
    };
    check(0xD0100000u, 3.0f, 1.0 / 3.0);         // vrcp.s
    check(0xD0110000u, 2.0f, std::sqrt(0.5));    // vrsq.s
    check(0xD0120000u, 2.5f, -std::sqrt(0.5));   // vsin.s, in quarter turns
    check(0xD0130000u, -0.5f, std::sqrt(0.5));   // vcos.s
    check(0xD0140000u, 1.5f, std::exp2(1.5));    // vexp2.s
    check(0xD0150000u, 10.0f, std::log2(10.0));  // vlog2.s
    check(0xD0170000u, 0.5f, 1.0 / 3.0);         // vasin.s
}

void decoder_tests() {
    using anypsp::mips::vfpu_mnemonic;
    EXPECT_EQ(std::string(vfpu_mnemonic(0xF1888400u)), "vhtfm4");
    EXPECT_EQ(std::string(vfpu_mnemonic(0xD2848480u)), "vi2f");
    EXPECT_EQ(std::string(vfpu_mnemonic(0xFFFF040Du)), "vflush");
    EXPECT_TRUE(vfpu_mnemonic(0x61800000u) == nullptr);
    EXPECT_EQ(anypsp::mips::decode(0x61800000u).op, anypsp::mips::Op::Unknown);

    // Every instruction with a name runs, in all four sizes.
    Vfpu v;
    v.ctx.r[1] = 0x08900000u;
    uint32_t failed = 0;
    for (const uint32_t opcode : {0x18u, 0x19u, 0x1Bu, 0x32u, 0x34u, 0x35u, 0x36u, 0x37u, 0x3Au, 0x3Cu, 0x3Du, 0x3Eu}) {
        for (uint32_t field = 0; field < 0x400u; ++field) {
            const bool memory = opcode == 0x32u || opcode == 0x35u || opcode == 0x36u || opcode >= 0x3Au;
            if (memory && opcode != 0x3Cu && field >= 2u) break;
            for (uint32_t size = 0; size < 4u; ++size) {
                uint32_t raw = (opcode << 26) | (field << 16) | ((size & 1u) << 7) | ((size & 2u) << 14);
                if (memory && opcode != 0x3Cu) raw = (opcode << 26) | (1u << 21) | (field << 1);
                if (vfpu_mnemonic(raw) == nullptr) continue;
                try {
                    v.run(raw);
                } catch (const std::exception&) {
                    ++failed;
                }
            }
        }
    }
    EXPECT_EQ(failed, 0u);
}

void fpu_tests() {
    using anypsp::FpuOp;
    anypsp::CpuContext ctx;
    const auto bits = [](float v) { return std::bit_cast<uint32_t>(v); };
    const auto real = [](uint32_t v) { return std::bit_cast<float>(v); };
    EXPECT_EQ(bits(anypsp::fpu_div(&ctx, 0.0f, 0.0f)), anypsp::FPU_NAN);
    // 1 + 2^-24 is halfway between two values.
    const float tiny = real(0x33800000u);
    const std::array<uint32_t, 4> expected{0x3F800000u, 0x3F800000u, 0x3F800001u, 0x3F800000u};
    for (uint32_t mode = 0; mode < 4; ++mode) {
        ctx.fcr31 = mode;
        EXPECT_EQ(bits(anypsp::fpu_add(&ctx, 1.0f, tiny)), expected[mode]);
    }
    ctx.fcr31 = 0;
    (void)anypsp::fpu_exact(&ctx, FpuOp::Sqrt, -1.0f);
    EXPECT_EQ(ctx.fcr31, 0x00010040u); // invalid
    (void)anypsp::fpu_exact(&ctx, FpuOp::Mul, 1.0f, 1.0f);
    EXPECT_EQ(ctx.fcr31, 0x00000040u); // the cause goes away, the flag stays
    ctx.fcr31 = anypsp::FPU_FLUSH_BIT;
    EXPECT_EQ(bits(anypsp::fpu_mul(&ctx, real(0x00800000u), 0.5f)), 0u);
    EXPECT_TRUE(anypsp::fpu_compare(3, NAN, 1.0f));  // c.ueq
    EXPECT_TRUE(!anypsp::fpu_compare(6, NAN, 1.0f)); // c.ole
    EXPECT_TRUE(anypsp::fpu_compare(6, 1.0f, 1.0f));

    anypsp::cpu_div(&ctx, static_cast<uint32_t>(-5), 0);
    EXPECT_EQ(ctx.lo, 1u);
    EXPECT_EQ(ctx.hi, static_cast<uint32_t>(-5));
    anypsp::cpu_divu(&ctx, 5, 0);
    EXPECT_EQ(ctx.lo, 0xFFFFu);
    EXPECT_EQ(anypsp::mips::decode(0x00641042u).op, anypsp::mips::Op::Rotr); // rs = 3
}

uint32_t random_number(std::mt19937& random) {
    static constexpr uint32_t kSpecial[] = {0, 0x80000000, 0x7F800000, 0xFF800000, 0x7F800001, 0xFFC12345, 1,
                                            0x807FFFFF, 0x00800000, 0x7F7FFFFF, 0x3F800000};
    const auto bits = static_cast<uint32_t>(random()), kind = static_cast<uint32_t>(random() % 16u);
    if (kind == 0u) return kSpecial[bits % std::size(kSpecial)];
    const auto spread = static_cast<uint32_t>(random());
    const uint32_t exponent = kind == 1u ? 1u + spread % 3u : kind == 2u ? 60u + spread % 8u
                              : kind == 3u ? 188u + spread % 8u : 115u + spread % 24u;
    return (bits & 0x807FFFFFu) | (exponent << 23);
}

float random_factor(std::mt19937& random) {
    // The generator returns 64 bits on some systems.
    const auto bits = static_cast<uint32_t>(random()), exponent = 110u + static_cast<uint32_t>(random() % 40u);
    return std::bit_cast<float>((bits & 0x807FFFFFu) | (exponent << 23));
}

/// The sum of four products step by step, as an independent check of the fast version.
uint32_t slow_dot(const std::array<float, 4>& a, const std::array<float, 4>& b) {
    std::array<int, 4> exponents;
    for (size_t i = 0; i < 4; ++i) exponents[i] = std::ilogb(a[i]) + std::ilogb(b[i]);
    const int top = *std::max_element(exponents.begin(), exponents.end());
    double sum = 0.0;
    for (size_t i = 0; i < 4; ++i) {
        // 23 bits behind the point and two more, where the last one stands for all that is lost.
        const double exact = std::ldexp(std::fabs(static_cast<double>(a[i]) * static_cast<double>(b[i])), 25 - exponents[i]);
        double kept = std::trunc(exact);
        if (kept != exact && std::fmod(kept, 2.0) == 0.0) kept += 1.0;
        kept = std::trunc(std::ldexp(kept, exponents[i] - top));
        sum += std::signbit(a[i]) == std::signbit(b[i]) ? kept : -kept;
    }
    const double value = std::ldexp(std::trunc(std::fabs(sum) / 4.0), top - 23);
    const auto bits = std::bit_cast<uint32_t>(static_cast<float>(value)); // rounds to the nearest one
    return (sum < 0.0 ? 0x80000000u : 0u) | ((bits & 0x7F800000u) == 0u ? 0u : bits);
}

template <uint32_t Raw> void compare_with_executor(std::mt19937& random) {
    const auto a = std::make_unique<anypsp::CpuContext>(), b = std::make_unique<anypsp::CpuContext>();
    bool same = true;
    for (int i = 0; i < 50; ++i) {
        for (float& v : a->vf) v = std::bit_cast<float>(random_number(random));
        if (i % 8 == 0) a->vfpu.pfxs = static_cast<uint32_t>(random() & 0xFFFFFu); // the next instruction sets it back
        b->vf = a->vf;
        b->vfpu = a->vfpu;
        anypsp::vfpu::execute(a.get(), Raw);
        anypsp::vfpu::run<Raw>(b.get());
        same = same && std::memcmp(a->vf.data(), b->vf.data(), sizeof(a->vf)) == 0 && a->vfpu.pfxs == b->vfpu.pfxs;
    }
    EXPECT_TRUE(same);
}
template <uint32_t... Raw> void compare_all(std::mt19937& random) { (compare_with_executor<Raw>(random), ...); }

/// Recompiled programs run the most common instructions without the executor.
void fast_tests() {
    std::mt19937 random(3);
    // Every kind and size, with random registers.
    compare_all<
        0x60737773, 0x60B02F79, 0x642F1872, 0x64CD2417, 0x650A6573, 0x66280310, 0xD0000F09, 0xD001303D,
        0xD0020776, 0xD0065370, 0xD007323B, 0xF04B7F01, 0xF0957547, 0xF1681541, 0xF1D03A49, 0xF207111B,
        0xF2E61B4A, 0xF3801104, 0x600036B5, 0x608D78E0, 0x64656B92, 0x64B245D6, 0x65164FD5, 0x6603689E,
        0xD00022BF, 0xD0011982, 0xD0020FF7, 0xD0067CAD, 0xD00730F2, 0xF03021EB, 0xF0E21DE5, 0xF16B3680,
        0xF1C54D85, 0xF2352FE4, 0xF2990AA5, 0xF38071C2, 0x6002D44B, 0x60E29213, 0x6417B53E, 0x6483DE5F,
        0x6574A07B, 0x6622E22E, 0xD000A74F, 0xD001BA3F, 0xD002B028, 0xD006B263, 0xD007FB14, 0xF06B8C1A,
        0xF09B8941, 0xF13DE441, 0xF1EBFD4B, 0xF22C9120, 0xF2BAFA12, 0xF380B634, 0x600491C4, 0x60E9F2BF,
        0x640F8BAD, 0x64C8DEA1, 0x6517DCA3, 0x6673D4A3, 0xD0008884, 0xD001F9DB, 0xD002CF88, 0xD0068593,
        0xD007FB91, 0xF04FD1A2, 0xF09293F3, 0xF15E8BA1, 0xF1D7DA95, 0xF27993EA, 0xF287FF83, 0xF380E183>(random);

    for (int i = 0; i < 2000; ++i) {
        std::array<float, 4> a, b;
        for (size_t k = 0; k < 4; ++k) {
            a[k] = random_factor(random);
            b[k] = random_factor(random);
        }
        if (i % 4 == 0) b[2] = -a[0] * b[0] / a[2]; // nearly cancels
        Vfpu v;
        v.set(1, 0, a);
        v.set(2, 0, b);
        anypsp::vfpu::run<0x64888480u>(&v.ctx); // vdot.q S000, C100, C200
        EXPECT_EQ(std::bit_cast<uint32_t>(v.ctx.vf[0]), slow_dot(a, b));
    }

    // Functions of one number, as a PSP gives them: each one with an input and its result.
    static constexpr std::array<std::array<uint32_t, 3>, 11> kKnown{{
        {0xD0100000u, 0x3EAAAAABu, 0x403FFFFCu}, // vrcp
        {0xD0110000u, 0x40000000u, 0x3F3504F0u}, // vrsq
        {0xD0110000u, 0x3EAAAAABu, 0x3FDDB3D8u},
        {0xD0120000u, 0x3EAAAAABu, 0x3EFFFFF8u}, // vsin
        {0xD0120000u, 0x3E2AAAABu, 0x3E8483E8u},
        {0xD0130000u, 0x40490FDBu, 0x3E61E0D0u}, // vcos
        {0xD0140000u, 0xBF800000u, 0x3EFFFFFCu}, // vexp2
        {0xD0150000u, 0x3EAAAAABu, 0xBFCAE000u}, // vlog2
        {0xD0150000u, 0x40490FDBu, 0x3FD36438u},
        {0xD0160000u, 0x40490FDBu, 0x3FE2DFC0u}, // vsqrt
        {0xD0170000u, 0x3F000000u, 0x3EAAAAA8u}, // vasin
    }};
    for (const auto& [instruction, input, expected] : kKnown) {
        Vfpu one;
        one.ctx.vf[0] = std::bit_cast<float>(input);
        anypsp::vfpu::execute(&one.ctx, instruction);
        EXPECT_EQ(std::bit_cast<uint32_t>(one.ctx.vf[0]), expected);
    }

    Vfpu v;
    v.ctx.r[8] = 0x08900010u;
    v.set(1, 1, {1, 2, 3, 4});
    anypsp::vfpu::run<0xF9050010u>(&v.ctx); // sv.q C110, 16(t0)
    EXPECT_EQ(v.mem.read_u32(0x08900028u), 0x40400000u);
    anypsp::vfpu::run<0xD9000010u>(&v.ctx); // lv.q C000, 16(t0)
    EXPECT_TRUE(v.ctx.vf[0] == 1.0f && v.ctx.vf[3] == 4.0f);
    v.ctx.r[8] = 0x04000000u; // video memory takes the other way
    anypsp::vfpu::run<0xF9050010u>(&v.ctx);
    EXPECT_EQ(v.mem.read_u32(0x0400001Cu), 0x40800000u);
}

} // namespace

void run_vfpu_tests() {
    addressing_tests();
    arithmetic_tests();
    prefix_tests();
    matrix_tests();
    conversion_tests();
    compare_tests();
    memory_tests();
    fast_tests();
    random_tests();
    scalar_function_tests();
    decoder_tests();
    fpu_tests();
}
