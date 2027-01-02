#include "runtime/interpreter.hpp"
#include "runtime/fpu.hpp"
#include "libs/nid/nid_registry.hpp"
#include "mips/decoder.hpp"
#include "runtime/diagnostics.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/vfpu.hpp"

#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace anypsp {

void handle_syscall(CpuContext* ctx, uint32_t code) {
    ctx->ll_bit = false; // the return from an exception breaks an ll/sc pair
    if (ctx->nids) {
        if (const auto* entry = ctx->nids->lookup_by_nid(code)) {
            if (entry->handler && entry->implemented) {
                ++entry->calls;
                entry->handler(ctx);
                ctx->r[0] = 0;
                return;
            }
        }
    }
    ctx->report_missing_nid("syscall", code, "");
}

void interpret_one(CpuContext* ctx, uint32_t raw, uint32_t pc) {
    const auto d = mips::decode(raw, pc);
    ++ctx->instructions_executed;
    ctx->pc = pc;

    if (d.is_vfpu && !d.has_delay_slot) {
        vfpu::execute(ctx, raw);
        return;
    }

    switch (d.op) {
    case mips::Op::Nop:
    case mips::Op::Sync:
        break;
    case mips::Op::Cache:
        run_cache_instruction(ctx, d.rt, ctx->r[d.rs] + static_cast<uint32_t>(d.simm));
        break;
    case mips::Op::Movz:
        if (ctx->r[d.rt] == 0) ctx->r[d.rd] = ctx->r[d.rs];
        break;
    case mips::Op::Movn:
        if (ctx->r[d.rt] != 0) ctx->r[d.rd] = ctx->r[d.rs];
        break;
    case mips::Op::Teq:
        if (ctx->r[d.rs] == ctx->r[d.rt]) {
            throw std::runtime_error("MIPS TEQ trap triggered");
        }
        break;
    case mips::Op::Add:
    case mips::Op::Addu: ctx->r[d.rd] = ctx->r[d.rs] + ctx->r[d.rt]; break;
    case mips::Op::Addi:
    case mips::Op::Addiu: ctx->r[d.rt] = ctx->r[d.rs] + static_cast<uint32_t>(d.simm); break;
    case mips::Op::Sub:
    case mips::Op::Subu: ctx->r[d.rd] = ctx->r[d.rs] - ctx->r[d.rt]; break;
    case mips::Op::And: ctx->r[d.rd] = ctx->r[d.rs] & ctx->r[d.rt]; break;
    case mips::Op::Andi: ctx->r[d.rt] = ctx->r[d.rs] & d.imm; break;
    case mips::Op::Or: ctx->r[d.rd] = ctx->r[d.rs] | ctx->r[d.rt]; break;
    case mips::Op::Ori: ctx->r[d.rt] = ctx->r[d.rs] | d.imm; break;
    case mips::Op::Xor: ctx->r[d.rd] = ctx->r[d.rs] ^ ctx->r[d.rt]; break;
    case mips::Op::Xori: ctx->r[d.rt] = ctx->r[d.rs] ^ d.imm; break;
    case mips::Op::Nor: ctx->r[d.rd] = ~(ctx->r[d.rs] | ctx->r[d.rt]); break;
    case mips::Op::Lui: ctx->r[d.rt] = static_cast<uint32_t>(d.imm) << 16; break;
    case mips::Op::Slt:
        ctx->r[d.rd] = (static_cast<int32_t>(ctx->r[d.rs]) < static_cast<int32_t>(ctx->r[d.rt])) ? 1u : 0u;
        break;
    case mips::Op::Sltu: ctx->r[d.rd] = (ctx->r[d.rs] < ctx->r[d.rt]) ? 1u : 0u; break;
    case mips::Op::Slti:
        ctx->r[d.rt] = (static_cast<int32_t>(ctx->r[d.rs]) < d.simm) ? 1u : 0u;
        break;
    case mips::Op::Sltiu:
        ctx->r[d.rt] = (ctx->r[d.rs] < static_cast<uint32_t>(d.simm)) ? 1u : 0u;
        break;
    case mips::Op::Sll: ctx->r[d.rd] = ctx->r[d.rt] << d.sa; break;
    case mips::Op::Srl: ctx->r[d.rd] = ctx->r[d.rt] >> d.sa; break;
    case mips::Op::Sra:
        ctx->r[d.rd] = static_cast<uint32_t>(static_cast<int32_t>(ctx->r[d.rt]) >> d.sa);
        break;
    case mips::Op::Sllv: ctx->r[d.rd] = ctx->r[d.rt] << (ctx->r[d.rs] & 31u); break;
    case mips::Op::Srlv: ctx->r[d.rd] = ctx->r[d.rt] >> (ctx->r[d.rs] & 31u); break;
    case mips::Op::Srav:
        ctx->r[d.rd] = static_cast<uint32_t>(static_cast<int32_t>(ctx->r[d.rt]) >> (ctx->r[d.rs] & 31u));
        break;
    case mips::Op::Rotr:
        ctx->r[d.rd] = std::rotr(ctx->r[d.rt], static_cast<int>(d.sa));
        break;
    case mips::Op::Rotrv:
        ctx->r[d.rd] = std::rotr(ctx->r[d.rt], static_cast<int>(ctx->r[d.rs] & 31u));
        break;
    case mips::Op::Mult: {
        const int64_t p = static_cast<int64_t>(static_cast<int32_t>(ctx->r[d.rs])) *
                          static_cast<int64_t>(static_cast<int32_t>(ctx->r[d.rt]));
        ctx->lo = static_cast<uint32_t>(p);
        ctx->hi = static_cast<uint32_t>(p >> 32);
        break;
    }
    case mips::Op::Multu: {
        const uint64_t p = static_cast<uint64_t>(ctx->r[d.rs]) * static_cast<uint64_t>(ctx->r[d.rt]);
        ctx->lo = static_cast<uint32_t>(p);
        ctx->hi = static_cast<uint32_t>(p >> 32);
        break;
    }
    case mips::Op::Madd: {
        int64_t acc = (static_cast<int64_t>(ctx->hi) << 32) | ctx->lo;
        acc += static_cast<int64_t>(static_cast<int32_t>(ctx->r[d.rs])) *
               static_cast<int64_t>(static_cast<int32_t>(ctx->r[d.rt]));
        ctx->lo = static_cast<uint32_t>(acc);
        ctx->hi = static_cast<uint32_t>(acc >> 32);
        break;
    }
    case mips::Op::Maddu: {
        uint64_t acc = (static_cast<uint64_t>(ctx->hi) << 32) | ctx->lo;
        acc += static_cast<uint64_t>(ctx->r[d.rs]) * static_cast<uint64_t>(ctx->r[d.rt]);
        ctx->lo = static_cast<uint32_t>(acc);
        ctx->hi = static_cast<uint32_t>(acc >> 32);
        break;
    }
    case mips::Op::Msub: {
        int64_t acc = (static_cast<int64_t>(ctx->hi) << 32) | ctx->lo;
        acc -= static_cast<int64_t>(static_cast<int32_t>(ctx->r[d.rs])) *
               static_cast<int64_t>(static_cast<int32_t>(ctx->r[d.rt]));
        ctx->lo = static_cast<uint32_t>(acc);
        ctx->hi = static_cast<uint32_t>(acc >> 32);
        break;
    }
    case mips::Op::Msubu: {
        uint64_t acc = (static_cast<uint64_t>(ctx->hi) << 32) | ctx->lo;
        acc -= static_cast<uint64_t>(ctx->r[d.rs]) * static_cast<uint64_t>(ctx->r[d.rt]);
        ctx->lo = static_cast<uint32_t>(acc);
        ctx->hi = static_cast<uint32_t>(acc >> 32);
        break;
    }
    case mips::Op::Div: cpu_div(ctx, ctx->r[d.rs], ctx->r[d.rt]); break;
    case mips::Op::Divu: cpu_divu(ctx, ctx->r[d.rs], ctx->r[d.rt]); break;
    case mips::Op::Mfhi: ctx->r[d.rd] = ctx->hi; break;
    case mips::Op::Mthi: ctx->hi = ctx->r[d.rs]; break;
    case mips::Op::Mflo: ctx->r[d.rd] = ctx->lo; break;
    case mips::Op::Mtlo: ctx->lo = ctx->r[d.rs]; break;
    case mips::Op::Lb:
        ctx->r[d.rt] = static_cast<uint32_t>(static_cast<int32_t>(
            static_cast<int8_t>(ctx->mem->read_u8(ctx->r[d.rs] + d.simm))));
        break;
    case mips::Op::Lbu: ctx->r[d.rt] = ctx->mem->read_u8(ctx->r[d.rs] + d.simm); break;
    case mips::Op::Lh:
        ctx->r[d.rt] = static_cast<uint32_t>(static_cast<int32_t>(
            static_cast<int16_t>(ctx->mem->read_u16(ctx->r[d.rs] + d.simm))));
        break;
    case mips::Op::Lhu: ctx->r[d.rt] = ctx->mem->read_u16(ctx->r[d.rs] + d.simm); break;
    case mips::Op::Lw: ctx->r[d.rt] = ctx->mem->read_u32(ctx->r[d.rs] + d.simm); break;
    case mips::Op::Lwl: {
        const uint32_t addr = ctx->r[d.rs] + d.simm;
        const uint32_t shift = (3u - (addr & 3u)) * 8u;
        const uint32_t mem_word = ctx->mem->read_u32(addr & ~3u);
        const uint32_t mask = (shift == 0) ? 0xFFFFFFFFu : (0xFFFFFFFFu << shift);
        ctx->r[d.rt] = (ctx->r[d.rt] & ~mask) | (mem_word << shift);
        break;
    }
    case mips::Op::Lwr: {
        const uint32_t addr = ctx->r[d.rs] + d.simm;
        const uint32_t shift = (addr & 3u) * 8u;
        const uint32_t mem_word = ctx->mem->read_u32(addr & ~3u);
        const uint32_t mask = (shift == 0) ? 0xFFFFFFFFu : (0xFFFFFFFFu >> shift);
        ctx->r[d.rt] = (ctx->r[d.rt] & ~mask) | (mem_word >> shift);
        break;
    }
    case mips::Op::Sb: ctx->mem->write_u8(ctx->r[d.rs] + d.simm, static_cast<uint8_t>(ctx->r[d.rt])); break;
    case mips::Op::Sh: ctx->mem->write_u16(ctx->r[d.rs] + d.simm, static_cast<uint16_t>(ctx->r[d.rt])); break;
    case mips::Op::Sw: ctx->mem->write_u32(ctx->r[d.rs] + d.simm, ctx->r[d.rt]); break;
    case mips::Op::Swl: {
        const uint32_t addr = ctx->r[d.rs] + d.simm;
        const uint32_t shift = (3u - (addr & 3u)) * 8u;
        const uint32_t mem_word = ctx->mem->read_u32(addr & ~3u);
        const uint32_t mask = (shift == 0) ? 0xFFFFFFFFu : (0xFFFFFFFFu >> shift);
        ctx->mem->write_u32(addr & ~3u, (mem_word & ~mask) | (ctx->r[d.rt] >> shift));
        break;
    }
    case mips::Op::Swr: {
        const uint32_t addr = ctx->r[d.rs] + d.simm;
        const uint32_t shift = (addr & 3u) * 8u;
        const uint32_t mem_word = ctx->mem->read_u32(addr & ~3u);
        const uint32_t mask = (shift == 0) ? 0xFFFFFFFFu : (0xFFFFFFFFu << shift);
        ctx->mem->write_u32(addr & ~3u, (mem_word & ~mask) | (ctx->r[d.rt] << shift));
        break;
    }
    case mips::Op::Ll:
        ctx->ll_bit = true;
        ctx->r[d.rt] = ctx->mem->read_u32(ctx->r[d.rs] + d.simm);
        break;
    case mips::Op::Sc:
        if (ctx->ll_bit) {
            ctx->mem->write_u32(ctx->r[d.rs] + d.simm, ctx->r[d.rt]);
            ctx->r[d.rt] = 1u;
        } else {
            ctx->r[d.rt] = 0u;
        }
        break;
    case mips::Op::Clz:
        ctx->r[d.rd] = static_cast<uint32_t>(std::countl_zero(ctx->r[d.rs]));
        break;
    case mips::Op::Clo:
        ctx->r[d.rd] = static_cast<uint32_t>(std::countl_one(ctx->r[d.rs]));
        break;
    case mips::Op::Ext: {
        const uint32_t lsb = d.sa;
        const uint32_t msbd = d.rd;
        const uint32_t size = msbd + 1u;
        const uint32_t mask = (size >= 32u) ? 0xFFFFFFFFu : ((1u << size) - 1u);
        ctx->r[d.rt] = (ctx->r[d.rs] >> lsb) & mask;
        break;
    }
    case mips::Op::Ins: {
        const uint32_t lsb = d.sa;
        const uint32_t msb = d.rd;
        const uint32_t size = (msb >= lsb) ? (msb - lsb + 1u) : 1u;
        const uint32_t mask = ((size >= 32u) ? 0xFFFFFFFFu : ((1u << size) - 1u)) << lsb;
        ctx->r[d.rt] = (ctx->r[d.rt] & ~mask) | ((ctx->r[d.rs] << lsb) & mask);
        break;
    }
    case mips::Op::Bitrev: {
        uint32_t v = ctx->r[d.rt];
        uint32_t r = 0;
        for (int i = 0; i < 32; ++i) {
            r = (r << 1) | (v & 1u);
            v >>= 1;
        }
        ctx->r[d.rd] = r;
        break;
    }
    case mips::Op::Min:
        ctx->r[d.rd] = static_cast<uint32_t>(
            std::min(static_cast<int32_t>(ctx->r[d.rs]), static_cast<int32_t>(ctx->r[d.rt])));
        break;
    case mips::Op::Max:
        ctx->r[d.rd] = static_cast<uint32_t>(
            std::max(static_cast<int32_t>(ctx->r[d.rs]), static_cast<int32_t>(ctx->r[d.rt])));
        break;
    case mips::Op::Seb:
        ctx->r[d.rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(ctx->r[d.rt])));
        break;
    case mips::Op::Seh:
        ctx->r[d.rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(ctx->r[d.rt])));
        break;
    case mips::Op::Wsbh:
        ctx->r[d.rd] = ((ctx->r[d.rt] & 0x00FF00FFu) << 8) | ((ctx->r[d.rt] & 0xFF00FF00u) >> 8);
        break;
    case mips::Op::Wsbw:
        ctx->r[d.rd] = ((ctx->r[d.rt] & 0x000000FFu) << 24) | ((ctx->r[d.rt] & 0x0000FF00u) << 8) |
                       ((ctx->r[d.rt] & 0x00FF0000u) >> 8) | ((ctx->r[d.rt] & 0xFF000000u) >> 24);
        break;
    case mips::Op::Mfic:
        ctx->r[d.rt] = g_interrupts_enabled ? 1u : 0u;
        break;
    case mips::Op::Mtic:
        g_interrupts_enabled = (ctx->r[d.rt] & 1u) != 0;
        break;
    case mips::Op::FpuMfc1: {
        uint32_t bits = 0;
        std::memcpy(&bits, &ctx->f[d.rd], sizeof(bits));
        ctx->r[d.rt] = bits;
        break;
    }
    case mips::Op::FpuMtc1: {
        float val = 0.0f;
        std::memcpy(&val, &ctx->r[d.rt], sizeof(val));
        ctx->f[d.rd] = val;
        break;
    }
    case mips::Op::FpuCfc1: ctx->r[d.rt] = fpu_read_control(ctx, d.rd); break;
    case mips::Op::FpuCtc1: fpu_write_control(ctx, d.rd, ctx->r[d.rt]); break;
    case mips::Op::FpuLwc1: {
        const uint32_t bits = ctx->mem->read_u32(ctx->r[d.rs] + d.simm);
        std::memcpy(&ctx->f[d.rt], &bits, sizeof(bits));
        break;
    }
    case mips::Op::FpuSwc1: {
        uint32_t bits = 0;
        std::memcpy(&bits, &ctx->f[d.rt], sizeof(bits));
        ctx->mem->write_u32(ctx->r[d.rs] + d.simm, bits);
        break;
    }
    // In the FPU register form, rd holds fs, rt holds ft and sa holds fd.
    case mips::Op::FpuAddS:
        ctx->f[d.sa] = fpu_exact(ctx, FpuOp::Add, ctx->f[d.rd], ctx->f[d.rt]);
        break;
    case mips::Op::FpuSubS:
        ctx->f[d.sa] = fpu_exact(ctx, FpuOp::Sub, ctx->f[d.rd], ctx->f[d.rt]);
        break;
    case mips::Op::FpuMulS:
        ctx->f[d.sa] = fpu_exact(ctx, FpuOp::Mul, ctx->f[d.rd], ctx->f[d.rt]);
        break;
    case mips::Op::FpuDivS:
        ctx->f[d.sa] = fpu_exact(ctx, FpuOp::Div, ctx->f[d.rd], ctx->f[d.rt]);
        break;
    case mips::Op::FpuSqrtS: ctx->f[d.sa] = fpu_exact(ctx, FpuOp::Sqrt, ctx->f[d.rd]); break;
    case mips::Op::FpuCvtSW: ctx->f[d.sa] = fpu_exact(ctx, FpuOp::CvtSW, ctx->f[d.rd]); break;
    case mips::Op::FpuAbsS: ctx->f[d.sa] = fpu_abs(ctx->f[d.rd]); break;
    case mips::Op::FpuMovS: ctx->f[d.sa] = ctx->f[d.rd]; break;
    case mips::Op::FpuNegS: ctx->f[d.sa] = fpu_neg(ctx->f[d.rd]); break;
    case mips::Op::FpuCvtWS: ctx->f[d.sa] = fpu_cvt_w(ctx, ctx->f[d.rd]); break;
    case mips::Op::FpuRoundWS: ctx->f[d.sa] = fpu_int_bits(::rintf(ctx->f[d.rd])); break;
    case mips::Op::FpuTruncWS: ctx->f[d.sa] = fpu_int_bits(::truncf(ctx->f[d.rd])); break;
    case mips::Op::FpuCeilWS: ctx->f[d.sa] = fpu_int_bits(::ceilf(ctx->f[d.rd])); break;
    case mips::Op::FpuFloorWS: ctx->f[d.sa] = fpu_int_bits(::floorf(ctx->f[d.rd])); break;
    case mips::Op::FpuCompareS:
        set_fpu_condition(ctx, fpu_compare(d.funct & 15u, ctx->f[d.rd], ctx->f[d.rt]));
        break;
    case mips::Op::Break:
        ctx->halted = true;
        break;
    case mips::Op::Syscall:
        handle_syscall(ctx, (raw >> 6) & 0xFFFFFu);
        break;
    default: {
        std::ostringstream oss;
        oss << "Unimplemented instruction " << mips::op_name(d.op) << " (raw=0x"
            << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << raw
            << ") at PC=0x" << std::setw(8) << pc;
        if (ctx->diagnostics) {
            ctx->diagnostics->record_error(*ctx, "unknown_instruction", oss.str());
        }
        throw std::runtime_error(oss.str());
    }
    }

    ctx->r[0] = 0;
}

// ---- Branches

namespace {

bool is_jump(const mips::DecodedInsn& d) {
    return d.op == mips::Op::J || d.op == mips::Op::Jal || d.op == mips::Op::Jr || d.op == mips::Op::Jalr;
}

uint32_t jump_target(const CpuContext* ctx, const mips::DecodedInsn& d) {
    const bool from_register = d.op == mips::Op::Jr || d.op == mips::Op::Jalr;
    return from_register ? ctx->r[d.rs] & ~3u : d.branch_target(); // the hardware ignores the low bits
}

struct Decision {
    bool taken;
    uint32_t target;
};

/// Whether a branch is taken, and where to. Writes `link` to the register for it, also when it is not taken.
Decision decide(CpuContext* ctx, const mips::DecodedInsn& d, uint32_t link) {
    const auto rs = static_cast<int32_t>(ctx->r[d.rs]), rt = static_cast<int32_t>(ctx->r[d.rt]);
    const Decision jump{true, jump_target(ctx, d)};
    bool taken = false;
    switch (d.op) {
    case mips::Op::J:
    case mips::Op::Jr: return jump;
    case mips::Op::Jal: ctx->r[31] = link; return jump;
    case mips::Op::Jalr:
        if (d.rd != 0) ctx->r[d.rd] = link;
        return jump;
    case mips::Op::Beq:
    case mips::Op::Beql: taken = rs == rt; break;
    case mips::Op::Bne:
    case mips::Op::Bnel: taken = rs != rt; break;
    case mips::Op::Blez:
    case mips::Op::Blezl: taken = rs <= 0; break;
    case mips::Op::Bgtz:
    case mips::Op::Bgtzl: taken = rs > 0; break;
    case mips::Op::Bltz:
    case mips::Op::Bltzl: taken = rs < 0; break;
    case mips::Op::Bgez:
    case mips::Op::Bgezl: taken = rs >= 0; break;
    case mips::Op::Bltzal:
    case mips::Op::Bltzall:
        taken = rs < 0;
        ctx->r[31] = link;
        break;
    case mips::Op::Bgezal:
    case mips::Op::Bgezall:
        taken = rs >= 0;
        ctx->r[31] = link;
        break;
    case mips::Op::FpuBc1f:
    case mips::Op::FpuBc1fl: taken = (ctx->fcr31 & 0x00800000u) == 0; break;
    case mips::Op::FpuBc1t:
    case mips::Op::FpuBc1tl: taken = (ctx->fcr31 & 0x00800000u) != 0; break;
    case mips::Op::VfpuBvf:
    case mips::Op::VfpuBvfl: taken = !vfpu::condition(ctx, (d.raw >> 18) & 7u); break;
    case mips::Op::VfpuBvt:
    case mips::Op::VfpuBvtl: taken = vfpu::condition(ctx, (d.raw >> 18) & 7u); break;
    default: break;
    }
    return {taken, d.branch_target()};
}

} // namespace

// A branch in the delay slot of another one follows cpu/delayslot/branch of pspautotests, recorded on a PSP.
void run_interpreter(CpuContext* ctx, uint32_t start_pc, uint64_t max_steps, uint32_t back) {
    uint32_t pc = start_pc;
    const uint32_t entry_sp = ctx->r[29];
    struct Call {
        uint32_t sp, back; // where it goes on
        bool branch = false; // bgezal and the like, which programs also use as plain jumps
        bool operator==(uint32_t other_sp) const { return sp == other_sp; }
    };
    std::vector<Call> calls; // the interpreted ones that have not returned
    // Ends the calls that a return to `sp` leaves. False when the target is outside of this run.
    const auto unwind = [&](uint32_t sp) {
        const bool several = !calls.empty() && calls.back().sp < sp;
        while (!calls.empty() && calls.back().sp < sp) calls.pop_back();
        if (calls.empty()) return !several;
        if (!several || calls.back() == sp) calls.pop_back();
        return true;
    };
    // Whether the function that this run started with, or a call before the last one, returns to `target`. A run
    // that does not know where it goes on takes every place for it.
    const auto returns_further_out = [&](uint32_t target) {
        return back == 0u || target == back ||
               std::any_of(calls.begin(), calls.end() - 1, [&](const Call& call) { return call.back == target; });
    };
    // Branches that were no calls: a return to `target` does not belong to them. One to a place that nobody waits
    // at does: the called code has skipped data that is behind the branch.
    const auto drop_plain_branches = [&](uint32_t target) {
        const uint32_t sp = ctx->r[29];
        while (!calls.empty() && calls.back().branch &&
               (calls.back().sp < sp ||
                (calls.back() == sp && target != calls.back().back && returns_further_out(target)))) calls.pop_back();
    };
    // Runs a recompiled function and returns where to go on.
    const auto call = [&](uint32_t target, uint32_t after) {
        try {
            dispatch(ctx, target);
            return after;
        } catch (const GuestLongjmp& jump) {
            const bool here = jump.sp < entry_sp || std::find(calls.begin(), calls.end(), jump.sp) != calls.end();
            if (!here) throw;
            while (!calls.empty() && calls.back().sp < jump.sp) calls.pop_back();
            if (!calls.empty() && calls.back() == jump.sp) calls.pop_back();
            return jump.pc;
        }
    };
    uint32_t ring[16]{};
    uint32_t ring_i = 0;

    try {
    for (uint64_t step = 0; step < max_steps && !ctx->halted; ++step) {
        ctx->pc = pc;
        ring[ring_i++ & 15u] = pc;
        const uint32_t raw = ctx->mem->read_u32(pc);
        auto d = mips::decode(raw, pc);

        if (d.has_delay_slot) {
            uint32_t after = pc + 8; // where a call goes on
            const uint32_t delay_raw = ctx->mem->read_u32(pc + 4);
            const auto inner = mips::decode(delay_raw, pc + 4);
            auto [taken, next_pc] = decide(ctx, d, after);
            if (inner.has_delay_slot) {
                if (!taken && !d.is_branch_likely) { // the second one is then a branch like any other
                    pc += 4;
                    continue;
                }
                if (!taken && !is_jump(inner)) {
                    pc += 8;
                    continue;
                }
                if (!taken) { // left out, and yet it jumps. Only its link is lost
                    next_pc = jump_target(ctx, inner);
                    interpret_one(ctx, ctx->mem->read_u32(pc + 8), pc + 8);
                    d = inner;
                    if (d.is_call) d.op = mips::Op::J, d.is_call = false;
                } else {
                    // What is at the first one's target takes the place of the second one's delay slot.
                    uint32_t link = is_jump(d) ? next_pc : pc + 12;
                    const auto [inner_taken, inner_target] = decide(ctx, inner, link);
                    if (inner.is_call) after = link;
                    if (inner_taken && (is_jump(d) || !is_jump(inner))) {
                        next_pc = inner_target;
                        const bool returns = d.is_return;
                        if (inner.is_call || !d.is_call) d = inner;
                        if (returns && d.is_call) d.op = mips::Op::J, d.is_call = false; // it returns to this one's caller
                    }
                }
            } else {
                if (!taken) next_pc = pc + 8;
                if (!d.is_branch_likely || taken) interpret_one(ctx, delay_raw, pc + 4);
            }

            if (d.is_return) {
                const uint32_t sp = ctx->r[29];
                drop_plain_branches(next_pc);
                if (!calls.empty()) {
                    // After a longjmp, more than one call has ended.
                    if (!unwind(sp)) guest_longjmp(ctx, next_pc);
                    pc = next_pc;
                    continue;
                }
                // The interpreted function is returning. $ra need not match its value
                // on entry: when recompiled code falls back in the middle of a
                // function, that function restores the real $ra from its stack.
                return;
            }
            if (d.op == mips::Op::Jr) { // the same with another register
                if (calls.empty() && back != 0u && next_pc == back) return;
                if (!calls.empty() && next_pc == calls.back().back) {
                    calls.pop_back();
                    pc = next_pc;
                    continue;
                }
            }
            const bool compiled = ctx->dispatch_table && ctx->dispatch_table->lookup(next_pc) != nullptr;
            if (d.op == mips::Op::Jal || d.op == mips::Op::Jalr) {
                if (compiled) {
                    const uint32_t sp = ctx->r[29];
                    pc = call(next_pc, after);
                    // The called code can also return for the function that called it, when this was a plain jump.
                    if (pc == after && ctx->r[29] > sp && (ctx->r[31] & ~3u) != after) {
                        drop_plain_branches(ctx->r[31] & ~3u);
                        if (calls.empty()) return;
                        pc = calls.back().back;
                        calls.pop_back();
                    }
                    continue;
                }
                calls.push_back({ctx->r[29], after});
                if (ctx->dispatch_table) ctx->dispatch_table->count_interpreted(next_pc);
            } else if (compiled && (d.op == mips::Op::J || d.op == mips::Op::Jr)) {
                // A tail call: the called function returns to this one's caller.
                if (calls.empty() && next_pc != 0u) {
                    ctx->jump_target = next_pc;
                    return;
                }
                const uint32_t resumed = call(next_pc, 0);
                if (resumed != 0u) { // a longjmp into interpreted code
                    pc = resumed;
                    continue;
                }
                drop_plain_branches(ctx->r[31] & ~3u);
                if (calls.empty()) return;
                pc = calls.back().back;
                calls.pop_back();
                continue;
            } else if (d.is_call && taken) {
                calls.push_back({ctx->r[29], after, true});
            }
            if (next_pc <= pc) poll(ctx);
            pc = next_pc;
            continue;
        }

        interpret_one(ctx, raw, pc);
        pc += 4;
    }

    if (!ctx->halted) {
        throw std::runtime_error("Fallback interpreter exceeded maximum step limit");
    }
    } catch (const GuestLongjmp&) {
        throw;
    } catch (const std::exception&) {
        std::fprintf(stderr, "[AnyPSP interp trace] last PCs:");
        for (uint32_t k = 0; k < 16u; ++k) {
            const uint32_t p = ring[(ring_i + k) & 15u];
            if (p != 0) std::fprintf(stderr, " 0x%08X", p);
        }
        std::fprintf(stderr, "\n");
        throw;
    }
}

} // namespace anypsp
