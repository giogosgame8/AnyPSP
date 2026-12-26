#include "runtime/interpreter.hpp"
#include "libs/nid/nid_registry.hpp"
#include "mips/decoder.hpp"
#include "runtime/diagnostics.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace anypsp {

void handle_syscall(CpuContext* ctx, uint32_t code) {
    if (ctx->nids) {
        if (const auto* entry = ctx->nids->lookup_by_nid(code)) {
            if (entry->handler && entry->implemented) {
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

    switch (d.op) {
    case mips::Op::Nop:
    case mips::Op::Sync:
    case mips::Op::Cache:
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
    case mips::Op::Div:
        if (ctx->r[d.rt] != 0) {
            const int32_t num = static_cast<int32_t>(ctx->r[d.rs]);
            const int32_t den = static_cast<int32_t>(ctx->r[d.rt]);
            if (num == INT32_MIN && den == -1) {
                ctx->lo = static_cast<uint32_t>(INT32_MIN);
                ctx->hi = 0u;
            } else {
                ctx->lo = static_cast<uint32_t>(num / den);
                ctx->hi = static_cast<uint32_t>(num % den);
            }
        }
        break;
    case mips::Op::Divu:
        if (ctx->r[d.rt] != 0) {
            ctx->lo = ctx->r[d.rs] / ctx->r[d.rt];
            ctx->hi = ctx->r[d.rs] % ctx->r[d.rt];
        }
        break;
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
        ctx->ll_bit = false;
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
        ctx->r[d.rt] = 1u; // Interrupts enabled (virtualized user-mode)
        break;
    case mips::Op::Mtic:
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
    case mips::Op::FpuCfc1:
        ctx->r[d.rt] = (d.rd == 31) ? ctx->fcr31 : 0x00003351u;
        break;
    case mips::Op::FpuCtc1:
        if (d.rd == 31) ctx->fcr31 = ctx->r[d.rt];
        break;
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
    case mips::Op::FpuAddS: ctx->f[d.sa] = ctx->f[d.rd] + ctx->f[d.rt]; break;
    case mips::Op::FpuSubS: ctx->f[d.sa] = ctx->f[d.rd] - ctx->f[d.rt]; break;
    case mips::Op::FpuMulS: ctx->f[d.sa] = ctx->f[d.rd] * ctx->f[d.rt]; break;
    case mips::Op::FpuDivS: ctx->f[d.sa] = ctx->f[d.rd] / ctx->f[d.rt]; break;
    case mips::Op::FpuSqrtS: ctx->f[d.sa] = std::sqrt(ctx->f[d.rd]); break;
    case mips::Op::FpuAbsS: ctx->f[d.sa] = std::fabs(ctx->f[d.rd]); break;
    case mips::Op::FpuMovS: ctx->f[d.sa] = ctx->f[d.rd]; break;
    case mips::Op::FpuNegS: ctx->f[d.sa] = -ctx->f[d.rd]; break;
    case mips::Op::FpuCvtSW: {
        int32_t i = 0;
        std::memcpy(&i, &ctx->f[d.rd], sizeof(i));
        ctx->f[d.sa] = static_cast<float>(i);
        break;
    }
    case mips::Op::FpuCvtWS:
    case mips::Op::FpuRoundWS: {
        const int32_t i = static_cast<int32_t>(std::lrintf(ctx->f[d.rd]));
        std::memcpy(&ctx->f[d.sa], &i, sizeof(i));
        break;
    }
    case mips::Op::FpuTruncWS: {
        const int32_t i = static_cast<int32_t>(std::truncf(ctx->f[d.rd]));
        std::memcpy(&ctx->f[d.sa], &i, sizeof(i));
        break;
    }
    case mips::Op::FpuCeilWS: {
        const int32_t i = static_cast<int32_t>(std::ceilf(ctx->f[d.rd]));
        std::memcpy(&ctx->f[d.sa], &i, sizeof(i));
        break;
    }
    case mips::Op::FpuFloorWS: {
        const int32_t i = static_cast<int32_t>(std::floorf(ctx->f[d.rd]));
        std::memcpy(&ctx->f[d.sa], &i, sizeof(i));
        break;
    }
    case mips::Op::FpuCUnS:
    case mips::Op::FpuCEqS:
    case mips::Op::FpuCOltS:
    case mips::Op::FpuCUltS:
    case mips::Op::FpuCOleS:
    case mips::Op::FpuCUleS:
    case mips::Op::FpuCLtS:
    case mips::Op::FpuCLeS: {
        const float fs = ctx->f[d.rd];
        const float ft = ctx->f[d.rt];
        const bool unord = std::isnan(fs) || std::isnan(ft);
        bool cc = false;
        switch (d.op) {
        case mips::Op::FpuCUnS: cc = unord; break;
        case mips::Op::FpuCEqS: cc = !unord && (fs == ft); break;
        case mips::Op::FpuCOltS:
        case mips::Op::FpuCLtS: cc = !unord && (fs < ft); break;
        case mips::Op::FpuCUltS: cc = unord || (fs < ft); break;
        case mips::Op::FpuCOleS:
        case mips::Op::FpuCLeS: cc = !unord && (fs <= ft); break;
        case mips::Op::FpuCUleS: cc = unord || (fs <= ft); break;
        default: break;
        }
        if (cc) ctx->fcr31 |= 0x00800000u;
        else ctx->fcr31 &= ~0x00800000u;
        break;
    }
    case mips::Op::VfpuLvq:
    case mips::Op::VfpuSvq: {
        auto vf_idx = [](uint8_t reg, uint8_t lane) -> size_t {
            const size_t mtx = (reg >> 2) & 0x7u;
            const size_t col = (reg >> 5) & 0x3u;
            const size_t row = reg & 0x3u;
            return (mtx * 16u) + (((col + lane) & 0x3u) * 4u) + row;
        };
        const uint32_t addr = (ctx->r[d.rs] + d.simm) & ~0xFu;
        if (d.op == mips::Op::VfpuLvq) {
            for (uint8_t i = 0; i < 4; ++i) {
                const uint32_t bits = ctx->mem->read_u32(addr + i * 4u);
                float f = 0.0f;
                std::memcpy(&f, &bits, sizeof(f));
                ctx->vf[vf_idx(d.vfpu_vt, i)] = f;
            }
        } else {
            for (uint8_t i = 0; i < 4; ++i) {
                uint32_t bits = 0;
                std::memcpy(&bits, &ctx->vf[vf_idx(d.vfpu_vt, i)], sizeof(bits));
                ctx->mem->write_u32(addr + i * 4u, bits);
            }
        }
        break;
    }
    case mips::Op::VfpuLvs: {
        const uint32_t addr = (ctx->r[d.rs] + d.simm) & ~0x3u;
        const uint32_t bits = ctx->mem->read_u32(addr);
        const size_t mtx = (d.vfpu_vt >> 2) & 0x7u;
        const size_t col = (d.vfpu_vt >> 5) & 0x3u;
        const size_t row = d.vfpu_vt & 0x3u;
        float f = 0.0f;
        std::memcpy(&f, &bits, sizeof(f));
        ctx->vf[(mtx * 16u) + (col * 4u) + row] = f;
        break;
    }
    case mips::Op::VfpuSvs: {
        const uint32_t addr = (ctx->r[d.rs] + d.simm) & ~0x3u;
        const size_t mtx = (d.vfpu_vt >> 2) & 0x7u;
        const size_t col = (d.vfpu_vt >> 5) & 0x3u;
        const size_t row = d.vfpu_vt & 0x3u;
        uint32_t bits = 0;
        std::memcpy(&bits, &ctx->vf[(mtx * 16u) + (col * 4u) + row], sizeof(bits));
        ctx->mem->write_u32(addr, bits);
        break;
    }
    case mips::Op::VfpuSvrq: {
        auto vf_idx = [](uint8_t reg, uint8_t lane) -> size_t {
            const size_t mtx = (reg >> 2) & 0x7u;
            const size_t col = (reg >> 5) & 0x3u;
            const size_t row = reg & 0x3u;
            return (mtx * 16u) + (((col + lane) & 0x3u) * 4u) + row;
        };
        const bool is_right = (raw & 0x2u) != 0;
        const uint32_t addr = ctx->r[d.rs] + static_cast<int32_t>(static_cast<int16_t>(raw & 0xFFFCu));
        const uint32_t aligned = addr & ~0xFu;
        const uint32_t offset = (addr >> 2) & 0x3u;
        if (is_right) {
            for (uint32_t i = offset; i < 4u; ++i) {
                uint32_t bits = 0;
                std::memcpy(&bits, &ctx->vf[vf_idx(d.vfpu_vt, static_cast<uint8_t>(i - offset))], sizeof(bits));
                ctx->mem->write_u32(aligned + i * 4u, bits);
            }
        } else {
            for (uint32_t i = 0; i <= offset; ++i) {
                uint32_t bits = 0;
                std::memcpy(&bits, &ctx->vf[vf_idx(d.vfpu_vt, static_cast<uint8_t>(i + (3u - offset)))], sizeof(bits));
                ctx->mem->write_u32(aligned + i * 4u, bits);
            }
        }
        break;
    }
    case mips::Op::VfpuPfxs:
        ctx->vpf.pfxs = raw & 0x00FFFFFFu;
        ctx->vpf.pfxs_active = true;
        break;
    case mips::Op::VfpuPfxt:
        ctx->vpf.pfxt = raw & 0x00FFFFFFu;
        ctx->vpf.pfxt_active = true;
        break;
    case mips::Op::VfpuPfxd:
        ctx->vpf.pfxd = raw & 0x00FFFFFFu;
        ctx->vpf.pfxd_active = true;
        break;
    case mips::Op::VfpuViim: {
        const size_t mtx = (d.vfpu_vt >> 2) & 0x7u;
        const size_t col = (d.vfpu_vt >> 5) & 0x3u;
        const size_t row = d.vfpu_vt & 0x3u;
        ctx->vf[(mtx * 16u) + (col * 4u) + row] = static_cast<float>(d.simm);
        break;
    }
    case mips::Op::VfpuVfim: {
        const uint16_t h = d.imm;
        const uint32_t sign = static_cast<uint32_t>(h >> 15) << 31;
        const uint32_t exp = (h >> 10) & 0x1Fu;
        const uint32_t mant = h & 0x3FFu;
        uint32_t bits = 0;
        if (exp == 0) {
            bits = sign;
        } else if (exp == 31) {
            bits = sign | 0x7F800000u | (mant << 13);
        } else {
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        }
        float val = 0.0f;
        std::memcpy(&val, &bits, sizeof(val));
        const size_t mtx = (d.vfpu_vt >> 2) & 0x7u;
        const size_t col = (d.vfpu_vt >> 5) & 0x3u;
        const size_t row = d.vfpu_vt & 0x3u;
        ctx->vf[(mtx * 16u) + (col * 4u) + row] = val;
        break;
    }
    case mips::Op::VfpuAdd:
    case mips::Op::VfpuSub:
    case mips::Op::VfpuMul:
    case mips::Op::VfpuDiv:
    case mips::Op::VfpuDot:
    case mips::Op::VfpuMov:
    case mips::Op::VfpuAbs:
    case mips::Op::VfpuNeg:
    case mips::Op::VfpuZero:
    case mips::Op::VfpuOne:
    case mips::Op::VfpuRcp:
    case mips::Op::VfpuRsq:
    case mips::Op::VfpuSin:
    case mips::Op::VfpuCos:
    case mips::Op::VfpuSqrt:
    case mips::Op::VfpuScl:
    case mips::Op::VfpuMmov:
    case mips::Op::VfpuMidt:
    case mips::Op::VfpuMzero:
    case mips::Op::VfpuMone:
    case mips::Op::VfpuVrot:
    case mips::Op::VfpuMmul:
    case mips::Op::VfpuMfv:
    case mips::Op::VfpuMtv:
    case mips::Op::VfpuCrsp:
    case mips::Op::VfpuTfm2:
    case mips::Op::VfpuTfm3:
    case mips::Op::VfpuTfm4: {
        // PSP VFPU register layout: 8 matrices x 4 cols x 4 rows (128 floats)
        auto vf_idx = [](uint8_t reg, uint8_t lane) -> size_t {
            const size_t mtx = (reg >> 2) & 0x7u;
            const size_t col = ((reg >> 5) & 0x3u);
            const size_t row = (reg & 0x3u);
            return (mtx * 16u) + (((col + lane) & 0x3u) * 4u) + row;
        };
        auto apply_src_pfx = [&](uint8_t reg, uint8_t lane, bool active, uint32_t pfx) -> float {
            if (!active) return ctx->vf[vf_idx(reg, lane)];
            static constexpr float kConsts[8] = {
                0.0f, 1.0f, 2.0f, 0.5f, 3.0f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f
            };
            const uint32_t swz = (pfx >> (lane * 2u)) & 0x3u;
            const bool is_abs = ((pfx >> (8u + lane)) & 0x1u) != 0u;
            const bool is_cst = ((pfx >> (12u + lane)) & 0x1u) != 0u;
            const bool is_neg = ((pfx >> (16u + lane)) & 0x1u) != 0u;
            float val = is_cst ? kConsts[swz | (is_abs ? 4u : 0u)]
                               : ctx->vf[vf_idx(reg, static_cast<uint8_t>(swz))];
            if (!is_cst && is_abs) val = std::fabs(val);
            if (is_neg) val = -val;
            return val;
        };
        auto write_dst_pfx = [&](uint8_t reg, uint8_t lane, float val) {
            if (ctx->vpf.pfxd_active) {
                const uint32_t pfx = ctx->vpf.pfxd;
                if (((pfx >> (8u + lane)) & 0x1u) != 0u) return; // write mask
                const uint32_t sat = (pfx >> (lane * 2u)) & 0x3u;
                if (sat == 1u) val = std::clamp(val, 0.0f, 1.0f);
                else if (sat == 3u) val = std::clamp(val, -1.0f, 1.0f);
            }
            ctx->vf[vf_idx(reg, lane)] = val;
        };

        constexpr float kHalfPi = 1.5707963267948966f;
        const uint8_t n = d.vfpu_size ? d.vfpu_size : 1;
        if (d.op == mips::Op::VfpuMfv) {
            uint32_t bits = 0;
            std::memcpy(&bits, &ctx->vf[vf_idx(d.vfpu_vd, 0)], sizeof(bits));
            ctx->r[d.rt] = bits;
        } else if (d.op == mips::Op::VfpuMtv) {
            float val = 0.0f;
            std::memcpy(&val, &ctx->r[d.rt], sizeof(val));
            ctx->vf[vf_idx(d.vfpu_vd, 0)] = val;
        } else if (d.op == mips::Op::VfpuCrsp) {
            const float ax = ctx->vf[vf_idx(d.vfpu_vs, 0)];
            const float ay = ctx->vf[vf_idx(d.vfpu_vs, 1)];
            const float az = ctx->vf[vf_idx(d.vfpu_vs, 2)];
            const float bx = ctx->vf[vf_idx(d.vfpu_vt, 0)];
            const float by = ctx->vf[vf_idx(d.vfpu_vt, 1)];
            const float bz = ctx->vf[vf_idx(d.vfpu_vt, 2)];
            ctx->vf[vf_idx(d.vfpu_vd, 0)] = ay * bz - az * by;
            ctx->vf[vf_idx(d.vfpu_vd, 1)] = az * bx - ax * bz;
            ctx->vf[vf_idx(d.vfpu_vd, 2)] = ax * by - ay * bx;
        } else if (d.op == mips::Op::VfpuTfm2 || d.op == mips::Op::VfpuTfm3 ||
                   d.op == mips::Op::VfpuTfm4) {
            const uint8_t dim = (d.op == mips::Op::VfpuTfm2) ? 2 : (d.op == mips::Op::VfpuTfm3 ? 3 : 4);
            const size_t sm = ((d.vfpu_vs >> 2) & 0x7u) * 16u;
            float res[4]{};
            for (uint8_t r = 0; r < dim; ++r) {
                float acc = 0.0f;
                for (uint8_t c = 0; c < dim; ++c) {
                    acc += ctx->vf[sm + c * 4u + r] * ctx->vf[vf_idx(d.vfpu_vt, c)];
                }
                res[r] = acc;
            }
            for (uint8_t r = 0; r < dim; ++r) {
                ctx->vf[vf_idx(d.vfpu_vd, r)] = res[r];
            }
        } else if (d.op == mips::Op::VfpuMmul) {
            const size_t dm = ((d.vfpu_vd >> 2) & 0x7u) * 16u;
            const size_t sm = ((d.vfpu_vs >> 2) & 0x7u) * 16u;
            const size_t tm = ((d.vfpu_vt >> 2) & 0x7u) * 16u;
            float tmp[16]{};
            for (uint8_t r = 0; r < n; ++r) {
                for (uint8_t c = 0; c < n; ++c) {
                    float acc = 0.0f;
                    for (uint8_t k = 0; k < n; ++k) {
                        acc += ctx->vf[sm + k * 4u + r] * ctx->vf[tm + c * 4u + k];
                    }
                    tmp[c * 4u + r] = acc;
                }
            }
            for (uint8_t r = 0; r < n; ++r) {
                for (uint8_t c = 0; c < n; ++c) {
                    ctx->vf[dm + c * 4u + r] = tmp[c * 4u + r];
                }
            }
        } else if (d.op == mips::Op::VfpuVrot) {
            const uint32_t imm5 = (raw >> 16) & 0x1Fu;
            const uint32_t sin_pos = (imm5 >> 2) & 0x3u;
            const uint32_t cos_pos = imm5 & 0x3u;
            const bool neg_sin = (imm5 & 0x10u) != 0;
            const float angle = ctx->vf[vf_idx(d.vfpu_vs, 0)] * kHalfPi;
            const float c = std::cos(angle);
            const float s = neg_sin ? -std::sin(angle) : std::sin(angle);
            for (uint8_t i = 0; i < n; ++i) {
                if (sin_pos == cos_pos) {
                    ctx->vf[vf_idx(d.vfpu_vd, i)] = (i == cos_pos) ? c : s;
                } else {
                    ctx->vf[vf_idx(d.vfpu_vd, i)] = (i == cos_pos) ? c : (i == sin_pos ? s : 0.0f);
                }
            }
        } else if (d.op == mips::Op::VfpuMidt || d.op == mips::Op::VfpuMmov ||
                   d.op == mips::Op::VfpuMzero || d.op == mips::Op::VfpuMone) {
            const size_t dm = ((d.vfpu_vd >> 2) & 0x7u) * 16u;
            const size_t sm = ((d.vfpu_vs >> 2) & 0x7u) * 16u;
            for (uint8_t r = 0; r < n; ++r) {
                for (uint8_t c = 0; c < n; ++c) {
                    if (d.op == mips::Op::VfpuMidt) {
                        ctx->vf[dm + c * 4u + r] = (r == c) ? 1.0f : 0.0f;
                    } else if (d.op == mips::Op::VfpuMzero) {
                        ctx->vf[dm + c * 4u + r] = 0.0f;
                    } else if (d.op == mips::Op::VfpuMone) {
                        ctx->vf[dm + c * 4u + r] = 1.0f;
                    } else {
                        ctx->vf[dm + c * 4u + r] = ctx->vf[sm + c * 4u + r];
                    }
                }
            }
        } else if (d.op == mips::Op::VfpuScl) {
            const float scalar = apply_src_pfx(d.vfpu_vt, 0, ctx->vpf.pfxt_active, ctx->vpf.pfxt);
            float out[4]{};
            for (uint8_t i = 0; i < n; ++i) {
                out[i] = apply_src_pfx(d.vfpu_vs, i, ctx->vpf.pfxs_active, ctx->vpf.pfxs) * scalar;
            }
            for (uint8_t i = 0; i < n; ++i) {
                write_dst_pfx(d.vfpu_vd, i, out[i]);
            }
        } else if (d.op == mips::Op::VfpuDot) {
            float acc = 0.0f;
            for (uint8_t i = 0; i < n; ++i) {
                acc += apply_src_pfx(d.vfpu_vs, i, ctx->vpf.pfxs_active, ctx->vpf.pfxs) *
                       apply_src_pfx(d.vfpu_vt, i, ctx->vpf.pfxt_active, ctx->vpf.pfxt);
            }
            write_dst_pfx(d.vfpu_vd, 0, acc);
        } else {
            float out[4]{};
            for (uint8_t i = 0; i < n; ++i) {
                const float s = apply_src_pfx(d.vfpu_vs, i, ctx->vpf.pfxs_active, ctx->vpf.pfxs);
                const float t = apply_src_pfx(d.vfpu_vt, i, ctx->vpf.pfxt_active, ctx->vpf.pfxt);
                switch (d.op) {
                case mips::Op::VfpuAdd: out[i] = s + t; break;
                case mips::Op::VfpuSub: out[i] = s - t; break;
                case mips::Op::VfpuMul: out[i] = s * t; break;
                case mips::Op::VfpuDiv: out[i] = s / t; break;
                case mips::Op::VfpuMov: out[i] = s; break;
                case mips::Op::VfpuAbs: out[i] = std::fabs(s); break;
                case mips::Op::VfpuNeg: out[i] = -s; break;
                case mips::Op::VfpuZero: out[i] = 0.0f; break;
                case mips::Op::VfpuOne: out[i] = 1.0f; break;
                case mips::Op::VfpuRcp: out[i] = 1.0f / s; break;
                case mips::Op::VfpuRsq: out[i] = 1.0f / std::sqrt(s); break;
                case mips::Op::VfpuSin: out[i] = std::sin(s * kHalfPi); break;
                case mips::Op::VfpuCos: out[i] = std::cos(s * kHalfPi); break;
                case mips::Op::VfpuSqrt: out[i] = std::sqrt(s); break;
                default: out[i] = ctx->vf[vf_idx(d.vfpu_vd, i)]; break;
                }
            }
            for (uint8_t i = 0; i < n; ++i) {
                write_dst_pfx(d.vfpu_vd, i, out[i]);
            }
        }
        ctx->vpf.pfxs_active = false;
        ctx->vpf.pfxt_active = false;
        ctx->vpf.pfxd_active = false;
        break;
    }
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

void run_interpreter(CpuContext* ctx, uint32_t start_pc, uint64_t max_steps) {
    uint32_t pc = start_pc;
    const uint32_t saved_ra = ctx->r[31];
    int call_depth = 0;
    uint32_t ring[16]{};
    uint32_t ring_i = 0;

    try {
    for (uint64_t step = 0; step < max_steps && !ctx->halted; ++step) {
        ctx->pc = pc;
        ring[ring_i++ & 15u] = pc;
        const uint32_t raw = ctx->mem->read_u32(pc);
        const auto d = mips::decode(raw, pc);

        if (d.has_delay_slot) {
            const uint32_t delay_raw = ctx->mem->read_u32(pc + 4);
            bool taken = false;
            uint32_t next_pc = pc + 8;

            switch (d.op) {
            case mips::Op::J:
                taken = true;
                next_pc = d.branch_target();
                break;
            case mips::Op::Jal:
                ctx->r[31] = pc + 8;
                taken = true;
                next_pc = d.branch_target();
                break;
            case mips::Op::Jr:
                taken = true;
                next_pc = ctx->r[d.rs];
                break;
            case mips::Op::Jalr:
                if (d.rd != 0) ctx->r[d.rd] = pc + 8;
                taken = true;
                next_pc = ctx->r[d.rs];
                break;
            case mips::Op::Beq:
            case mips::Op::Beql: taken = (ctx->r[d.rs] == ctx->r[d.rt]); break;
            case mips::Op::Bne:
            case mips::Op::Bnel: taken = (ctx->r[d.rs] != ctx->r[d.rt]); break;
            case mips::Op::Blez:
            case mips::Op::Blezl: taken = (static_cast<int32_t>(ctx->r[d.rs]) <= 0); break;
            case mips::Op::Bgtz:
            case mips::Op::Bgtzl: taken = (static_cast<int32_t>(ctx->r[d.rs]) > 0); break;
            case mips::Op::Bltz:
            case mips::Op::Bltzl: taken = (static_cast<int32_t>(ctx->r[d.rs]) < 0); break;
            case mips::Op::Bltzal:
            case mips::Op::Bltzall:
                ctx->r[31] = pc + 8;
                taken = (static_cast<int32_t>(ctx->r[d.rs]) < 0);
                break;
            case mips::Op::Bgez:
            case mips::Op::Bgezl: taken = (static_cast<int32_t>(ctx->r[d.rs]) >= 0); break;
            case mips::Op::Bgezal:
            case mips::Op::Bgezall:
                ctx->r[31] = pc + 8;
                taken = (static_cast<int32_t>(ctx->r[d.rs]) >= 0);
                break;
            case mips::Op::FpuBc1f:
            case mips::Op::FpuBc1fl:
                taken = ((ctx->fcr31 & 0x00800000u) == 0);
                break;
            case mips::Op::FpuBc1t:
            case mips::Op::FpuBc1tl:
                taken = ((ctx->fcr31 & 0x00800000u) != 0);
                break;
            default: break;
            }

            if (d.op != mips::Op::J && d.op != mips::Op::Jal && d.op != mips::Op::Jr &&
                d.op != mips::Op::Jalr && taken) {
                next_pc = d.branch_target();
            }

            if (!d.is_branch_likely || taken) {
                interpret_one(ctx, delay_raw, pc + 4);
            }

            if (d.is_return) {
                if (call_depth > 0) {
                    --call_depth;
                    pc = next_pc;
                    continue;
                }
                if (next_pc == saved_ra) {
                    return;
                }
            }
            if (d.op == mips::Op::Jal) {
                if (ctx->dispatch_table && ctx->dispatch_table->lookup(next_pc) != nullptr) {
                    dispatch(ctx, next_pc);
                    pc += 8;
                    continue;
                }
                ++call_depth;
            } else if (d.op == mips::Op::Jalr) {
                ++call_depth;
            }
            pc = next_pc;
            continue;
        }

        interpret_one(ctx, raw, pc);
        pc += 4;
    }

    if (!ctx->halted) {
        throw std::runtime_error("Fallback interpreter exceeded maximum step limit");
    }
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
