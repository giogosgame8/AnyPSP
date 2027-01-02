#include "recompiler/emitter.hpp"
#include "mips/decoder.hpp"
#include "runtime/dispatch.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace anypsp::recompiler {
namespace {

std::string hex32(uint32_t v) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "0x00000000u";
    for (int i = 0; i < 8; ++i) {
        out[9 - i] = kHex[(v >> (i * 4)) & 0xFu];
    }
    return out;
}

std::string label_name(uint32_t addr) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "L_00000000";
    for (int i = 0; i < 8; ++i) {
        out[9 - i] = kHex[(addr >> (i * 4)) & 0xFu];
    }
    return out;
}

std::string escape_json(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c == '\n') { out += "\\n"; continue; }
        if (c == '\r') { out += "\\r"; continue; }
        out.push_back(c);
    }
    return out;
}

/// A string as a C++ literal, which can hold any bytes.
std::string cpp_string(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        const auto byte = static_cast<uint8_t>(c);
        if (byte >= 0x20u && byte < 0x7Fu && c != '\\' && c != '"' && c != '?') {
            out.push_back(c);
            continue;
        }
        out.push_back('\\');
        for (int shift = 6; shift >= 0; shift -= 3) out.push_back(static_cast<char>('0' + ((byte >> shift) & 7)));
    }
    return out + "\"";
}

/// `exact_fpu` selects the FPU helpers that keep the flag bits of FCR31 up to date.
std::string emit_non_branch(const mips::DecodedInsn& d, bool exact_fpu) {
    std::ostringstream o;
    const auto rd = static_cast<int>(d.rd);
    const auto rs = static_cast<int>(d.rs);
    const auto rt = static_cast<int>(d.rt);
    const auto fpr = [](int index) { return "ctx->f[" + std::to_string(index) + "]"; };
    const std::string fs = fpr(d.rd), ft = fpr(d.rt), fd = fpr(d.sa);
    const auto emit_fpu_arithmetic = [&](const char* helper, const char* op, bool binary) {
        if (exact_fpu) o << fd << " = anypsp::fpu_exact(ctx, anypsp::FpuOp::" << op;
        else o << fd << " = anypsp::fpu_" << helper << "(ctx";
        o << ", " << fs;
        if (binary) o << ", " << ft;
        o << ");";
    };

    switch (d.op) {
    case mips::Op::Nop:
    case mips::Op::Sync:
        o << "/* " << mips::op_name(d.op) << " */";
        break;
    case mips::Op::Cache:
        o << "anypsp::run_cache_instruction(ctx, " << rt << "u, ctx->r[" << rs << "] + static_cast<uint32_t>(" << d.simm << "));";
        break;
    case mips::Op::Add:
    case mips::Op::Addu:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rs << "] + ctx->r[" << rt << "];";
        break;
    case mips::Op::Addi:
    case mips::Op::Addiu:
        if (rt != 0) o << "ctx->r[" << rt << "] = ctx->r[" << rs << "] + static_cast<uint32_t>(" << d.simm << ");";
        break;
    case mips::Op::Sub:
    case mips::Op::Subu:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rs << "] - ctx->r[" << rt << "];";
        break;
    case mips::Op::And:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rs << "] & ctx->r[" << rt << "];";
        break;
    case mips::Op::Andi:
        if (rt != 0) o << "ctx->r[" << rt << "] = ctx->r[" << rs << "] & 0x" << std::hex << d.imm << "u;";
        break;
    case mips::Op::Or:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rs << "] | ctx->r[" << rt << "];";
        break;
    case mips::Op::Ori:
        if (rt != 0) o << "ctx->r[" << rt << "] = ctx->r[" << rs << "] | 0x" << std::hex << d.imm << "u;";
        break;
    case mips::Op::Xor:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rs << "] ^ ctx->r[" << rt << "];";
        break;
    case mips::Op::Xori:
        if (rt != 0) o << "ctx->r[" << rt << "] = ctx->r[" << rs << "] ^ 0x" << std::hex << d.imm << "u;";
        break;
    case mips::Op::Nor:
        if (rd != 0) o << "ctx->r[" << rd << "] = ~(ctx->r[" << rs << "] | ctx->r[" << rt << "]);";
        break;
    case mips::Op::Slt:
        if (rd != 0) o << "ctx->r[" << rd << "] = (static_cast<int32_t>(ctx->r[" << rs << "]) < static_cast<int32_t>(ctx->r[" << rt << "])) ? 1u : 0u;";
        break;
    case mips::Op::Sltu:
        if (rd != 0) o << "ctx->r[" << rd << "] = (ctx->r[" << rs << "] < ctx->r[" << rt << "]) ? 1u : 0u;";
        break;
    case mips::Op::Slti:
        if (rt != 0) o << "ctx->r[" << rt << "] = (static_cast<int32_t>(ctx->r[" << rs << "]) < " << d.simm << ") ? 1u : 0u;";
        break;
    case mips::Op::Sltiu:
        if (rt != 0) o << "ctx->r[" << rt << "] = (ctx->r[" << rs << "] < static_cast<uint32_t>(" << d.simm << ")) ? 1u : 0u;";
        break;
    case mips::Op::Lui:
        if (rt != 0) o << "ctx->r[" << rt << "] = " << hex32(static_cast<uint32_t>(d.imm) << 16) << ";";
        break;
    case mips::Op::Sll:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rt << "] << " << static_cast<int>(d.sa) << "u;";
        break;
    case mips::Op::Srl:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rt << "] >> " << static_cast<int>(d.sa) << "u;";
        break;
    case mips::Op::Sra:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(static_cast<int32_t>(ctx->r[" << rt << "]) >> " << static_cast<int>(d.sa) << ");";
        break;
    case mips::Op::Sllv:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rt << "] << (ctx->r[" << rs << "] & 31u);";
        break;
    case mips::Op::Srlv:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->r[" << rt << "] >> (ctx->r[" << rs << "] & 31u);";
        break;
    case mips::Op::Srav:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(static_cast<int32_t>(ctx->r[" << rt << "]) >> (ctx->r[" << rs << "] & 31u));";
        break;
    case mips::Op::Rotr:
        if (rd != 0) o << "ctx->r[" << rd << "] = std::rotr(ctx->r[" << rt << "], " << static_cast<int>(d.sa) << ");";
        break;
    case mips::Op::Rotrv:
        if (rd != 0) o << "ctx->r[" << rd << "] = std::rotr(ctx->r[" << rt << "], static_cast<int>(ctx->r[" << rs << "] & 31u));";
        break;
    case mips::Op::Clz:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(std::countl_zero(ctx->r[" << rs << "]));";
        break;
    case mips::Op::Clo:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(std::countl_one(ctx->r[" << rs << "]));";
        break;
    case mips::Op::Ext:
        if (rt != 0) {
            const uint32_t size = static_cast<uint32_t>(d.rd) + 1u;
            const uint32_t mask = (size >= 32u) ? 0xFFFFFFFFu : ((1u << size) - 1u);
            o << "ctx->r[" << rt << "] = (ctx->r[" << rs << "] >> " << static_cast<int>(d.sa) << "u) & " << hex32(mask) << ";";
        }
        break;
    case mips::Op::Ins:
        if (rt != 0) {
            const uint32_t lsb = d.sa;
            const uint32_t msb = d.rd;
            const uint32_t size = (msb >= lsb) ? (msb - lsb + 1u) : 1u;
            const uint32_t mask = ((size >= 32u) ? 0xFFFFFFFFu : ((1u << size) - 1u)) << lsb;
            o << "ctx->r[" << rt << "] = (ctx->r[" << rt << "] & " << hex32(~mask) << ") | ((ctx->r[" << rs << "] << " << lsb << "u) & " << hex32(mask) << ");";
        }
        break;
    case mips::Op::Madd:
        o << "{ int64_t a = (static_cast<int64_t>(ctx->hi) << 32) | ctx->lo; a += static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rs << "])) * static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rt << "])); ctx->lo = static_cast<uint32_t>(a); ctx->hi = static_cast<uint32_t>(a >> 32); }";
        break;
    case mips::Op::Maddu:
        o << "{ uint64_t a = (static_cast<uint64_t>(ctx->hi) << 32) | ctx->lo; a += static_cast<uint64_t>(ctx->r[" << rs << "]) * static_cast<uint64_t>(ctx->r[" << rt << "]); ctx->lo = static_cast<uint32_t>(a); ctx->hi = static_cast<uint32_t>(a >> 32); }";
        break;
    case mips::Op::Msub:
        o << "{ int64_t a = (static_cast<int64_t>(ctx->hi) << 32) | ctx->lo; a -= static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rs << "])) * static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rt << "])); ctx->lo = static_cast<uint32_t>(a); ctx->hi = static_cast<uint32_t>(a >> 32); }";
        break;
    case mips::Op::Msubu:
        o << "{ uint64_t a = (static_cast<uint64_t>(ctx->hi) << 32) | ctx->lo; a -= static_cast<uint64_t>(ctx->r[" << rs << "]) * static_cast<uint64_t>(ctx->r[" << rt << "]); ctx->lo = static_cast<uint32_t>(a); ctx->hi = static_cast<uint32_t>(a >> 32); }";
        break;
    case mips::Op::FpuAddS: emit_fpu_arithmetic("add", "Add", true); break;
    case mips::Op::FpuSubS: emit_fpu_arithmetic("sub", "Sub", true); break;
    case mips::Op::FpuMulS: emit_fpu_arithmetic("mul", "Mul", true); break;
    case mips::Op::FpuDivS: emit_fpu_arithmetic("div", "Div", true); break;
    case mips::Op::FpuSqrtS: emit_fpu_arithmetic("sqrt", "Sqrt", false); break;
    case mips::Op::FpuCvtSW: emit_fpu_arithmetic("cvt_s", "CvtSW", false); break;
    case mips::Op::FpuAbsS: o << fd << " = anypsp::fpu_abs(" << fs << ");"; break;
    case mips::Op::FpuMovS: o << fd << " = " << fs << ";"; break;
    case mips::Op::FpuNegS: o << fd << " = anypsp::fpu_neg(" << fs << ");"; break;
    case mips::Op::Mult:
        o << "{ int64_t p = static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rs << "])) * static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rt << "])); ctx->lo = static_cast<uint32_t>(p); ctx->hi = static_cast<uint32_t>(p >> 32); }";
        break;
    case mips::Op::Multu:
        o << "{ uint64_t p = static_cast<uint64_t>(ctx->r[" << rs << "]) * static_cast<uint64_t>(ctx->r[" << rt << "]); ctx->lo = static_cast<uint32_t>(p); ctx->hi = static_cast<uint32_t>(p >> 32); }";
        break;
    case mips::Op::Div:
        o << "anypsp::cpu_div(ctx, ctx->r[" << rs << "], ctx->r[" << rt << "]);";
        break;
    case mips::Op::Divu:
        o << "anypsp::cpu_divu(ctx, ctx->r[" << rs << "], ctx->r[" << rt << "]);";
        break;
    case mips::Op::Mfhi:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->hi;";
        break;
    case mips::Op::Mthi:
        o << "ctx->hi = ctx->r[" << rs << "];";
        break;
    case mips::Op::Mflo:
        if (rd != 0) o << "ctx->r[" << rd << "] = ctx->lo;";
        break;
    case mips::Op::Mtlo:
        o << "ctx->lo = ctx->r[" << rs << "];";
        break;
    case mips::Op::Lb:
        if (rt != 0) o << "ctx->r[" << rt << "] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(ctx->mem->read_u8(ctx->r[" << rs << "] + " << d.simm << "))));";
        break;
    case mips::Op::Lbu:
        if (rt != 0) o << "ctx->r[" << rt << "] = ctx->mem->read_u8(ctx->r[" << rs << "] + " << d.simm << ");";
        break;
    case mips::Op::Lh:
        if (rt != 0) o << "ctx->r[" << rt << "] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(ctx->mem->read_u16(ctx->r[" << rs << "] + " << d.simm << "))));";
        break;
    case mips::Op::Lhu:
        if (rt != 0) o << "ctx->r[" << rt << "] = ctx->mem->read_u16(ctx->r[" << rs << "] + " << d.simm << ");";
        break;
    case mips::Op::Lw:
        if (rt != 0) o << "ctx->r[" << rt << "] = ctx->mem->read_u32(ctx->r[" << rs << "] + " << d.simm << ");";
        break;
    case mips::Op::Sb:
        o << "ctx->mem->write_u8(ctx->r[" << rs << "] + " << d.simm << ", static_cast<uint8_t>(ctx->r[" << rt << "]));";
        break;
    case mips::Op::Sh:
        o << "ctx->mem->write_u16(ctx->r[" << rs << "] + " << d.simm << ", static_cast<uint16_t>(ctx->r[" << rt << "]));";
        break;
    case mips::Op::Sw:
        o << "ctx->mem->write_u32(ctx->r[" << rs << "] + " << d.simm << ", ctx->r[" << rt << "]);";
        break;
    case mips::Op::Ll:
        o << "ctx->ll_bit = true;";
        if (rt != 0) o << " ctx->r[" << rt << "] = ctx->mem->read_u32(ctx->r[" << rs << "] + " << d.simm << ");";
        break;
    case mips::Op::Sc:
        o << "if (ctx->ll_bit) { ctx->mem->write_u32(ctx->r[" << rs << "] + " << d.simm << ", ctx->r[" << rt << "]);";
        if (rt != 0) o << " ctx->r[" << rt << "] = 1u;";
        o << " } else {";
        if (rt != 0) o << " ctx->r[" << rt << "] = 0u;";
        o << " }";
        break;
    case mips::Op::Min:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(std::min(static_cast<int32_t>(ctx->r[" << rs << "]), static_cast<int32_t>(ctx->r[" << rt << "])));";
        break;
    case mips::Op::Max:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(std::max(static_cast<int32_t>(ctx->r[" << rs << "]), static_cast<int32_t>(ctx->r[" << rt << "])));";
        break;
    case mips::Op::Seb:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(ctx->r[" << rt << "])));";
        break;
    case mips::Op::Seh:
        if (rd != 0) o << "ctx->r[" << rd << "] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(ctx->r[" << rt << "])));";
        break;
    case mips::Op::Wsbh:
        if (rd != 0) o << "ctx->r[" << rd << "] = ((ctx->r[" << rt << "] & 0x00FF00FFu) << 8) | ((ctx->r[" << rt << "] & 0xFF00FF00u) >> 8);";
        break;
    case mips::Op::Wsbw:
        if (rd != 0) o << "ctx->r[" << rd << "] = ((ctx->r[" << rt << "] & 0x000000FFu) << 24) | ((ctx->r[" << rt << "] & 0x0000FF00u) << 8) | ((ctx->r[" << rt << "] & 0x00FF0000u) >> 8) | ((ctx->r[" << rt << "] & 0xFF000000u) >> 24);";
        break;
    case mips::Op::Syscall:
        o << "anypsp::handle_syscall(ctx, " << hex32((d.raw >> 6) & 0xFFFFFu) << ");";
        break;
    // In the FPU register form, rd holds fs, rt holds ft and sa holds fd.
    case mips::Op::FpuLwc1:
        o << "ctx->f[" << rt << "] = std::bit_cast<float>(ctx->mem->read_u32(ctx->r[" << rs << "] + " << d.simm << "));";
        break;
    case mips::Op::FpuSwc1:
        o << "ctx->mem->write_u32(ctx->r[" << rs << "] + " << d.simm << ", std::bit_cast<uint32_t>(ctx->f[" << rt << "]));";
        break;
    case mips::Op::FpuMfc1:
        if (rt != 0) o << "ctx->r[" << rt << "] = std::bit_cast<uint32_t>(ctx->f[" << rd << "]);";
        break;
    case mips::Op::FpuMtc1:
        o << "ctx->f[" << rd << "] = std::bit_cast<float>(ctx->r[" << rt << "]);";
        break;
    case mips::Op::FpuCfc1:
        if (rt != 0) o << "ctx->r[" << rt << "] = anypsp::fpu_read_control(ctx, " << rd << "u);";
        break;
    case mips::Op::FpuCtc1:
        o << "anypsp::fpu_write_control(ctx, " << rd << "u, ctx->r[" << rt << "]);";
        break;
    case mips::Op::FpuCvtWS: o << fd << " = anypsp::fpu_cvt_w(ctx, " << fs << ");"; break;
    case mips::Op::FpuRoundWS: o << fd << " = anypsp::fpu_int_bits(::rintf(" << fs << "));"; break;
    case mips::Op::FpuTruncWS: o << fd << " = anypsp::fpu_int_bits(::truncf(" << fs << "));"; break;
    case mips::Op::FpuCeilWS: o << fd << " = anypsp::fpu_int_bits(::ceilf(" << fs << "));"; break;
    case mips::Op::FpuFloorWS: o << fd << " = anypsp::fpu_int_bits(::floorf(" << fs << "));"; break;
    case mips::Op::FpuCompareS:
        o << "anypsp::set_fpu_condition(ctx, anypsp::fpu_compare(" << static_cast<int>(d.funct & 15u)
          << "u, " << fs << ", " << ft << "));";
        break;
    default:
        if (d.is_vfpu && !d.has_delay_slot) {
            o << "anypsp::vfpu::run<" << hex32(d.raw) << ">(ctx);";
            break;
        }
        // Fallback to the interpreter for the remaining instructions.
        o << "anypsp::interpret_one(ctx, " << hex32(d.raw) << ", " << hex32(d.pc) << ");";
        break;
    }
    return o.str();
}

std::string branch_condition(const mips::DecodedInsn& d) {
    const auto rs = static_cast<int>(d.rs);
    const auto rt = static_cast<int>(d.rt);
    // `b label` is a comparison of $zero with itself. Written like that, it crashes the
    // optimizer of Visual C++ 2022 in some loops.
    if ((d.op == mips::Op::Beq || d.op == mips::Op::Beql) && rs == rt) return "true";
    switch (d.op) {
    case mips::Op::Beq:
    case mips::Op::Beql: return "ctx->r[" + std::to_string(rs) + "] == ctx->r[" + std::to_string(rt) + "]";
    case mips::Op::Bne:
    case mips::Op::Bnel: return "ctx->r[" + std::to_string(rs) + "] != ctx->r[" + std::to_string(rt) + "]";
    case mips::Op::Blez:
    case mips::Op::Blezl: return "static_cast<int32_t>(ctx->r[" + std::to_string(rs) + "]) <= 0";
    case mips::Op::Bgtz:
    case mips::Op::Bgtzl: return "static_cast<int32_t>(ctx->r[" + std::to_string(rs) + "]) > 0";
    case mips::Op::Bltz:
    case mips::Op::Bltzl:
    case mips::Op::Bltzal:
    case mips::Op::Bltzall: return "static_cast<int32_t>(ctx->r[" + std::to_string(rs) + "]) < 0";
    case mips::Op::Bgez:
    case mips::Op::Bgezl:
    case mips::Op::Bgezal:
    case mips::Op::Bgezall: return "static_cast<int32_t>(ctx->r[" + std::to_string(rs) + "]) >= 0";
    case mips::Op::FpuBc1f:
    case mips::Op::FpuBc1fl: return "(ctx->fcr31 & anypsp::FPU_CONDITION_BIT) == 0u";
    case mips::Op::FpuBc1t:
    case mips::Op::FpuBc1tl: return "(ctx->fcr31 & anypsp::FPU_CONDITION_BIT) != 0u";
    case mips::Op::VfpuBvf:
    case mips::Op::VfpuBvfl:
        return "!anypsp::vfpu::condition(ctx, " + std::to_string((d.raw >> 18) & 7u) + "u)";
    case mips::Op::VfpuBvt:
    case mips::Op::VfpuBvtl:
        return "anypsp::vfpu::condition(ctx, " + std::to_string((d.raw >> 18) & 7u) + "u)";
    default:
        // Never guess: a wrong condition silently corrupts program logic.
        throw std::runtime_error("No branch condition for " + std::string(mips::op_name(d.op)) + " at " + hex32(d.pc));
    }
}

/// Leaves a file alone that is already so, because then it need not be compiled again.
void write_text_file(const fs::path& path, const std::string& content) {
    std::error_code ignored;
    if (fs::file_size(path, ignored) == content.size()) {
        std::ifstream in(path, std::ios::binary);
        std::string before(content.size(), '\0');
        if (in.read(before.data(), static_cast<std::streamsize>(before.size())) && before == content) return;
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        throw std::runtime_error("Failed to write output file: " + path.string());
    }
    ofs << content;
}

/// setjmp and longjmp of the program's C library. They save or load $sp and $ra in the buffer
/// at $a0 and call nothing.
enum class JumpFunction { kNone, kSetjmp, kLongjmp };
JumpFunction jump_function(const loader::LoadedElf& elf, const DiscoveredFunction& fn) {
    constexpr uint32_t kSaveSp = 0xAC9Du, kSaveRa = 0xAC9Fu, kLoadSp = 0x8C9Du, kLoadRa = 0x8C9Fu;
    constexpr uint32_t kMaxSize = 64 * 4;
    if (fn.is_import_stub || fn.end - fn.start > kMaxSize) return JumpFunction::kNone;
    std::unordered_set<uint32_t> seen;
    for (uint32_t pc = fn.start; pc < fn.end; pc += 4u) {
        uint32_t raw = 0;
        if (!elf.read_u32(pc, raw) || mips::decode(raw, pc).is_call) return JumpFunction::kNone;
        seen.insert(raw >> 16);
    }
    if (seen.count(kSaveSp) != 0 && seen.count(kSaveRa) != 0) return JumpFunction::kSetjmp;
    if (seen.count(kLoadSp) != 0 && seen.count(kLoadRa) != 0) return JumpFunction::kLongjmp;
    return JumpFunction::kNone;
}

/// The files with the recompiled functions. A program of the size of a game is too much for one
/// file; several of this size also compile side by side.
class SourceFiles {
public:
    /// `space` is the namespace of the code, or empty.
    SourceFiles(fs::path folder, std::string base, std::string space)
        : folder_(std::move(folder)), base_(std::move(base)), space_(std::move(space)) {
        begin();
    }

    std::ostringstream& text() { return text_; }
    const std::vector<std::string>& names() const { return names_; }

    /// Goes on in the next file when this one is long enough.
    void end_function() {
        if (text_.tellp() < kLength) return;
        finish();
        begin();
    }
    void finish() {
        if (!space_.empty()) text_ << "} // namespace " << space_ << "\n";
        write_text_file(folder_ / names_.back(), text_.str());
    }

private:
    static constexpr std::streamoff kLength = 1'000'000;

    std::string name(int number) const {
        return base_ + (number == 1 ? "" : "_" + std::to_string(number)) + ".cpp";
    }
    void begin() {
        names_.push_back(name(static_cast<int>(names_.size()) + 1));
        text_.str({});
        text_ << "#include \"" << base_ << ".hpp\"\n"
              << "#include \"runtime/dispatch.hpp\"\n"
              << "#include \"runtime/fpu.hpp\"\n"
              << "#include \"runtime/vfpu_fast.hpp\"\n"
              << "#include \"runtime/guest_memory.hpp\"\n"
              << "#include \"runtime/interpreter.hpp\"\n"
              << "#include \"libs/nid/nid_registry.hpp\"\n\n"
              << "#include <algorithm>\n"
              << "#include <bit>\n"
              << "#include <climits>\n"
              << "#include <cmath>\n\n";
        if (!space_.empty()) text_ << "namespace " << space_ << " {\n\n";
    }

    fs::path folder_;
    std::string base_, space_;
    std::ostringstream text_;
    std::vector<std::string> names_;
};

/// Code that describes the program to the kernel and offers its exports to modules it loads.
std::string program_info(const loader::LoadedElf& elf) {
    std::ostringstream out;
    const auto sizes = elf.memory_sizes();
    out << "        anypsp::prx::ProgramInfo program;\n"
        << "        program.name = \"" << escape_json(elf.module_info.name) << "\";\n"
        << "        program.attributes = " << hex32(elf.module_info.attributes) << ";\n"
        << "        program.version = " << hex32(elf.module_info.version) << ";\n"
        << "        program.gp = " << hex32(elf.module_info.gp_value) << ";\n"
        << "        program.image_end = " << hex32(elf.end_address()) << ";\n"
        << "        program.text_size = " << hex32(sizes.text) << ";\n"
        << "        program.data_size = " << hex32(sizes.data) << ";\n"
        << "        program.bss_size = " << hex32(sizes.bss) << ";\n"
        << "        program.start_priority = " << hex32(elf.start_thread().priority) << ";\n"
        << "        program.start_stack = " << hex32(elf.start_thread().stack_size) << ";\n";
    for (const auto& segment : elf.segments) {
        out << "        program.segments.push_back({" << hex32(segment.vaddr) << ", " << hex32(segment.memsz) << "});\n";
    }
    for (const auto& import : elf.imports) {
        if (!import.is_variable) continue;
        out << "        program.variables.push_back({\"" << escape_json(import.library) << "\", " << hex32(import.nid) << ", "
            << hex32(import.linked_to) << ", {";
        for (const auto& use : import.uses) out << "{" << int{use.type} << ", " << hex32(use.address) << "}, ";
        out << "}});\n";
    }
    for (const auto& entry : elf.exports) {
        if (entry.is_variable && entry.library != "root") {
            out << "        program.offered_variables.push_back({\"" << escape_json(entry.library) << "\", " << hex32(entry.nid) << ", "
                << hex32(entry.target_addr) << "});\n";
        }
        if (entry.library == "root" || entry.is_variable) continue;
        out << "        dispatch.register_export(\"" << escape_json(entry.library) << "\", " << hex32(entry.nid) << ", "
            << hex32(entry.target_addr) << ");\n";
    }
    return out.str();
}

/// Writes the functions of a program or module into `files` and declares them in `<base>.hpp`.
void emit_functions(const loader::LoadedElf& elf, const CfgResult& cfg, const fs::path& out_dir, const std::string& base,
                    const std::string& space, SourceFiles& files, EmitSummary& summary, bool loaded = true) {
    summary.unknown_opcodes += cfg.unknown_opcodes;
    summary.vfpu_opcodes += cfg.vfpu_opcodes;

    // 1. Header
    std::ostringstream hpp;
    hpp << "#pragma once\n\n"
        << "#include \"runtime/cpu_context.hpp\"\n\n"
        << "namespace anypsp {\nclass DispatchTable;\n}\n\n"
        << (space.empty() ? "" : "namespace " + space + " {\n\n")
        << "void anypsp_register_recompiled_functions(anypsp::DispatchTable& table);\n"
        << "void anypsp_register_inner_entries(anypsp::DispatchTable& table);\n\n";
    for (const auto& [addr, fn] : cfg.functions) {
        hpp << "void " << fn.name << "(anypsp::CpuContext* ctx);\n";
        if (!fn.is_import_stub) hpp << "extern bool " << fn.name << "_replaced;\n";
    }

    // 2. Source
    std::ostringstream& cpp = files.text();
    const auto checksum = [&](uint32_t start, uint32_t end) {
        std::vector<uint8_t> code;
        for (uint32_t at = start; at < end; at += 4u) {
            uint32_t word = 0;
            elf.read_u32(at, word);
            for (int shift = 0; shift < 32; shift += 8) code.push_back(static_cast<uint8_t>(word >> shift));
        }
        return code_checksum(code);
    };
    // A function that jumps over others is only written up to the first of them.
    const auto code_end = [&](const DiscoveredFunction& fn) {
        const auto next = cfg.functions.upper_bound(fn.start);
        return next == cfg.functions.end() ? fn.end : std::min(fn.end, next->first);
    };
    // Jumps forward cannot be part of a loop without others, so they become calls.
    const auto jump_away = [&](uint32_t from, uint32_t target) {
        const auto it = target > from ? cfg.functions.find(target) : cfg.functions.end();
        return (it != cfg.functions.end() ? it->second.name + "(ctx);" : "anypsp::jump(ctx, " + hex32(target) + ");") +
               " return;";
    };
    // Written at the end, when all entries are known.
    std::ostringstream entries;
    cpp << "void anypsp_register_recompiled_functions(anypsp::DispatchTable& table) {\n"
        << "    struct Entry { uint32_t address, size; uint64_t checksum; anypsp::GuestFunc function; bool* replaced; };\n"
        << "    static const Entry entries[] = {\n";
    for (const auto& [addr, fn] : cfg.functions) {
        // Import stubs are not code of the program: the PSP rewrites them when it loads it.
        const uint32_t size = fn.is_import_stub ? 0u : code_end(fn) - fn.start;
        cpp << "        {" << hex32(addr) << ", " << size << "u, " << (size != 0u ? checksum(addr, code_end(fn)) : 0u) << "u, &"
            << fn.name << ", " << (fn.is_import_stub ? "nullptr" : "&" + fn.name + "_replaced") << "},\n";
    }
    cpp << "        {0, 0, 0, nullptr, nullptr}};\n"
        << "    for (const Entry* e = entries; e->function; ++e) {\n"
        << "        if (e->size != 0u) table.register_code(e->address, e->size, e->checksum, e->function, e->replaced" << (loaded ? "" : ", false") << ");\n"
        << "        else table.register_function(e->address, e->function);\n"
        << "    }\n"
        << "    anypsp_register_inner_entries(table);\n"
        << "}\n\n";

    std::unordered_set<uint32_t> setjmps;
    for (const auto& [addr, fn] : cfg.functions) {
        if (jump_function(elf, fn) == JumpFunction::kSetjmp) setjmps.insert(addr);
    }

    for (const auto& [addr, fn] : cfg.functions) {
        if (fn.is_import_stub) {
            ++summary.import_stubs_emitted;
            cpp << "// Import stub: " << fn.import_library << " NID " << hex32(fn.import_nid) << "\n"
                << "void " << fn.name << "(anypsp::CpuContext* ctx) {\n"
                << "    ctx->pc = " << hex32(addr) << ";\n"
                << "    ctx->ll_bit = false;\n"
                << "    if (ctx->nids) {\n"
                << "        static const auto* const e = ctx->nids->lookup(\"" << fn.import_library
                << "\", " << hex32(fn.import_nid) << ");\n"
                << "        if (e && e->handler && e->implemented) {\n"
                << "            ++e->calls; e->handler(ctx); ctx->r[0] = 0; return; }\n"
                << "    }\n"
                << "    anypsp::call_guest_import(ctx, \"" << fn.import_library << "\", "
                << hex32(fn.import_nid) << ");\n"
                << "}\n\n";
            files.end_function();
            continue;
        }

        ++summary.functions_emitted;
        // Pre-compute which internal labels are actually reachable/emitted in this linear pass
        // so we never emit a `goto` to an undefined label (e.g., delay-slot or split target).
        std::unordered_set<uint32_t> emitted_labels;
        bool reads_fcr31 = false;
        std::vector<uint32_t> links; // branches that link to a label in this function
        std::vector<uint32_t> resume_points; // where calls of setjmp return, also later on
        const bool is_longjmp = jump_function(elf, fn) == JumpFunction::kLongjmp;
        for (uint32_t scan = fn.start; scan < fn.end; ) {
            if (scan != fn.start && cfg.functions.count(scan) != 0) {
                break;
            }
            if (fn.internal_labels.count(scan) != 0) {
                emitted_labels.insert(scan);
            }
            uint32_t scan_raw = 0;
            if (!elf.read_u32(scan, scan_raw)) {
                break;
            }
            const auto scan_insn = mips::decode(scan_raw, scan);
            if (scan_insn.op == mips::Op::FpuCfc1 && scan_insn.rd == 31) reads_fcr31 = true;
            if (scan_insn.is_call && scan_insn.op != mips::Op::Jal && scan_insn.op != mips::Op::Jalr) {
                links.push_back(scan);
            }
            if (scan_insn.op == mips::Op::Jal && setjmps.count(scan_insn.branch_target()) != 0 &&
                scan + 8u < fn.end && cfg.functions.count(scan + 8u) == 0) {
                resume_points.push_back(scan + 8u);
                emitted_labels.insert(scan + 8u);
            }
            scan += scan_insn.has_delay_slot ? 8u : 4u;
        }
        std::vector<uint32_t> inner; // the entries that have a label
        std::copy_if(fn.entries.begin(), fn.entries.end(), std::back_inserter(inner),
                     [&](uint32_t pc) { return emitted_labels.count(pc) != 0; });
        std::erase_if(links, [&](uint32_t pc) {
            uint32_t raw = 0;
            return !elf.read_u32(pc, raw) || emitted_labels.count(pc + 8) == 0 ||
                   emitted_labels.count(mips::decode(raw, pc).branch_target()) == 0;
        });

        cpp << "// Function at " << hex32(fn.start) << " .. " << hex32(fn.end) << "\n"
            << "bool " << fn.name << "_replaced = false;\n"
            << (resume_points.empty() && inner.empty() ? "void " + fn.name + "(anypsp::CpuContext* ctx) {\n"
                                      : "static void " + fn.name + "_from(anypsp::CpuContext* ctx, uint32_t resume) {\n")
            << "    if (" << (resume_points.empty() && inner.empty() ? "" : "resume == 0u && ")
            << fn.name << "_replaced) [[unlikely]] return anypsp::run_replaced_code(ctx, " << hex32(fn.start) << ");\n"
            << "    ctx->r[0] = 0;\n";
        if (!resume_points.empty() || !inner.empty()) {
            std::set<uint32_t> starts(resume_points.begin(), resume_points.end());
            starts.insert(inner.begin(), inner.end());
            cpp << "    switch (resume) {\n";
            for (const uint32_t at : starts) {
                cpp << "    case " << hex32(at) << ": goto " << label_name(at) << ";\n";
            }
            cpp << "    default: break;\n    }\n";
        }

        bool runs_on = false; // whether the last instruction leads to the one behind it
        for (uint32_t pc = fn.start; pc < fn.end || runs_on; ) {
            if (pc != fn.start && cfg.functions.count(pc) != 0) {
                if (runs_on) cpp << "    " << cfg.functions.at(pc).name << "(ctx);\n    return;\n";
                break;
            }
            if (pc >= fn.end) {
                cpp << "    " << jump_away(pc - 4u, pc) << "\n";
                break;
            }
            runs_on = true;
            if (emitted_labels.count(pc) != 0) {
                cpp << label_name(pc) << ":\n";
            }
            uint32_t raw = 0;
            if (!elf.read_u32(pc, raw)) {
                break;
            }
            const auto insn = mips::decode(raw, pc);
            cpp << "    // " << hex32(pc) << ": " << mips::disassemble(insn) << "\n";

            if (insn.has_delay_slot) {
                uint32_t delay_raw = 0;
                elf.read_u32(pc + 4, delay_raw);
                const auto delay_insn = mips::decode(delay_raw, pc + 4);
                if (delay_insn.has_delay_slot) { // rare, and with rules of its own
                    cpp << "    anypsp::run_interpreter(ctx, " << hex32(pc) << "); return;\n";
                    runs_on = false;
                    pc += 8;
                    continue;
                }
                const std::string delay_code = emit_non_branch(delay_insn, reads_fcr31);

                runs_on = insn.op != mips::Op::Jr && insn.op != mips::Op::J;
                if (insn.op == mips::Op::Jal) {
                    const uint32_t target = insn.branch_target();
                    cpp << "    ctx->r[31] = " << hex32(pc + 8) << ";\n";
                    if (!delay_code.empty()) {
                        cpp << "    " << delay_code << "\n";
                    }
                    auto it = cfg.functions.find(target);
                    if (it != cfg.functions.end()) {
                        cpp << (it->second.is_import_stub ? "    " + it->second.name + "(ctx);\n"
                                                          : "    anypsp::call(ctx, &" + it->second.name + ");\n");
                    } else {
                        cpp << "    anypsp::dispatch(ctx, " << hex32(target) << ");\n";
                    }
                } else if (insn.op == mips::Op::Jr) {
                    cpp << "    { const uint32_t _tgt = ctx->r[" << static_cast<int>(insn.rs) << "] & ~3u;\n";
                    if (!delay_code.empty()) {
                        cpp << "      " << delay_code << "\n";
                    }
                    if (insn.is_return && is_longjmp) {
                        cpp << "      anypsp::guest_longjmp(ctx, _tgt); }\n";
                    } else if (insn.is_return) {
                        for (const uint32_t link : links) {
                            cpp << "      if (_tgt == " << hex32(link + 8) << ") goto "
                                << label_name(link + 8) << ";\n";
                        }
                        cpp << "      return; }\n";
                    } else {
                        std::set<uint32_t> targets(inner.begin(), inner.end());
                        const auto cases = fn.jump_tables.find(pc);
                        if (cases != fn.jump_tables.end()) targets.insert(cases->second.begin(), cases->second.end());
                        std::erase_if(targets, [&](uint32_t target) { return emitted_labels.count(target) == 0; });
                        if (!targets.empty()) {
                            cpp << "      switch (_tgt) {\n";
                            for (const uint32_t target : targets) {
                                cpp << "      case " << hex32(target) << ": goto " << label_name(target) << ";\n";
                            }
                            cpp << "      default: break; }\n";
                        }
                        cpp << "      anypsp::jump(ctx, _tgt); return; }\n";
                    }
                } else if (insn.op == mips::Op::Jalr) {
                    cpp << "    { const uint32_t _tgt = ctx->r[" << static_cast<int>(insn.rs) << "] & ~3u;\n";
                    if (insn.rd != 0) {
                        cpp << "      ctx->r[" << static_cast<int>(insn.rd) << "] = " << hex32(pc + 8) << ";\n";
                    }
                    if (!delay_code.empty()) {
                        cpp << "      " << delay_code << "\n";
                    }
                    cpp << "      anypsp::dispatch(ctx, _tgt); }\n";
                } else if (insn.op == mips::Op::J) {
                    const uint32_t target = insn.branch_target();
                    if (!delay_code.empty()) {
                        cpp << "    " << delay_code << "\n";
                    }
                    if (emitted_labels.count(target) != 0) {
                        cpp << "    " << (target <= pc ? "anypsp::poll(ctx); " : "") << "goto "
                            << label_name(target) << ";\n";
                    } else {
                        cpp << "    " << jump_away(pc, target) << "\n";
                    }
                } else {
                    const uint32_t target = insn.branch_target();
                    const std::string cond = branch_condition(insn);
                    const bool local = emitted_labels.count(target) != 0 &&
                                       (!insn.is_call || std::find(links.begin(), links.end(), pc) != links.end());
                    const std::string jump = local
                        ? (target <= pc ? "anypsp::poll(ctx); goto " : "goto ") + label_name(target) + ";"
                        : insn.is_call ? "anypsp::dispatch(ctx, " + hex32(target) + ");" : jump_away(pc, target);
                    const std::string delay = delay_code.empty() ? "" : delay_code + " ";
                    cpp << "    { const bool _taken = (" << cond << ");\n";
                    // The link register is written whether or not the branch is taken.
                    if (insn.is_call) {
                        cpp << "      ctx->r[31] = " << hex32(pc + 8) << ";\n";
                    }
                    if (insn.is_branch_likely) {
                        cpp << "      if (_taken) { " << delay << jump << " } }\n";
                    } else {
                        cpp << "      " << delay << "\n"
                            << "      if (_taken) { " << jump << " } }\n";
                    }
                }

                pc += 8;
                continue;
            }

            const std::string code = emit_non_branch(insn, reads_fcr31);
            if (!code.empty()) {
                cpp << "    " << code << "\n";
            }
            pc += 4;
        }
        cpp << "}\n\n";
        if (!resume_points.empty()) {
            cpp << "void " << fn.name << "(anypsp::CpuContext* ctx) {\n"
                << "    const anypsp::LongjmpFrame frame(ctx, {";
            for (size_t i = 0; i < resume_points.size(); ++i) cpp << (i != 0 ? ", " : "") << hex32(resume_points[i]);
            cpp << "});\n"
                << "    for (uint32_t resume = 0;;) {\n"
                << "        try {\n"
                << "            return " << fn.name << "_from(ctx, resume);\n"
                << "        } catch (const anypsp::GuestLongjmp& jump) {\n"
                << "            if (!frame.catches(jump)) throw;\n"
                << "            resume = jump.pc;\n"
                << "        }\n"
                << "    }\n"
                << "}\n\n";
        } else if (!inner.empty()) {
            cpp << "void " << fn.name << "(anypsp::CpuContext* ctx) { " << fn.name << "_from(ctx, 0); }\n\n";
        }
        for (const uint32_t at : inner) {
            const std::string name = "entry" + label_name(at).substr(1);
            hpp << "void " << name << "(anypsp::CpuContext* ctx);\n";
            cpp << "void " << name << "(anypsp::CpuContext* ctx) { " << fn.name << "_from(ctx, " << hex32(at) << "); }\n\n";
            entries << "    table.register_code(" << hex32(at) << ", " << code_end(fn) - at << "u, " << checksum(at, code_end(fn)) << "u, &"
                    << name << (loaded ? "" : ", nullptr, false") << ");\n";
        }
        files.end_function();
    }
    cpp << "void anypsp_register_inner_entries([[maybe_unused]] anypsp::DispatchTable& table) {\n" << entries.str() << "}\n";
    files.finish();
    if (!space.empty()) hpp << "} // namespace " << space << "\n";
    write_text_file(out_dir / (base + ".hpp"), hpp.str());
}

} // namespace

EmitSummary emit_cpp_project(const loader::LoadedElf& elf, const CfgResult& cfg,
                             const EmitOptions& options) {
    const fs::path out_dir(options.output_dir);
    fs::create_directories(out_dir);

    EmitSummary summary;
    SourceFiles files(out_dir, "recomp_funcs", "");
    emit_functions(elf, cfg, out_dir, "recomp_funcs", "", files, summary);
    std::vector<std::string> sources = files.names();
    std::ostringstream module_headers, module_list;
    for (size_t i = 0; i < options.modules.size(); ++i) {
        const auto& module = options.modules[i];
        const std::string name = "recomp_module" + std::to_string(i + 1u);
        SourceFiles module_files(out_dir, name, name);
        emit_functions(module.elf, module.cfg, out_dir, name, name, module_files, summary, module.is_module);
        sources.insert(sources.end(), module_files.names().begin(), module_files.names().end());
        module_headers << "#include \"" << name << ".hpp\"\n";
        if (!module.is_module) {
            module_list << "    if (!other) " << name << "::anypsp_register_recompiled_functions(dispatch);\n";
            continue;
        }
        module_list << "    anypsp::prx::add_recompiled_module(" << module.checksum << "u, " << hex32(module.address) << ", &"
                    << name << "::anypsp_register_recompiled_functions);\n";
    }

    // 3. main.cpp bootstrap
    std::ostringstream main_cpp;

    main_cpp << "#include \"recomp_funcs.hpp\"\n"
             << module_headers.str()
             << "#include \"runtime/cpu_context.hpp\"\n"
             << "#include \"runtime/dispatch.hpp\"\n"
             << "#include \"runtime/guest_memory.hpp\"\n"
             << "#include \"runtime/run_report.hpp\"\n"
             << "#include \"runtime/win32_window.hpp\"\n"
             << "#include \"libs/nid/nid_registry.hpp\"\n"
             << "#include \"libs/prx/prx_registry.hpp\"\n"
             << "#include \"runtime/code_recorder.hpp\"\n"
             << "#include \"libs/prx/sceDisplay/sce_display.hpp\"\n"
             << "#include \"libs/prx/sceIo/sce_io.hpp\"\n"
             << "#include \"libs/prx/sceUtility/sce_utility.hpp\"\n"
             << "#include \"libs/prx/sceKernel/kernel_threadman.hpp\"\n"
             << "#include \"libs/prx/sceKernel/load_exec.hpp\"\n"
             << "#include \"libs/prx/sceKernel/module_manager.hpp\"\n\n"
             << "#include <cstdlib>\n"
             << "#include <cstring>\n"
             << "#include <iostream>\n"
             << "#include <memory>\n"
             << "#include <string>\n"
             << "#include <vector>\n\n"
             << "static int run(int argc, char** argv) {\n"
             << "    bool use_window = false, full_screen = false;\n"
             << "    const char* dump_frame_path = nullptr;\n"
             << "    const char* vfs_root = \"anypsp_root\"; // holds ms0/ and disc0/\n"
             << "    const char* disc_image = "
             << (options.disc_image.empty() ? "nullptr" : cpp_string(options.disc_image))
             << "; // an ISO or CSO file instead of disc0/\n"
             << "    const char* report_path = \"\";\n"
             << "    const char* keep_folder = \"\"; // for code that the program loads\n"
             << "    const char* start_request = nullptr; // from another program that starts this one\n"
             << "    uint32_t max_vblanks = 0;\n"
             << "    for (int i = 1; i < argc; ++i) {\n"
             << "        if (std::strcmp(argv[i], \"--window\") == 0) use_window = true;\n"
             << "        else if (std::strcmp(argv[i], \"--full-screen\") == 0) use_window = full_screen = true;\n"
             << "        else if (std::strcmp(argv[i], \"--root\") == 0 && i + 1 < argc) vfs_root = argv[++i];\n"
             << "        else if (std::strcmp(argv[i], \"--system-folder\") == 0 && i + 1 < argc) anypsp::prx::set_system_folder(argv[++i]);\n"
             << "        else if (std::strcmp(argv[i], \"--disc\") == 0 && i + 1 < argc) disc_image = argv[++i];\n"
             << "        else if (std::strcmp(argv[i], \"--confirm-deletes\") == 0) anypsp::prx::set_confirm_deletes(true);\n"
             << "        else if (std::strcmp(argv[i], \"--system-settings\") == 0 && i + 1 < argc) anypsp::prx::set_system_settings_folder(argv[++i]);\n"
             << "        else if (std::strcmp(argv[i], \"--osk-text\") == 0 && i + 1 < argc) anypsp::prx::set_osk_text(argv[++i]);\n"
             << "        else if (std::strcmp(argv[i], anypsp::prx::kStartOption) == 0 && i + 1 < argc) start_request = argv[++i];\n"
             << "        else if (std::strcmp(argv[i], \"--keep-modules\") == 0 && i + 1 < argc) anypsp::prx::keep_modules(keep_folder = argv[++i]);\n"
             << "        else if (std::strcmp(argv[i], \"--report\") == 0 && i + 1 < argc) report_path = argv[++i];\n"
             << "        else if (std::strcmp(argv[i], \"--dump-frame\") == 0 && i + 1 < argc) dump_frame_path = argv[++i];\n"
             << "        else if (std::strcmp(argv[i], \"--max-vblanks\") == 0 && i + 1 < argc) max_vblanks = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));\n"
             << "    }\n"
             << "    try {\n"
             << "        anypsp::prx::set_vfs_root(vfs_root);\n"
             << "        if (disc_image) anypsp::prx::set_disc_image(disc_image);\n"
             << "        if (start_request) anypsp::prx::take_start_request(start_request);\n"
             << "    } catch (const std::exception& ex) {\n"
             << "        std::cerr << \"[AnyPSP] \" << ex.what() << \"\\n\";\n"
             << "        return 1;\n"
             << "    }\n"
             << "    if (dump_frame_path || max_vblanks > 0) {\n"
             << "        anypsp::prx::set_display_dump_config(dump_frame_path, max_vblanks ? max_vblanks : 3u, max_vblanks);\n"
             << "    }\n"
             << "    std::unique_ptr<anypsp::NativeWindow> live_win;\n"
             << "    if (use_window) {\n"
             << "        anypsp::HostSettings settings = anypsp::load_settings(std::string(vfs_root) + \"/anypsp.ini\");\n"
             << "        settings.full_screen |= full_screen;\n"
             << "        live_win = std::make_unique<anypsp::NativeWindow>(480, 272, "
             << cpp_string(options.title.empty() ? "AnyPSP" : options.title) << ", settings);\n"
             << "        anypsp::prx::set_display_window(live_win.get());\n"
             << "    }\n"
             << "    anypsp::GuestMemory mem;\n"
             << "    anypsp::nid::NidRegistry nids;\n"
             << "    anypsp::DispatchTable dispatch;\n"
             << "    anypsp::prx::register_all_prx_modules(nids);\n"
             << "    const bool other = anypsp::prx::start_request_is_for_other(" << options.checksum << "u);\n"
             << "    if (!other) anypsp_register_recompiled_functions(dispatch);\n"
             << module_list.str()
             << "    anypsp::RunReport report(report_path, nids, dispatch);\n"
             << "    const anypsp::CodeRecorder recorder(keep_folder, mem, dispatch);\n\n";

    const char* const own_path =
        elf.module_info.name == "vsh_module" ? "nullptr" // the PSP's menu
        : options.disc_image.empty()         ? "\"ms0:/PSP/GAME/HOMEBREW/EBOOT.PBP\""
                                             : "\"disc0:/PSP_GAME/SYSDIR/EBOOT.BIN\"";
    main_cpp << "    anypsp::CpuContext ctx;\n"
             << "    try {\n"
             << "        ctx.mem = &mem;\n"
             << "        ctx.nids = &nids;\n"
             << "        ctx.dispatch_table = &dispatch;\n"
             << "        if (other) return anypsp::prx::run_requested_program(&ctx);\n"
             << (options.large_memory ? "        mem.use_large_memory();\n" : "")
             << "        anypsp::prx::write_start_arguments(&ctx, " << own_path << ");\n\n";

    // The program's data, eight bytes to a number, which compiles much faster than single bytes.
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < elf.segments.size(); ++i) {
        const auto& data = elf.segments[i].data;
        if (data.empty()) continue;
        std::string words;
        words.reserve(data.size() * 5u / 2u + 64u);
        for (size_t at = 0; at < data.size(); at += 8u) {
            words += at % 64u == 0u ? "\n            0x" : " 0x";
            for (size_t b = 8; b-- > 0u;) {
                const uint8_t byte = at + b < data.size() ? data[at + b] : uint8_t{0};
                words.push_back(kHex[byte >> 4]);
                words.push_back(kHex[byte & 0xFu]);
            }
            words += "u,";
        }
        main_cpp << "        static const uint64_t seg_" << i << "[] = {" << words << "\n        };\n"
                 << "        mem.write_block(" << hex32(elf.segments[i].vaddr) << ", seg_" << i << ", " << data.size()
                 << "u);\n\n";
    }

    if (std::any_of(options.modules.begin(), options.modules.end(), [](const auto& module) { return !module.is_module; })) {
        main_cpp << "        dispatch.check_code(mem); // finds code that is among the data from the start\n";
    }
    main_cpp << "        ctx.r[28] = " << hex32(elf.module_info.gp_value) << "; // GP\n"
             << "        ctx.pc = " << hex32(elf.entry_point) << ";\n\n"
             << program_info(elf)
             << "        return anypsp::prx::run_guest_main(&ctx, " << hex32(elf.entry_point) << ", program);\n"
             << "    } catch (const std::exception& ex) {\n"
             << "        report.set_error(ctx, ex);\n"
             << "        std::cerr << \"[AnyPSP runtime error] \" << ex.what() << \"\\n\";\n"
             << "        std::cerr << std::hex << \"  pc=0x\" << ctx.pc << \" ra=0x\" << ctx.r[31]"
             << " << \" sp=0x\" << ctx.r[29] << \" gp=0x\" << ctx.r[28] << \"\\n\";\n"
             << "        std::cerr << std::hex << \"  a0=0x\" << ctx.r[4] << \" a1=0x\" << ctx.r[5]"
             << " << \" a2=0x\" << ctx.r[6] << \" a3=0x\" << ctx.r[7] << \"\\n\";\n"
             << "        if (!ctx.call_stack.empty()) {\n"
             << "            std::cerr << \"  call_stack:\";\n"
             << "            for (auto it = ctx.call_stack.rbegin(); it != ctx.call_stack.rend(); ++it) {\n"
             << "                std::cerr << \" 0x\" << std::hex << *it;\n"
             << "            }\n"
             << "            std::cerr << \"\\n\";\n"
             << "        }\n"
             << "        return 1;\n"
             << "    }\n"
             << "    return 0;\n"
             << "}\n\n"
             << "int main(int argc, char** argv) { return anypsp::prx::run_programs(argc, argv, &run); }\n";
    write_text_file(out_dir / "main.cpp", main_cpp.str());

    // 4. Generated CMakeLists.txt
    std::ostringstream cmake;
    cmake << "cmake_minimum_required(VERSION 3.22)\n"
          << "project(AnyPSPRecompiled LANGUAGES CXX)\n"
          << "set(CMAKE_CXX_STANDARD 20)\n"
          << "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
          << "if(NOT DEFINED ANYPSP_SOURCE_DIR)\n"
          << "    message(FATAL_ERROR \"Set -DANYPSP_SOURCE_DIR=<path to AnyPSP>\")\n"
          << "endif()\n"
          << "add_subdirectory(${ANYPSP_SOURCE_DIR} ${CMAKE_BINARY_DIR}/anypsp_core)\n"
          << "add_executable(recompiled_app main.cpp";
    for (const auto& name : sources) cmake << "\n    " << name;
    cmake << ")\n"
          << "if(MSVC)\n    target_compile_options(recompiled_app PRIVATE /MP /bigobj)\nendif()\n"
          << "target_include_directories(recompiled_app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})\n"
          << "target_link_libraries(recompiled_app PRIVATE anypsp_prx anypsp_runtime anypsp_nid anypsp_gpu anypsp_mips)\n";
    write_text_file(out_dir / "CMakeLists.txt", cmake.str());

    // An earlier run may have had other modules, or more files.
    std::vector<fs::path> old;
    for (const auto& entry : fs::directory_iterator(out_dir)) {
        const fs::path file = entry.path().filename();
        if (!file.string().starts_with("recomp_") || (file.extension() != ".cpp" && file.extension() != ".hpp")) continue;
        if (std::find(sources.begin(), sources.end(), fs::path(file).replace_extension(".cpp").string()) == sources.end()) old.push_back(entry.path());
    }
    for (const auto& path : old) fs::remove(path);

    // 5. Optional JSON report
    if (options.emit_report) {
        std::ostringstream rep;
        rep << "{\n"
            << "  \"input\": \"" << escape_json(options.input_elf_path) << "\",\n"
            << "  \"entry_point\": \"" << hex32(elf.entry_point) << "\",\n"
            << "  \"functions_emitted\": " << summary.functions_emitted << ",\n"
            << "  \"import_stubs_emitted\": " << summary.import_stubs_emitted << ",\n"
            << "  \"unknown_opcodes\": " << summary.unknown_opcodes << ",\n"
            << "  \"vfpu_opcodes\": " << summary.vfpu_opcodes << "\n"
            << "}\n";
        write_text_file(out_dir / "recomp_report.json", rep.str());
    }

    return summary;
}

} // namespace anypsp::recompiler
