#pragma once

#include <cstdint>
#include <string>

namespace anypsp::mips {

enum class Op : uint16_t {
    Unknown = 0,
    Nop,
    // Arithmetic / Logic
    Add,
    Addu,
    Addi,
    Addiu,
    Sub,
    Subu,
    And,
    Andi,
    Or,
    Ori,
    Xor,
    Xori,
    Nor,
    Slt,
    Sltu,
    Slti,
    Sltiu,
    Lui,
    // Shifts / Rotates
    Sll,
    Srl,
    Sra,
    Sllv,
    Srlv,
    Srav,
    Rotr,
    Rotrv,
    // Multiply / Divide
    Mult,
    Multu,
    Div,
    Divu,
    Madd,
    Maddu,
    Msub,
    Msubu,
    Mfhi,
    Mthi,
    Mflo,
    Mtlo,
    // Memory
    Lb,
    Lbu,
    Lh,
    Lhu,
    Lw,
    Lwl,
    Lwr,
    Sb,
    Sh,
    Sw,
    Swl,
    Swr,
    Ll,
    Sc,
    // Branches
    Beq,
    Bne,
    Blez,
    Bgtz,
    Bltz,
    Bgez,
    Bltzal,
    Bgezal,
    Beql,
    Bnel,
    Blezl,
    Bgtzl,
    Bltzl,
    Bgezl,
    Bltzall,
    Bgezall,
    // Jumps
    J,
    Jal,
    Jr,
    Jalr,
    // System / Special
    Syscall,
    Break,
    Sync,
    Cache,
    Movz,
    Movn,
    Teq,
    // Allegrex extensions
    Clz,
    Clo,
    Min,
    Max,
    Ext,
    Ins,
    Wsbh,
    Wsbw,
    Seb,
    Seh,
    Bitrev,
    Mfic,
    Mtic,
    // FPU (COP1)
    FpuMfc1,
    FpuMtc1,
    FpuCfc1,
    FpuCtc1,
    FpuAddS,
    FpuSubS,
    FpuMulS,
    FpuDivS,
    FpuSqrtS,
    FpuAbsS,
    FpuMovS,
    FpuNegS,
    FpuLwc1,
    FpuSwc1,
    FpuCvtSW,
    FpuCvtWS,
    FpuTruncWS,
    FpuRoundWS,
    FpuCeilWS,
    FpuFloorWS,
    FpuCompareS, // c.cond.s, the condition is in the low 4 bits of funct
    FpuBc1f,
    FpuBc1t,
    FpuBc1fl,
    FpuBc1tl,
    // VFPU metadata & core vector instructions
    VfpuPfxs,
    VfpuPfxt,
    VfpuPfxd,
    VfpuAdd,
    VfpuSub,
    VfpuMul,
    VfpuDiv,
    VfpuDot,
    VfpuMov,
    VfpuAbs,
    VfpuNeg,
    VfpuZero,
    VfpuOne,
    VfpuRcp,
    VfpuRsq,
    VfpuSin,
    VfpuCos,
    VfpuSqrt,
    VfpuScl,
    VfpuMmov,
    VfpuMidt,
    VfpuMzero,
    VfpuMone,
    VfpuViim,
    VfpuVfim,
    VfpuVrot,
    VfpuMmul,
    VfpuLvq,
    VfpuLvs,
    VfpuSvq,
    VfpuSvs,
    VfpuSvrq,
    VfpuMfv,
    VfpuMtv,
    VfpuCrsp,
    VfpuTfm2,
    VfpuTfm3,
    VfpuTfm4,
    VfpuBvf,
    VfpuBvt,
    VfpuBvfl,
    VfpuBvtl,
    VfpuGeneric,
};

struct DecodedInsn {
    uint32_t raw = 0;
    uint32_t pc = 0;
    Op op = Op::Unknown;

    uint8_t opcode = 0;
    uint8_t rs = 0;
    uint8_t rt = 0;
    uint8_t rd = 0;
    uint8_t sa = 0;
    uint8_t funct = 0;
    uint16_t imm = 0;
    int32_t simm = 0;
    uint32_t target = 0;

    // VFPU fields (when is_vfpu == true)
    uint8_t vfpu_size = 0; // 1=.s, 2=.p, 3=.t, 4=.q
    uint8_t vfpu_vd = 0;
    uint8_t vfpu_vs = 0;
    uint8_t vfpu_vt = 0;

    bool has_delay_slot = false;
    bool is_branch_likely = false;
    bool is_call = false;
    bool is_return = false;
    bool is_unconditional = false;
    bool is_vfpu = false;
    bool is_fpu = false;

    uint32_t branch_target() const {
        if (op == Op::J || op == Op::Jal) {
            return ((pc + 4) & 0xF0000000u) | (target << 2);
        }
        return pc + 4 + static_cast<uint32_t>(simm << 2);
    }
};

DecodedInsn decode(uint32_t raw, uint32_t pc = 0);
const char* op_name(Op op);
/// Mnemonic without size suffix, or nullptr when the encoding is not a VFPU instruction.
const char* vfpu_mnemonic(uint32_t raw);
const char* gpr_name(uint8_t reg);
std::string disassemble(const DecodedInsn& insn);

} // namespace anypsp::mips
