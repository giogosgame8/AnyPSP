#include "mips/decoder.hpp"
#include "unit/test_framework.hpp"

void run_mips_decoder_tests() {
    using anypsp::mips::decode;
    using anypsp::mips::Op;

    // nop
    EXPECT_EQ(decode(0x00000000u).op, Op::Nop);

    // addiu $a0, $zero, 42
    const auto addiu = decode(0x2404002Au, 0x08900000u);
    EXPECT_EQ(addiu.op, Op::Addiu);
    EXPECT_EQ(addiu.rt, 4);
    EXPECT_EQ(addiu.simm, 42);

    // jr $ra
    const auto jr = decode(0x03E00008u);
    EXPECT_EQ(jr.op, Op::Jr);
    EXPECT_TRUE(jr.is_return);
    EXPECT_TRUE(jr.has_delay_slot);

    // jal 0x08900040
    const auto jal = decode(0x0E240010u, 0x08900000u);
    EXPECT_EQ(jal.op, Op::Jal);
    EXPECT_TRUE(jal.is_call);
    EXPECT_EQ(jal.branch_target(), 0x08900040u);

    // beql $t0, $t1, +2
    const auto beql = decode(0x51090002u, 0x08900000u);
    EXPECT_EQ(beql.op, Op::Beql);
    EXPECT_TRUE(beql.is_branch_likely);
    EXPECT_TRUE(beql.has_delay_slot);
    EXPECT_EQ(beql.branch_target(), 0x0890000Cu);

    // Allegrex wsbw / min / max
    EXPECT_EQ(decode(0x7C0410E0u).op, Op::Wsbw);
    EXPECT_EQ(decode(0x0085102Du).op, Op::Min);
    EXPECT_EQ(decode(0x0085102Cu).op, Op::Max);

    // VFPU prefix S (opcode 0x37, sub=0)
    const auto vpfxs = decode(0xDC000000u);
    EXPECT_EQ(vpfxs.op, Op::VfpuPfxs);
    EXPECT_TRUE(vpfxs.is_vfpu);

    // VFPU mfv / mtv / vcrsp.t / vtfm2.p / vtfm3.t / vtfm4.q
    EXPECT_EQ(decode(0x48600000u).op, Op::VfpuMfv);
    EXPECT_EQ(decode(0x48E00000u).op, Op::VfpuMtv);
    EXPECT_EQ(decode(0xF2808000u).op, Op::VfpuCrsp);
    EXPECT_EQ(decode(0xF0800080u).op, Op::VfpuTfm2);
    EXPECT_EQ(decode(0xF1008000u).op, Op::VfpuTfm3);
    EXPECT_EQ(decode(0xF1808080u).op, Op::VfpuTfm4);

    // Allegrex movz / movn / teq & COP1 FPU branch/compare/convert
    EXPECT_EQ(decode(0x0052180Au).op, Op::Movz);
    EXPECT_EQ(decode(0x0062200Bu).op, Op::Movn);
    EXPECT_EQ(decode(0x002001F4u).op, Op::Teq);
    EXPECT_EQ(decode(0x46800020u).op, Op::FpuCvtSW);
    EXPECT_EQ(decode(0x460039CDu).op, Op::FpuTruncWS);
    EXPECT_EQ(decode(0x460B4034u).op, Op::FpuCOltS);
    EXPECT_EQ(decode(0x460C4037u).op, Op::FpuCUleS);
    EXPECT_EQ(decode(0x45000002u).op, Op::FpuBc1f);
    EXPECT_EQ(decode(0x4501000Du).op, Op::FpuBc1t);

    // Allegrex mfic / mtic
    EXPECT_EQ(decode(0x70020024u).op, Op::Mfic);
    EXPECT_EQ(decode(0x70040026u).op, Op::Mtic);
}
