#include "mips/decoder.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/fpu.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/interpreter.hpp"
#include "runtime/vfpu.hpp"
#include "unit/test_framework.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <exception>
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

} // namespace

void run_vfpu_tests() {
    addressing_tests();
    arithmetic_tests();
    prefix_tests();
    matrix_tests();
    conversion_tests();
    compare_tests();
    memory_tests();
    random_tests();
    scalar_function_tests();
    decoder_tests();
    fpu_tests();
}
