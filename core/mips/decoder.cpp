#include "mips/decoder.hpp"

#include <iomanip>
#include <sstream>

namespace anypsp::mips {

const char* gpr_name(uint8_t reg) {
    static constexpr const char* kNames[32] = {
        "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
        "t0",   "t1", "t2", "t3", "t4", "t5", "t6", "t7",
        "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7",
        "t8",   "t9", "k0", "k1", "gp", "sp", "fp", "ra",
    };
    return (reg < 32) ? kNames[reg] : "??";
}

const char* op_name(Op op) {
    switch (op) {
    case Op::Nop: return "nop";
    case Op::Add: return "add";
    case Op::Addu: return "addu";
    case Op::Addi: return "addi";
    case Op::Addiu: return "addiu";
    case Op::Sub: return "sub";
    case Op::Subu: return "subu";
    case Op::And: return "and";
    case Op::Andi: return "andi";
    case Op::Or: return "or";
    case Op::Ori: return "ori";
    case Op::Xor: return "xor";
    case Op::Xori: return "xori";
    case Op::Nor: return "nor";
    case Op::Slt: return "slt";
    case Op::Sltu: return "sltu";
    case Op::Slti: return "slti";
    case Op::Sltiu: return "sltiu";
    case Op::Lui: return "lui";
    case Op::Sll: return "sll";
    case Op::Srl: return "srl";
    case Op::Sra: return "sra";
    case Op::Sllv: return "sllv";
    case Op::Srlv: return "srlv";
    case Op::Srav: return "srav";
    case Op::Rotr: return "rotr";
    case Op::Rotrv: return "rotrv";
    case Op::Mult: return "mult";
    case Op::Multu: return "multu";
    case Op::Div: return "div";
    case Op::Divu: return "divu";
    case Op::Madd: return "madd";
    case Op::Maddu: return "maddu";
    case Op::Msub: return "msub";
    case Op::Msubu: return "msubu";
    case Op::Mfhi: return "mfhi";
    case Op::Mthi: return "mthi";
    case Op::Mflo: return "mflo";
    case Op::Mtlo: return "mtlo";
    case Op::Lb: return "lb";
    case Op::Lbu: return "lbu";
    case Op::Lh: return "lh";
    case Op::Lhu: return "lhu";
    case Op::Lw: return "lw";
    case Op::Lwl: return "lwl";
    case Op::Lwr: return "lwr";
    case Op::Sb: return "sb";
    case Op::Sh: return "sh";
    case Op::Sw: return "sw";
    case Op::Swl: return "swl";
    case Op::Swr: return "swr";
    case Op::Ll: return "ll";
    case Op::Sc: return "sc";
    case Op::Beq: return "beq";
    case Op::Bne: return "bne";
    case Op::Blez: return "blez";
    case Op::Bgtz: return "bgtz";
    case Op::Bltz: return "bltz";
    case Op::Bgez: return "bgez";
    case Op::Bltzal: return "bltzal";
    case Op::Bgezal: return "bgezal";
    case Op::Beql: return "beql";
    case Op::Bnel: return "bnel";
    case Op::Blezl: return "blezl";
    case Op::Bgtzl: return "bgtzl";
    case Op::Bltzl: return "bltzl";
    case Op::Bgezl: return "bgezl";
    case Op::Bltzall: return "bltzall";
    case Op::Bgezall: return "bgezall";
    case Op::J: return "j";
    case Op::Jal: return "jal";
    case Op::Jr: return "jr";
    case Op::Jalr: return "jalr";
    case Op::Syscall: return "syscall";
    case Op::Break: return "break";
    case Op::Sync: return "sync";
    case Op::Cache: return "cache";
    case Op::Movz: return "movz";
    case Op::Movn: return "movn";
    case Op::Teq: return "teq";
    case Op::Clz: return "clz";
    case Op::Clo: return "clo";
    case Op::Min: return "min";
    case Op::Max: return "max";
    case Op::Ext: return "ext";
    case Op::Ins: return "ins";
    case Op::Wsbh: return "wsbh";
    case Op::Wsbw: return "wsbw";
    case Op::Seb: return "seb";
    case Op::Seh: return "seh";
    case Op::Bitrev: return "bitrev";
    case Op::Mfic: return "mfic";
    case Op::Mtic: return "mtic";
    case Op::FpuMfc1: return "mfc1";
    case Op::FpuMtc1: return "mtc1";
    case Op::FpuCfc1: return "cfc1";
    case Op::FpuCtc1: return "ctc1";
    case Op::FpuAddS: return "add.s";
    case Op::FpuSubS: return "sub.s";
    case Op::FpuMulS: return "mul.s";
    case Op::FpuDivS: return "div.s";
    case Op::FpuSqrtS: return "sqrt.s";
    case Op::FpuAbsS: return "abs.s";
    case Op::FpuMovS: return "mov.s";
    case Op::FpuNegS: return "neg.s";
    case Op::FpuLwc1: return "lwc1";
    case Op::FpuSwc1: return "swc1";
    case Op::FpuCvtSW: return "cvt.s.w";
    case Op::FpuCvtWS: return "cvt.w.s";
    case Op::FpuTruncWS: return "trunc.w.s";
    case Op::FpuRoundWS: return "round.w.s";
    case Op::FpuCeilWS: return "ceil.w.s";
    case Op::FpuFloorWS: return "floor.w.s";
    case Op::FpuCompareS: return "c.cond.s";
    case Op::FpuBc1f: return "bc1f";
    case Op::FpuBc1t: return "bc1t";
    case Op::FpuBc1fl: return "bc1fl";
    case Op::FpuBc1tl: return "bc1tl";
    case Op::VfpuPfxs: return "vpfxs";
    case Op::VfpuPfxt: return "vpfxt";
    case Op::VfpuPfxd: return "vpfxd";
    case Op::VfpuAdd: return "vadd";
    case Op::VfpuSub: return "vsub";
    case Op::VfpuMul: return "vmul";
    case Op::VfpuDiv: return "vdiv";
    case Op::VfpuDot: return "vdot";
    case Op::VfpuMov: return "vmov";
    case Op::VfpuAbs: return "vabs";
    case Op::VfpuNeg: return "vneg";
    case Op::VfpuZero: return "vzero";
    case Op::VfpuOne: return "vone";
    case Op::VfpuRcp: return "vrcp";
    case Op::VfpuRsq: return "vrsq";
    case Op::VfpuSin: return "vsin";
    case Op::VfpuCos: return "vcos";
    case Op::VfpuSqrt: return "vsqrt";
    case Op::VfpuScl: return "vscl";
    case Op::VfpuMmov: return "vmmov";
    case Op::VfpuMidt: return "vmidt";
    case Op::VfpuMzero: return "vmzero";
    case Op::VfpuMone: return "vmone";
    case Op::VfpuViim: return "viim.s";
    case Op::VfpuVfim: return "vfim.s";
    case Op::VfpuVrot: return "vrot";
    case Op::VfpuMmul: return "vmmul";
    case Op::VfpuLvq: return "lv.q";
    case Op::VfpuLvs: return "lv.s";
    case Op::VfpuSvq: return "sv.q";
    case Op::VfpuSvs: return "sv.s";
    case Op::VfpuSvrq: return "svlr.q";
    case Op::VfpuMfv: return "mfv";
    case Op::VfpuMtv: return "mtv";
    case Op::VfpuCrsp: return "vcrsp.t";
    case Op::VfpuTfm2: return "vtfm2.p";
    case Op::VfpuTfm3: return "vtfm3.t";
    case Op::VfpuTfm4: return "vtfm4.q";
    case Op::VfpuBvf: return "bvf";
    case Op::VfpuBvt: return "bvt";
    case Op::VfpuBvfl: return "bvfl";
    case Op::VfpuBvtl: return "bvtl";
    case Op::VfpuGeneric: return "vfpu.op";
    default: return "unknown";
    }
}

DecodedInsn decode(uint32_t raw, uint32_t pc) {
    DecodedInsn d;
    d.raw = raw;
    d.pc = pc;
    d.opcode = static_cast<uint8_t>((raw >> 26) & 0x3Fu);
    d.rs = static_cast<uint8_t>((raw >> 21) & 0x1Fu);
    d.rt = static_cast<uint8_t>((raw >> 16) & 0x1Fu);
    d.rd = static_cast<uint8_t>((raw >> 11) & 0x1Fu);
    d.sa = static_cast<uint8_t>((raw >> 6) & 0x1Fu);
    d.funct = static_cast<uint8_t>(raw & 0x3Fu);
    d.imm = static_cast<uint16_t>(raw & 0xFFFFu);
    d.simm = static_cast<int32_t>(static_cast<int16_t>(d.imm));
    d.target = raw & 0x03FFFFFFu;

    if (raw == 0) {
        d.op = Op::Nop;
        return d;
    }

    switch (d.opcode) {
    case 0x00: // SPECIAL
        switch (d.funct) {
        case 0x00: d.op = Op::Sll; break;
        case 0x02: d.op = ((d.rs & 1u) != 0u) ? Op::Rotr : Op::Srl; break;
        case 0x03: d.op = Op::Sra; break;
        case 0x04: d.op = Op::Sllv; break;
        case 0x06: d.op = ((d.sa & 1u) != 0u) ? Op::Rotrv : Op::Srlv; break;
        case 0x07: d.op = Op::Srav; break;
        case 0x08:
            d.op = Op::Jr;
            d.has_delay_slot = true;
            d.is_unconditional = true;
            d.is_return = (d.rs == 31);
            break;
        case 0x09:
            d.op = Op::Jalr;
            d.has_delay_slot = true;
            d.is_call = true;
            d.is_unconditional = true;
            break;
        case 0x0A: d.op = Op::Movz; break;
        case 0x0B: d.op = Op::Movn; break;
        case 0x0C: d.op = Op::Syscall; break;
        case 0x0D: d.op = Op::Break; break;
        case 0x0F: d.op = Op::Sync; break;
        case 0x10: d.op = Op::Mfhi; break;
        case 0x11: d.op = Op::Mthi; break;
        case 0x12: d.op = Op::Mflo; break;
        case 0x13: d.op = Op::Mtlo; break;
        case 0x16: d.op = Op::Clz; break;
        case 0x17: d.op = Op::Clo; break;
        case 0x18: d.op = Op::Mult; break;
        case 0x19: d.op = Op::Multu; break;
        case 0x1A: d.op = Op::Div; break;
        case 0x1B: d.op = Op::Divu; break;
        case 0x1C: d.op = Op::Madd; break;
        case 0x1D: d.op = Op::Maddu; break;
        case 0x20: d.op = Op::Add; break;
        case 0x21: d.op = Op::Addu; break;
        case 0x22: d.op = Op::Sub; break;
        case 0x23: d.op = Op::Subu; break;
        case 0x24: d.op = Op::And; break;
        case 0x25: d.op = Op::Or; break;
        case 0x26: d.op = Op::Xor; break;
        case 0x27: d.op = Op::Nor; break;
        case 0x2A: d.op = Op::Slt; break;
        case 0x2B: d.op = Op::Sltu; break;
        case 0x2C: d.op = Op::Max; break;
        case 0x2D: d.op = Op::Min; break;
        case 0x2E: d.op = Op::Msub; break;
        case 0x2F: d.op = Op::Msubu; break;
        case 0x34: d.op = Op::Teq; break;
        default: d.op = Op::Unknown; break;
        }
        break;

    case 0x01: // REGIMM
        d.has_delay_slot = true;
        switch (d.rt) {
        case 0x00: d.op = Op::Bltz; break;
        case 0x01: d.op = Op::Bgez; break;
        case 0x02: d.op = Op::Bltzl; d.is_branch_likely = true; break;
        case 0x03: d.op = Op::Bgezl; d.is_branch_likely = true; break;
        case 0x10: d.op = Op::Bltzal; d.is_call = true; break;
        case 0x11: d.op = Op::Bgezal; d.is_call = true; break;
        case 0x12: d.op = Op::Bltzall; d.is_branch_likely = true; d.is_call = true; break;
        case 0x13: d.op = Op::Bgezall; d.is_branch_likely = true; d.is_call = true; break;
        default: d.has_delay_slot = false; d.op = Op::Unknown; break;
        }
        break;

    case 0x02: d.op = Op::J; d.has_delay_slot = true; d.is_unconditional = true; break;
    case 0x03: d.op = Op::Jal; d.has_delay_slot = true; d.is_call = true; d.is_unconditional = true; break;
    case 0x04: d.op = Op::Beq; d.has_delay_slot = true; break;
    case 0x05: d.op = Op::Bne; d.has_delay_slot = true; break;
    case 0x06: d.op = Op::Blez; d.has_delay_slot = true; break;
    case 0x07: d.op = Op::Bgtz; d.has_delay_slot = true; break;
    case 0x08: d.op = Op::Addi; break;
    case 0x09: d.op = Op::Addiu; break;
    case 0x0A: d.op = Op::Slti; break;
    case 0x0B: d.op = Op::Sltiu; break;
    case 0x0C: d.op = Op::Andi; break;
    case 0x0D: d.op = Op::Ori; break;
    case 0x0E: d.op = Op::Xori; break;
    case 0x0F: d.op = Op::Lui; break;

    case 0x11: // COP1 (FPU)
        d.is_fpu = true;
        if (d.rs == 0x00) {
            d.op = Op::FpuMfc1;
        } else if (d.rs == 0x02) {
            d.op = Op::FpuCfc1;
        } else if (d.rs == 0x04) {
            d.op = Op::FpuMtc1;
        } else if (d.rs == 0x06) {
            d.op = Op::FpuCtc1;
        } else if (d.rs == 0x08) { // BC1
            d.has_delay_slot = true;
            switch (d.rt & 0x03u) {
            case 0: d.op = Op::FpuBc1f; break;
            case 1: d.op = Op::FpuBc1t; break;
            case 2: d.op = Op::FpuBc1fl; d.is_branch_likely = true; break;
            case 3: d.op = Op::FpuBc1tl; d.is_branch_likely = true; break;
            }
        } else if (d.rs == 0x10) { // FMT=S
            switch (d.funct) {
            case 0x00: d.op = Op::FpuAddS; break;
            case 0x01: d.op = Op::FpuSubS; break;
            case 0x02: d.op = Op::FpuMulS; break;
            case 0x03: d.op = Op::FpuDivS; break;
            case 0x04: d.op = Op::FpuSqrtS; break;
            case 0x05: d.op = Op::FpuAbsS; break;
            case 0x06: d.op = Op::FpuMovS; break;
            case 0x07: d.op = Op::FpuNegS; break;
            case 0x0C: d.op = Op::FpuRoundWS; break;
            case 0x0D: d.op = Op::FpuTruncWS; break;
            case 0x0E: d.op = Op::FpuCeilWS; break;
            case 0x0F: d.op = Op::FpuFloorWS; break;
            case 0x24: d.op = Op::FpuCvtWS; break;
            default: d.op = (d.funct >= 0x30u) ? Op::FpuCompareS : Op::Unknown; break;
            }
        } else if (d.rs == 0x14) { // FMT=W
            if (d.funct == 0x20) d.op = Op::FpuCvtSW;
            else d.op = Op::Unknown;
        }
        break;

    case 0x12: // COP2 (VFPU mfv/mtv)
        d.is_vfpu = true;
        d.vfpu_vd = static_cast<uint8_t>(raw & 0x7Fu);
        if (d.rs == 8) { // BC2, the condition code number is in bits 18-20
            static constexpr Op branches[] = {Op::VfpuBvf, Op::VfpuBvt, Op::VfpuBvfl, Op::VfpuBvtl};
            d.op = branches[d.rt & 3u];
            d.has_delay_slot = true;
            d.is_branch_likely = (d.rt & 2u) != 0u;
            break;
        }
        if ((raw & 0xFFE0FF80u) == 0x48600000u) d.op = Op::VfpuMfv;
        else if ((raw & 0xFFE0FF80u) == 0x48E00000u) d.op = Op::VfpuMtv;
        else d.op = Op::VfpuGeneric;
        break;

    case 0x14: d.op = Op::Beql; d.has_delay_slot = true; d.is_branch_likely = true; break;
    case 0x15: d.op = Op::Bnel; d.has_delay_slot = true; d.is_branch_likely = true; break;
    case 0x16: d.op = Op::Blezl; d.has_delay_slot = true; d.is_branch_likely = true; break;
    case 0x17: d.op = Op::Bgtzl; d.has_delay_slot = true; d.is_branch_likely = true; break;

    case 0x18: // VFPU0 (vadd, vsub, vsbn, vdiv)
    case 0x19: // VFPU1 (vmul, vdot, vscl, ...)
    case 0x1B: // VFPU3 (vcmp, ...)
    case 0x34: // VFPU4 (vmov, vzero, vone, ...)
    case 0x35: // VFPU5
    case 0x36: // VFPU6
    case 0x37: // VFPU7 (prefix S/T/D)
        d.is_vfpu = true;
        d.vfpu_vd = static_cast<uint8_t>(raw & 0x7Fu);
        d.vfpu_vs = static_cast<uint8_t>((raw >> 8) & 0x7Fu);
        d.vfpu_vt = static_cast<uint8_t>((raw >> 16) & 0x7Fu);
        {
            const bool b15 = ((raw >> 15) & 1u) != 0;
            const bool b7 = ((raw >> 7) & 1u) != 0;
            if (!b15 && !b7) d.vfpu_size = 1;      // .s
            else if (!b15 && b7) d.vfpu_size = 2;  // .p
            else if (b15 && !b7) d.vfpu_size = 3;  // .t
            else d.vfpu_size = 4;                  // .q
        }
        if (d.opcode == 0x18) {
            const uint8_t sub = static_cast<uint8_t>((raw >> 23) & 0x7u);
            if (sub == 0) d.op = Op::VfpuAdd;
            else if (sub == 1) d.op = Op::VfpuSub;
            else if (sub == 7) d.op = Op::VfpuDiv;
            else d.op = Op::VfpuGeneric;
        } else if (d.opcode == 0x19) {
            const uint8_t sub = static_cast<uint8_t>((raw >> 23) & 0x7u);
            if (sub == 0) d.op = Op::VfpuMul;
            else if (sub == 1) d.op = Op::VfpuDot;
            else if (sub == 2) d.op = Op::VfpuScl;
            else d.op = Op::VfpuGeneric;
        } else if (d.opcode == 0x34) {
            const uint32_t mask = raw & 0xFFFF0000u;
            if (mask == 0xD0000000u) d.op = Op::VfpuMov;
            else if (mask == 0xD0010000u) d.op = Op::VfpuAbs;
            else if (mask == 0xD0020000u) d.op = Op::VfpuNeg;
            else if (mask == 0xD0060000u) d.op = Op::VfpuZero;
            else if (mask == 0xD0070000u) d.op = Op::VfpuOne;
            else if (mask == 0xD0100000u) d.op = Op::VfpuRcp;
            else if (mask == 0xD0110000u) d.op = Op::VfpuRsq;
            else if (mask == 0xD0120000u) d.op = Op::VfpuSin;
            else if (mask == 0xD0130000u) d.op = Op::VfpuCos;
            else if (mask == 0xD0160000u) d.op = Op::VfpuSqrt;
            else d.op = Op::VfpuGeneric;
        } else if (d.opcode == 0x36) {
            d.op = Op::VfpuLvq;
            d.vfpu_vt = static_cast<uint8_t>(((raw >> 16) & 0x1Fu) | ((raw & 0x3u) << 5));
            d.simm = static_cast<int32_t>(static_cast<int16_t>(raw & 0xFFFCu));
        } else if (d.opcode == 0x37) {
            const uint8_t sub = static_cast<uint8_t>((raw >> 24) & 0x3u);
            if (sub == 0) d.op = Op::VfpuPfxs;
            else if (sub == 1) d.op = Op::VfpuPfxt;
            else if (sub == 2) d.op = Op::VfpuPfxd;
            else if (((raw >> 23) & 1u) == 0) {
                d.op = Op::VfpuViim;
                d.vfpu_vt = static_cast<uint8_t>((raw >> 16) & 0x7Fu);
                d.simm = static_cast<int32_t>(static_cast<int16_t>(raw & 0xFFFFu));
            } else {
                d.op = Op::VfpuVfim;
                d.vfpu_vt = static_cast<uint8_t>((raw >> 16) & 0x7Fu);
                d.imm = static_cast<uint16_t>(raw & 0xFFFFu);
            }
        } else {
            d.op = Op::VfpuGeneric;
        }
        break;

    case 0x1C: // SPECIAL2 (Allegrex mfic/mtic)
        if (d.funct == 0x24) d.op = Op::Mfic;
        else if (d.funct == 0x26) d.op = Op::Mtic;
        else d.op = Op::Unknown;
        break;

    case 0x1F: // SPECIAL3 (Allegrex)
        switch (d.funct) {
        case 0x00: d.op = Op::Ext; break;
        case 0x04: d.op = Op::Ins; break;
        case 0x20:
            // Only some bits of sa are decoded: the assembler uses 2, 3, 0x10, 0x14 and 0x18.
            if (d.sa & 0x10u) d.op = (d.sa & 4u) ? Op::Bitrev : (d.sa & 8u) ? Op::Seh : Op::Seb;
            else d.op = (d.sa & 1u) ? Op::Wsbw : Op::Wsbh;
            break;
        case 0x18: d.op = Op::Nop; break; // has no effect
        default: d.op = Op::Unknown; break;
        }
        break;

    case 0x20: d.op = Op::Lb; break;
    case 0x21: d.op = Op::Lh; break;
    case 0x22: d.op = Op::Lwl; break;
    case 0x23: d.op = Op::Lw; break;
    case 0x24: d.op = Op::Lbu; break;
    case 0x25: d.op = Op::Lhu; break;
    case 0x26: d.op = Op::Lwr; break;
    case 0x28: d.op = Op::Sb; break;
    case 0x29: d.op = Op::Sh; break;
    case 0x2A: d.op = Op::Swl; break;
    case 0x2B: d.op = Op::Sw; break;
    case 0x2E: d.op = Op::Swr; break;
    case 0x2F: d.op = Op::Cache; break;
    case 0x30: d.op = Op::Ll; break;
    case 0x31: d.op = Op::FpuLwc1; d.is_fpu = true; break;
    case 0x32: // VFPU lv.s
        d.is_vfpu = true;
        d.op = Op::VfpuLvs;
        d.vfpu_vt = static_cast<uint8_t>(((raw >> 16) & 0x1Fu) | ((raw & 0x3u) << 5));
        d.simm = static_cast<int32_t>(static_cast<int16_t>(raw & 0xFFFCu));
        break;
    case 0x38: d.op = Op::Sc; break;
    case 0x39: d.op = Op::FpuSwc1; d.is_fpu = true; break;
    case 0x3A: // VFPU sv.s
        d.is_vfpu = true;
        d.op = Op::VfpuSvs;
        d.vfpu_vt = static_cast<uint8_t>(((raw >> 16) & 0x1Fu) | ((raw & 0x3u) << 5));
        d.simm = static_cast<int32_t>(static_cast<int16_t>(raw & 0xFFFCu));
        break;
    case 0x3D: // VFPU svl.q / svr.q (unaligned quad store)
        d.is_vfpu = true;
        d.op = Op::VfpuSvrq;
        d.vfpu_vt = static_cast<uint8_t>(((raw >> 16) & 0x1Fu) | ((raw & 0x3u) << 5));
        d.simm = static_cast<int32_t>(static_cast<int16_t>(raw & 0xFFFCu));
        break;
    case 0x3E: // VFPU sv.q
        d.is_vfpu = true;
        d.op = Op::VfpuSvq;
        d.vfpu_vt = static_cast<uint8_t>(((raw >> 16) & 0x1Fu) | ((raw & 0x3u) << 5));
        d.simm = static_cast<int32_t>(static_cast<int16_t>(raw & 0xFFFCu));
        break;
    case 0x3F: // vnop, vsync, vflush
        d.is_vfpu = true;
        d.op = Op::VfpuGeneric;
        break;
    case 0x3C: // VFPU matrix ops (0xF0..0xF3)
        d.is_vfpu = true;
        d.vfpu_vd = static_cast<uint8_t>(raw & 0x7Fu);
        d.vfpu_vs = static_cast<uint8_t>((raw >> 8) & 0x7Fu);
        d.vfpu_vt = static_cast<uint8_t>((raw >> 16) & 0x7Fu);
        {
            const bool b15 = ((raw >> 15) & 1u) != 0;
            const bool b7 = ((raw >> 7) & 1u) != 0;
            if (!b15 && !b7) d.vfpu_size = 1;
            else if (!b15 && b7) d.vfpu_size = 2;
            else if (b15 && !b7) d.vfpu_size = 3;
            else d.vfpu_size = 4;
        }
        {
            const uint32_t mask = raw & 0xFFFF0000u;
            if ((raw & 0xFF808080u) == 0xF2808000u) d.op = Op::VfpuCrsp;
            else if ((raw & 0xFF808080u) == 0xF0800080u) { d.op = Op::VfpuTfm2; d.vfpu_size = 2; }
            else if ((raw & 0xFF808080u) == 0xF1008000u) { d.op = Op::VfpuTfm3; d.vfpu_size = 3; }
            else if ((raw & 0xFF808080u) == 0xF1808080u) { d.op = Op::VfpuTfm4; d.vfpu_size = 4; }
            else if ((raw & 0xFF800000u) == 0xF0000000u) d.op = Op::VfpuMmul;
            else if (mask == 0xF3800000u) d.op = Op::VfpuMmov;
            else if (mask == 0xF3830000u) d.op = Op::VfpuMidt;
            else if (mask == 0xF3860000u) d.op = Op::VfpuMzero;
            else if (mask == 0xF3870000u) d.op = Op::VfpuMone;
            else if ((raw & 0xFFE00000u) == 0xF3A00000u) d.op = Op::VfpuVrot;
            else d.op = Op::VfpuGeneric;
        }
        break;
    default: d.op = Op::Unknown; break;
    }

    if (d.is_vfpu && !d.has_delay_slot && vfpu_mnemonic(raw) == nullptr) {
        d.op = Op::Unknown;
        d.is_vfpu = false;
    }
    return d;
}

const char* vfpu_mnemonic(uint32_t raw) {
    const uint32_t sub = (raw >> 23) & 7u;
    const uint32_t size = 1u + ((raw >> 7) & 1u) + ((raw >> 14) & 2u);
    switch (raw >> 26) {
    case 0x12:
        switch ((raw >> 21) & 31u) {
        case 3: return (raw & 0x80u) ? "mfvc" : "mfv";
        case 7: return (raw & 0x80u) ? "mtvc" : "mtv";
        default: return nullptr;
        }
    case 0x18: {
        static constexpr const char* names[8] = {"vadd", "vsub", "vsbn", nullptr,
                                                 nullptr, nullptr, nullptr, "vdiv"};
        return names[sub];
    }
    case 0x19: {
        static constexpr const char* names[8] = {"vmul", "vdot", "vscl", nullptr,
                                                 "vhdp", "vcrs", "vdet", nullptr};
        return names[sub];
    }
    case 0x1B: {
        static constexpr const char* names[8] = {"vcmp", nullptr, "vmin", "vmax",
                                                 nullptr, "vscmp", "vsge", "vslt"};
        return names[sub];
    }
    case 0x32: return "lv.s";
    case 0x35: return (raw & 2u) ? "lvr.q" : "lvl.q";
    case 0x36: return "lv.q";
    case 0x37: {
        static constexpr const char* names[8] = {"vpfxs", "vpfxs", "vpfxt", "vpfxt",
                                                 "vpfxd", "vpfxd", "viim", "vfim"};
        return names[sub];
    }
    case 0x3A: return "sv.s";
    case 0x3D: return (raw & 2u) ? "svr.q" : "svl.q";
    case 0x3E: return "sv.q";
    case 0x3F:
        if (raw == 0xFFFF0000u) return "vnop";
        if (raw == 0xFFFF0320u) return "vsync";
        return raw == 0xFFFF040Du ? "vflush" : nullptr;
    case 0x3C:
        switch (sub) {
        case 0: return "vmmul";
        case 1: return size < 2u ? "vhtfm2" : "vtfm2";
        case 2: return size < 3u ? "vhtfm3" : "vtfm3";
        case 3: return size < 4u ? "vhtfm4" : "vtfm4";
        case 4: return "vmscl";
        case 5: return size == 4u ? "vqmul" : "vcrsp";
        case 7: break;
        default: return nullptr;
        }
        if (((raw >> 21) & 3u) == 1u) return "vrot";
        switch ((raw >> 16) & 0x7Fu) {
        case 0: return "vmmov";
        case 3: return "vmidt";
        case 6: return "vmzero";
        case 7: return "vmone";
        default: return nullptr;
        }
    case 0x34: break;
    default: return nullptr;
    }

    const uint32_t op = (raw >> 16) & 0x3FFu;
    if (op >= 0x300u) return "vwbn";
    if (op >= 0x2C0u) return nullptr;
    if (op >= 0x2A0u) return (op & 8u) ? "vcmovf" : "vcmovt";
    if (op >= 0x200u) {
        static constexpr const char* names[5] = {"vf2in", "vf2iz", "vf2iu", "vf2id", "vi2f"};
        return names[(op >> 5) & 7u];
    }
    if (op >= 0x80u) return nullptr;
    if (op >= 0x60u) return "vcst";
    static constexpr const char* names[0x60] = {
        "vmov", "vabs", "vneg", "vidt", "vsat0", "vsat1", "vzero", "vone",
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        "vrcp", "vrsq", "vsin", "vcos", "vexp2", "vlog2", "vsqrt", "vasin",
        "vnrcp", nullptr, "vnsin", nullptr, "vrexp2", nullptr, nullptr, nullptr,
        "vrnds", "vrndi", "vrndf1", "vrndf2", nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, "vf2h", "vh2f", nullptr, nullptr, "vsbz", "vlgb",
        "vuc2ifs", "vc2i", "vus2i", "vs2i", "vi2uc", "vi2c", "vi2us", "vi2s",
        "vsrt1", "vsrt2", "vbfy1", "vbfy2", "vocp", "vsocp", "vfad", "vavg",
        "vsrt3", "vsrt4", "vsgn", nullptr, nullptr, nullptr, nullptr, nullptr,
        "vmfvc", "vmtvc", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, "vt4444", "vt5551", "vt5650", nullptr, nullptr, nullptr, nullptr};
    return names[op];
}

std::string disassemble(const DecodedInsn& insn) {
    std::ostringstream oss;
    oss << op_name(insn.op);
    switch (insn.op) {
    case Op::Nop:
    case Op::Sync:
        break;
    case Op::J:
    case Op::Jal:
        oss << " 0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0')
            << insn.branch_target();
        break;
    case Op::Jr:
        oss << " $" << gpr_name(insn.rs);
        break;
    case Op::Addiu:
    case Op::Addi:
    case Op::Slti:
    case Op::Sltiu:
        oss << " $" << gpr_name(insn.rt) << ", $" << gpr_name(insn.rs) << ", " << insn.simm;
        break;
    case Op::Ori:
    case Op::Andi:
    case Op::Xori:
        oss << " $" << gpr_name(insn.rt) << ", $" << gpr_name(insn.rs) << ", 0x"
            << std::hex << std::uppercase << insn.imm;
        break;
    case Op::Lui:
        oss << " $" << gpr_name(insn.rt) << ", 0x" << std::hex << std::uppercase << insn.imm;
        break;
    case Op::Lw:
    case Op::Sw:
    case Op::Lb:
    case Op::Lbu:
    case Op::Lh:
    case Op::Lhu:
    case Op::Sb:
    case Op::Sh:
    case Op::Lwl:
    case Op::Lwr:
    case Op::Swl:
    case Op::Swr:
        oss << " $" << gpr_name(insn.rt) << ", " << insn.simm << "($" << gpr_name(insn.rs) << ")";
        break;
    case Op::Add:
    case Op::Addu:
    case Op::Sub:
    case Op::Subu:
    case Op::And:
    case Op::Or:
    case Op::Xor:
    case Op::Nor:
    case Op::Slt:
    case Op::Sltu:
    case Op::Min:
    case Op::Max:
        oss << " $" << gpr_name(insn.rd) << ", $" << gpr_name(insn.rs) << ", $"
            << gpr_name(insn.rt);
        break;
    case Op::Sll:
    case Op::Srl:
    case Op::Sra:
    case Op::Rotr:
        oss << " $" << gpr_name(insn.rd) << ", $" << gpr_name(insn.rt) << ", "
            << static_cast<int>(insn.sa);
        break;
    case Op::Beq:
    case Op::Bne:
    case Op::Beql:
    case Op::Bnel:
        oss << " $" << gpr_name(insn.rs) << ", $" << gpr_name(insn.rt) << ", 0x"
            << std::hex << std::uppercase << std::setw(8) << std::setfill('0')
            << insn.branch_target();
        break;
    case Op::Syscall:
        oss << " 0x" << std::hex << std::uppercase << ((insn.raw >> 6) & 0xFFFFFu);
        break;
    default:
        oss << " [raw=0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0')
            << insn.raw << "]";
        break;
    }
    return oss.str();
}

} // namespace anypsp::mips
