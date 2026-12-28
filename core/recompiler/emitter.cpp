#include "recompiler/emitter.hpp"
#include "mips/decoder.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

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

std::string emit_non_branch(const mips::DecodedInsn& d) {
    std::ostringstream o;
    const auto rd = static_cast<int>(d.rd);
    const auto rs = static_cast<int>(d.rs);
    const auto rt = static_cast<int>(d.rt);
    const auto fpr = [](int index) { return "ctx->f[" + std::to_string(index) + "]"; };
    const std::string fs = fpr(d.rd), ft = fpr(d.rt), fd = fpr(d.sa);

    switch (d.op) {
    case mips::Op::Nop:
    case mips::Op::Sync:
    case mips::Op::Cache:
        o << "/* " << mips::op_name(d.op) << " */";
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
    case mips::Op::FpuAddS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = ctx->f[" << rd << "] + ctx->f[" << rt << "];";
        break;
    case mips::Op::FpuSubS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = ctx->f[" << rd << "] - ctx->f[" << rt << "];";
        break;
    case mips::Op::FpuMulS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = ctx->f[" << rd << "] * ctx->f[" << rt << "];";
        break;
    case mips::Op::FpuDivS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = ctx->f[" << rd << "] / ctx->f[" << rt << "];";
        break;
    case mips::Op::FpuSqrtS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = std::sqrt(ctx->f[" << rd << "]);";
        break;
    case mips::Op::FpuAbsS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = std::fabs(ctx->f[" << rd << "]);";
        break;
    case mips::Op::FpuMovS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = ctx->f[" << rd << "];";
        break;
    case mips::Op::FpuNegS:
        o << "ctx->f[" << static_cast<int>(d.sa) << "] = -ctx->f[" << rd << "];";
        break;
    case mips::Op::Mult:
        o << "{ int64_t p = static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rs << "])) * static_cast<int64_t>(static_cast<int32_t>(ctx->r[" << rt << "])); ctx->lo = static_cast<uint32_t>(p); ctx->hi = static_cast<uint32_t>(p >> 32); }";
        break;
    case mips::Op::Multu:
        o << "{ uint64_t p = static_cast<uint64_t>(ctx->r[" << rs << "]) * static_cast<uint64_t>(ctx->r[" << rt << "]); ctx->lo = static_cast<uint32_t>(p); ctx->hi = static_cast<uint32_t>(p >> 32); }";
        break;
    case mips::Op::Div:
        o << "if (ctx->r[" << rt << "] != 0) { const int32_t _n = static_cast<int32_t>(ctx->r[" << rs << "]); const int32_t _d = static_cast<int32_t>(ctx->r[" << rt << "]); if (_n == INT32_MIN && _d == -1) { ctx->lo = static_cast<uint32_t>(INT32_MIN); ctx->hi = 0u; } else { ctx->lo = static_cast<uint32_t>(_n / _d); ctx->hi = static_cast<uint32_t>(_n % _d); } }";
        break;
    case mips::Op::Divu:
        o << "if (ctx->r[" << rt << "] != 0) { ctx->lo = ctx->r[" << rs << "] / ctx->r[" << rt << "]; ctx->hi = ctx->r[" << rs << "] % ctx->r[" << rt << "]; }";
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
        o << " } ctx->ll_bit = false;";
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
    case mips::Op::FpuCvtSW: o << fd << " = static_cast<float>(std::bit_cast<int32_t>(" << fs << "));"; break;
    case mips::Op::FpuCvtWS: o << fd << " = anypsp::fpu_cvt_w(ctx, " << fs << ");"; break;
    case mips::Op::FpuRoundWS: o << fd << " = anypsp::fpu_int_bits(::rintf(" << fs << "));"; break;
    case mips::Op::FpuTruncWS: o << fd << " = anypsp::fpu_int_bits(::truncf(" << fs << "));"; break;
    case mips::Op::FpuCeilWS: o << fd << " = anypsp::fpu_int_bits(::ceilf(" << fs << "));"; break;
    case mips::Op::FpuFloorWS: o << fd << " = anypsp::fpu_int_bits(::floorf(" << fs << "));"; break;
    // C++ comparisons are false for NaN, which is the "ordered" form; the
    // unordered forms are the negation of the opposite comparison.
    case mips::Op::FpuCEqS: o << "anypsp::set_fpu_condition(ctx, " << fs << " == " << ft << ");"; break;
    case mips::Op::FpuCLtS:
    case mips::Op::FpuCOltS: o << "anypsp::set_fpu_condition(ctx, " << fs << " < " << ft << ");"; break;
    case mips::Op::FpuCLeS:
    case mips::Op::FpuCOleS: o << "anypsp::set_fpu_condition(ctx, " << fs << " <= " << ft << ");"; break;
    case mips::Op::FpuCUltS: o << "anypsp::set_fpu_condition(ctx, !(" << fs << " >= " << ft << "));"; break;
    case mips::Op::FpuCUleS: o << "anypsp::set_fpu_condition(ctx, !(" << fs << " > " << ft << "));"; break;
    case mips::Op::FpuCUnS: o << "anypsp::set_fpu_condition(ctx, std::isunordered(" << fs << ", " << ft << "));"; break;
    default:
        // Fallback to interpreter for unlifted/VFPU instructions.
        o << "anypsp::interpret_one(ctx, " << hex32(d.raw) << ", " << hex32(d.pc) << ");";
        break;
    }
    return o.str();
}

std::string branch_condition(const mips::DecodedInsn& d) {
    const auto rs = static_cast<int>(d.rs);
    const auto rt = static_cast<int>(d.rt);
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
    default:
        // Never guess: a wrong condition silently corrupts program logic.
        throw std::runtime_error("No branch condition for " + std::string(mips::op_name(d.op)) + " at " + hex32(d.pc));
    }
}

void write_text_file(const fs::path& path, const std::string& content) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        throw std::runtime_error("Failed to write output file: " + path.string());
    }
    ofs << content;
}

} // namespace

EmitSummary emit_cpp_project(const loader::LoadedElf& elf, const CfgResult& cfg,
                             const EmitOptions& options) {
    const fs::path out_dir(options.output_dir);
    fs::create_directories(out_dir);

    EmitSummary summary;
    summary.unknown_opcodes = cfg.unknown_opcodes;
    summary.vfpu_opcodes = cfg.vfpu_opcodes;

    // 1. Header
    std::ostringstream hpp;
    hpp << "#pragma once\n\n"
        << "#include \"runtime/cpu_context.hpp\"\n\n"
        << "void anypsp_register_recompiled_functions(anypsp::DispatchTable& table);\n\n";
    for (const auto& [addr, fn] : cfg.functions) {
        hpp << "void " << fn.name << "(anypsp::CpuContext* ctx);\n";
    }
    write_text_file(out_dir / "recomp_funcs.hpp", hpp.str());

    // 2. Source
    std::ostringstream cpp;
    cpp << "#include \"recomp_funcs.hpp\"\n"
        << "#include \"runtime/dispatch.hpp\"\n"
        << "#include \"runtime/fpu.hpp\"\n"
        << "#include \"runtime/guest_memory.hpp\"\n"
        << "#include \"runtime/interpreter.hpp\"\n"
        << "#include \"libs/nid/nid_registry.hpp\"\n\n"
        << "#include <algorithm>\n"
        << "#include <bit>\n"
        << "#include <climits>\n"
        << "#include <cmath>\n\n";

    cpp << "void anypsp_register_recompiled_functions(anypsp::DispatchTable& table) {\n";
    for (const auto& [addr, fn] : cfg.functions) {
        cpp << "    table.register_function(" << hex32(addr) << ", &" << fn.name << ");\n";
    }
    cpp << "}\n\n";

    for (const auto& [addr, fn] : cfg.functions) {
        if (fn.is_import_stub) {
            ++summary.import_stubs_emitted;
            cpp << "// Import stub: " << fn.import_library << " NID " << hex32(fn.import_nid) << "\n"
                << "void " << fn.name << "(anypsp::CpuContext* ctx) {\n"
                << "    ctx->pc = " << hex32(addr) << ";\n"
                << "    if (ctx->nids) {\n"
                << "        if (const auto* e = ctx->nids->lookup(\"" << fn.import_library
                << "\", " << hex32(fn.import_nid) << ")) {\n"
                << "            if (e->handler && e->implemented) { e->handler(ctx); ctx->r[0] = 0; return; }\n"
                << "        }\n"
                << "    }\n"
                << "    ctx->report_missing_nid(\"" << fn.import_library << "\", "
                << hex32(fn.import_nid) << ", \"\");\n"
                << "}\n\n";
            continue;
        }

        ++summary.functions_emitted;
        // Pre-compute which internal labels are actually reachable/emitted in this linear pass
        // so we never emit a `goto` to an undefined label (e.g., delay-slot or split target).
        std::unordered_set<uint32_t> emitted_labels;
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
            scan += scan_insn.has_delay_slot ? 8u : 4u;
        }

        cpp << "// Function at " << hex32(fn.start) << " .. " << hex32(fn.end) << "\n"
            << "void " << fn.name << "(anypsp::CpuContext* ctx) {\n"
            << "    ctx->r[0] = 0;\n";

        for (uint32_t pc = fn.start; pc < fn.end; ) {
            if (pc != fn.start && cfg.functions.count(pc) != 0) {
                cpp << "    anypsp::dispatch(ctx, " << hex32(pc) << ");\n"
                    << "    return;\n";
                break;
            }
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
                const std::string delay_code = emit_non_branch(delay_insn);

                if (insn.op == mips::Op::Jal) {
                    const uint32_t target = insn.branch_target();
                    cpp << "    ctx->r[31] = " << hex32(pc + 8) << ";\n";
                    if (!delay_code.empty()) {
                        cpp << "    " << delay_code << "\n";
                    }
                    cpp << "    ctx->r[0] = 0;\n";
                    auto it = cfg.functions.find(target);
                    if (it != cfg.functions.end()) {
                        cpp << "    " << it->second.name << "(ctx);\n";
                    } else {
                        cpp << "    anypsp::dispatch(ctx, " << hex32(target) << ");\n";
                    }
                } else if (insn.op == mips::Op::Jr) {
                    cpp << "    { const uint32_t _tgt = ctx->r[" << static_cast<int>(insn.rs) << "];\n";
                    if (!delay_code.empty()) {
                        cpp << "      " << delay_code << "\n";
                    }
                    cpp << "      ctx->r[0] = 0;\n";
                    if (insn.is_return) {
                        cpp << "      return; }\n";
                    } else {
                        const auto cases = fn.jump_tables.find(pc);
                        if (cases != fn.jump_tables.end()) {
                            cpp << "      switch (_tgt) {\n";
                            for (const uint32_t target : cases->second) {
                                if (emitted_labels.count(target) == 0) continue;
                                cpp << "      case " << hex32(target) << ": goto " << label_name(target) << ";\n";
                            }
                            cpp << "      default: break; }\n";
                        }
                        cpp << "      anypsp::dispatch(ctx, _tgt); return; }\n";
                    }
                } else if (insn.op == mips::Op::Jalr) {
                    cpp << "    { const uint32_t _tgt = ctx->r[" << static_cast<int>(insn.rs) << "];\n";
                    if (insn.rd != 0) {
                        cpp << "      ctx->r[" << static_cast<int>(insn.rd) << "] = " << hex32(pc + 8) << ";\n";
                    }
                    if (!delay_code.empty()) {
                        cpp << "      " << delay_code << "\n";
                    }
                    cpp << "      ctx->r[0] = 0;\n"
                        << "      anypsp::dispatch(ctx, _tgt); }\n";
                } else if (insn.op == mips::Op::J) {
                    const uint32_t target = insn.branch_target();
                    if (!delay_code.empty()) {
                        cpp << "    " << delay_code << "\n";
                    }
                    cpp << "    ctx->r[0] = 0;\n";
                    if (emitted_labels.count(target) != 0) {
                        cpp << "    goto " << label_name(target) << ";\n";
                    } else {
                        cpp << "    anypsp::dispatch(ctx, " << hex32(target) << ");\n"
                            << "    return;\n";
                    }
                } else {
                    const uint32_t target = insn.branch_target();
                    const std::string cond = branch_condition(insn);
                    if (insn.is_branch_likely) {
                        cpp << "    if (" << cond << ") {\n";
                        if (insn.is_call) {
                            cpp << "        ctx->r[31] = " << hex32(pc + 8) << ";\n";
                        }
                        if (!delay_code.empty()) {
                            cpp << "        " << delay_code << "\n";
                        }
                        cpp << "        ctx->r[0] = 0;\n";
                        if (!insn.is_call && emitted_labels.count(target) != 0) {
                            cpp << "        goto " << label_name(target) << ";\n";
                        } else {
                            cpp << "        anypsp::dispatch(ctx, " << hex32(target) << ");\n";
                            if (!insn.is_call) cpp << "        return;\n";
                        }
                        cpp << "    }\n";
                    } else {
                        cpp << "    { const bool _taken = (" << cond << ");\n";
                        if (insn.is_call) {
                            cpp << "      ctx->r[31] = " << hex32(pc + 8) << ";\n";
                        }
                        if (!delay_code.empty()) {
                            cpp << "      " << delay_code << "\n";
                        }
                        cpp << "      ctx->r[0] = 0;\n";
                        if (!insn.is_call && emitted_labels.count(target) != 0) {
                            cpp << "      if (_taken) goto " << label_name(target) << "; }\n";
                        } else {
                            cpp << "      if (_taken) { anypsp::dispatch(ctx, " << hex32(target) << ");"
                                << (insn.is_call ? "" : " return;") << " } }\n";
                        }
                    }
                }

                pc += 8;
                continue;
            }

            const std::string code = emit_non_branch(insn);
            if (!code.empty()) {
                cpp << "    " << code << "\n";
            }
            cpp << "    ctx->r[0] = 0;\n";
            pc += 4;
        }
        cpp << "}\n\n";
    }

    write_text_file(out_dir / "recomp_funcs.cpp", cpp.str());

    // 3. main.cpp bootstrap
    std::ostringstream main_cpp;
    uint32_t image_end = 0;
    for (const auto& seg : elf.segments) image_end = std::max(image_end, seg.vaddr + seg.memsz);

    main_cpp << "#include \"recomp_funcs.hpp\"\n"
             << "#include \"runtime/cpu_context.hpp\"\n"
             << "#include \"runtime/dispatch.hpp\"\n"
             << "#include \"runtime/guest_memory.hpp\"\n"
             << "#include \"runtime/win32_window.hpp\"\n"
             << "#include \"libs/nid/nid_registry.hpp\"\n"
             << "#include \"libs/prx/prx_registry.hpp\"\n"
             << "#include \"libs/prx/sceDisplay/sce_display.hpp\"\n"
             << "#include \"libs/prx/sceIo/sce_io.hpp\"\n"
             << "#include \"libs/prx/sceKernel/kernel_threadman.hpp\"\n\n"
             << "#include <cstdlib>\n"
             << "#include <cstring>\n"
             << "#include <iostream>\n"
             << "#include <memory>\n"
             << "#include <vector>\n\n"
             << "int main(int argc, char** argv) {\n"
             << "    bool use_window = false;\n"
             << "    const char* dump_frame_path = nullptr;\n"
             << "    const char* vfs_root = \"anypsp_root\"; // holds ms0/ and disc0/\n"
             << "    uint32_t max_vblanks = 0;\n"
             << "    for (int i = 1; i < argc; ++i) {\n"
             << "        if (std::strcmp(argv[i], \"--window\") == 0) use_window = true;\n"
             << "        else if (std::strcmp(argv[i], \"--root\") == 0 && i + 1 < argc) vfs_root = argv[++i];\n"
             << "        else if (std::strcmp(argv[i], \"--dump-frame\") == 0 && i + 1 < argc) dump_frame_path = argv[++i];\n"
             << "        else if (std::strcmp(argv[i], \"--max-vblanks\") == 0 && i + 1 < argc) max_vblanks = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));\n"
             << "    }\n"
             << "    anypsp::prx::set_vfs_root(vfs_root);\n"
             << "    if (dump_frame_path || max_vblanks > 0) {\n"
             << "        anypsp::prx::set_display_dump_config(dump_frame_path, max_vblanks ? max_vblanks : 3u, max_vblanks);\n"
             << "    }\n"
             << "    std::unique_ptr<anypsp::NativeWindow> live_win;\n"
             << "    if (use_window) {\n"
             << "        live_win = std::make_unique<anypsp::NativeWindow>(480, 272, \"AnyPSP\");\n"
             << "        anypsp::prx::set_display_window(live_win.get());\n"
             << "    }\n"
             << "    anypsp::GuestMemory mem;\n"
             << "    anypsp::nid::NidRegistry nids;\n"
             << "    anypsp::DispatchTable dispatch;\n"
             << "    anypsp::prx::register_all_prx_modules(nids);\n"
             << "    anypsp_register_recompiled_functions(dispatch);\n\n";

    main_cpp << "    anypsp::CpuContext ctx;\n"
             << "    try {\n";

    // Embed PT_LOAD segments as static byte arrays using a fast hex lookup table.
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < elf.segments.size(); ++i) {
        const auto& seg = elf.segments[i];
        if (!seg.data.empty()) {
            std::string arr;
            arr.reserve(seg.data.size() * 6 + 64);
            arr += "        static const uint8_t seg_" + std::to_string(i) + "[] = {";
            for (size_t b = 0; b < seg.data.size(); ++b) {
                if ((b & 15u) == 0) arr += "\n            ";
                const uint8_t byte = seg.data[b];
                arr += "0x";
                arr.push_back(kHex[(byte >> 4) & 0xFu]);
                arr.push_back(kHex[byte & 0xFu]);
                arr += ", ";
            }
            arr += "\n        };\n";
            main_cpp << arr
                     << "        mem.write_block(" << hex32(seg.vaddr) << ", seg_" << i
                     << ", sizeof(seg_" << i << "));\n\n";
        }
    }

    main_cpp << "        static const char kDefaultArgPath[] = \"ms0:/PSP/GAME/HOMEBREW/EBOOT.PBP\";\n"
             << "        constexpr uint32_t kDefaultArgAddr = 0x09FFFF40u;\n"
             << "        mem.write_block(kDefaultArgAddr, kDefaultArgPath, sizeof(kDefaultArgPath));\n"
             << "        ctx.mem = &mem;\n"
             << "        ctx.nids = &nids;\n"
             << "        ctx.dispatch_table = &dispatch;\n"
             << "        ctx.r[4] = static_cast<uint32_t>(sizeof(kDefaultArgPath)); // args\n"
             << "        ctx.r[5] = kDefaultArgAddr; // argp (EBOOT path)\n"
             << "        ctx.r[29] = 0x09FFFF00u; // SP\n"
             << "        ctx.r[28] = " << hex32(elf.module_info.gp_value) << "; // GP\n"
             << "        ctx.pc = " << hex32(elf.entry_point) << ";\n\n"
             << "        return anypsp::prx::run_guest_main(&ctx, " << hex32(elf.entry_point) << ", "
             << hex32(image_end) << ");\n"
             << "    } catch (const std::exception& ex) {\n"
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
             << "}\n";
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
          << "add_executable(recompiled_app main.cpp recomp_funcs.cpp)\n"
          << "target_include_directories(recompiled_app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})\n"
          << "target_link_libraries(recompiled_app PRIVATE anypsp_prx anypsp_runtime anypsp_nid anypsp_gpu anypsp_mips)\n";
    write_text_file(out_dir / "CMakeLists.txt", cmake.str());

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
