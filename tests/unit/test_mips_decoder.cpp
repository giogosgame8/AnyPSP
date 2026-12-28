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
    EXPECT_EQ(decode(0x460B4034u).op, Op::FpuCompareS);
    EXPECT_EQ(decode(0x460C4037u).op, Op::FpuCompareS);
    EXPECT_EQ(decode(0x45000002u).op, Op::FpuBc1f);
    EXPECT_EQ(decode(0x4501000Du).op, Op::FpuBc1t);

    // Allegrex mfic / mtic
    EXPECT_EQ(decode(0x70020024u).op, Op::Mfic);
    EXPECT_EQ(decode(0x70040026u).op, Op::Mtic);

    // MIPS atomic ll (opcode 0x30) / sc (opcode 0x38)
    {
        // ll $t0, 16($t1): opcode=0x30, rs=9, rt=8, imm=16
        const auto ll = decode(0xC1280010u, 0x08900000u);
        EXPECT_EQ(ll.op, Op::Ll);
        EXPECT_EQ(ll.opcode, 0x30);
        EXPECT_EQ(ll.rs, 9);
        EXPECT_EQ(ll.rt, 8);
        EXPECT_EQ(ll.simm, 16);
        EXPECT_TRUE(!ll.is_vfpu && !ll.is_fpu && !ll.has_delay_slot);

        // sc $t0, 16($t1): opcode=0x38, rs=9, rt=8, imm=16
        const auto sc = decode(0xE1280010u, 0x08900000u);
        EXPECT_EQ(sc.op, Op::Sc);
        EXPECT_EQ(sc.opcode, 0x38);
        EXPECT_EQ(sc.rs, 9);
        EXPECT_EQ(sc.rt, 8);
        EXPECT_EQ(sc.simm, 16);

        // Negative offsets sign-extend: ll / sc $t0, -4($t1)
        const auto ll_neg = decode(0xC128FFFCu);
        EXPECT_EQ(ll_neg.op, Op::Ll);
        EXPECT_EQ(ll_neg.rs, 9);
        EXPECT_EQ(ll_neg.rt, 8);
        EXPECT_EQ(ll_neg.simm, -4);
        const auto sc_neg = decode(0xE128FFFCu);
        EXPECT_EQ(sc_neg.op, Op::Sc);
        EXPECT_EQ(sc_neg.simm, -4);
    }

    // VFPU lv.s (opcode 0x32): vt splits across bits 16..20 (low 5) and bits 0..1 (high 2)
    {
        // lv.s S411 (vt=0x25), 16($t1): low 5 bits = 5, high 2 bits = 1, rs=9, imm=16
        // raw = (0x32 << 26) | (9 << 21) | (5 << 16) | (1 << 0) | 16 = 0xC9250011
        const auto lvs = decode(0xC9250011u, 0x08900000u);
        EXPECT_EQ(lvs.op, Op::VfpuLvs);
        EXPECT_TRUE(lvs.is_vfpu);
        EXPECT_EQ(lvs.opcode, 0x32);
        EXPECT_EQ(lvs.rs, 9);
        EXPECT_EQ(lvs.vfpu_vt, 0x25);
        EXPECT_EQ(lvs.simm, 16);

        // lv.s S000, -8($t1): vt=0, rs=9, offset 0xFFF8 sign-extends to -8
        const auto lvs_neg = decode(0xC920FFF8u);
        EXPECT_EQ(lvs_neg.op, Op::VfpuLvs);
        EXPECT_TRUE(lvs_neg.is_vfpu);
        EXPECT_EQ(lvs_neg.rs, 9);
        EXPECT_EQ(lvs_neg.vfpu_vt, 0);
        EXPECT_EQ(lvs_neg.simm, -8);
    }

    // VFPU svl.q / svr.q (opcode 0x3D): vt splits like lv.s; raw bit 1 selects svr.q
    {
        // svl.q S000, 16($t1): vt=0 (bit 1 clear -> left), rs=9, offset=16
        // raw = (0x3D << 26) | (9 << 21) | 16 = 0xF5200010
        const auto svl = decode(0xF5200010u, 0x08900000u);
        EXPECT_EQ(svl.op, Op::VfpuSvrq);
        EXPECT_TRUE(svl.is_vfpu);
        EXPECT_EQ(svl.opcode, 0x3D);
        EXPECT_EQ(svl.rs, 9);
        EXPECT_EQ(svl.vfpu_vt, 0);
        EXPECT_EQ(svl.simm, 16);
        EXPECT_EQ(svl.raw & 0x2u, 0u);

        // svr.q S420 (vt=0x40), 4($t1): low 5 bits = 0, high 2 bits = 2 -> raw bit 1 set
        // raw = (0x3D << 26) | (9 << 21) | (2 << 0) | 4 = 0xF5200006
        const auto svr = decode(0xF5200006u, 0x08900000u);
        EXPECT_EQ(svr.op, Op::VfpuSvrq);
        EXPECT_TRUE(svr.is_vfpu);
        EXPECT_EQ(svr.rs, 9);
        EXPECT_EQ(svr.vfpu_vt, 0x40);
        EXPECT_EQ(svr.simm, 4);
        EXPECT_EQ(svr.raw & 0x2u, 2u);

        // svr.q S410 (vt=0x41), 8($t1): low 5 bits = 1, high 2 bits = 2 -> raw low = (1<<16)|8|2
        // raw = (0x3D << 26) | (9 << 21) | (1 << 16) | 0x000A = 0xF521000A
        const auto svr_hi = decode(0xF521000Au, 0x08900000u);
        EXPECT_EQ(svr_hi.op, Op::VfpuSvrq);
        EXPECT_EQ(svr_hi.vfpu_vt, 0x41);
        EXPECT_EQ(svr_hi.simm, 8);
    }
}
