#include "recompiler/cfg.hpp"
#include "mips/decoder.hpp"

#include <algorithm>
#include <iomanip>
#include <queue>
#include <sstream>

namespace anypsp::recompiler {
namespace {

std::string make_func_name(uint32_t addr) {
    std::ostringstream oss;
    oss << "func_" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << addr;
    return oss.str();
}

constexpr uint32_t SHF_EXECINSTR = 0x4u;

bool is_exec_addr(const loader::LoadedElf& elf, uint32_t addr) {
    if (!elf.sections.empty()) {
        bool has_exec_sections = false;
        for (const auto& s : elf.sections) {
            if ((s.flags & SHF_EXECINSTR) != 0 && s.size > 0) {
                has_exec_sections = true;
                if (addr >= s.addr && addr < s.addr + s.size) {
                    return true;
                }
            }
        }
        if (has_exec_sections) {
            return false;
        }
    }
    const auto* seg = elf.find_segment(addr);
    return seg && seg->is_executable();
}

} // namespace

CfgResult analyze_cfg(const loader::LoadedElf& elf) {
    CfgResult result;

    // Seed import stubs first so we never treat them as normal user functions.
    for (const auto& imp : elf.imports) {
        if (!imp.is_variable && imp.stub_addr != 0) {
            result.import_stubs.insert(imp.stub_addr);
            DiscoveredFunction fn;
            fn.start = imp.stub_addr;
            fn.end = imp.stub_addr + 8;
            fn.name = make_func_name(imp.stub_addr);
            fn.is_import_stub = true;
            fn.import_library = imp.library;
            fn.import_nid = imp.nid;
            result.functions[fn.start] = std::move(fn);
        }
    }

    std::set<uint32_t> discovered_starts;
    std::queue<uint32_t> worklist;

    auto enqueue = [&](uint32_t addr) {
        if (addr == 0 || (addr & 3u) != 0) return;
        if (!is_exec_addr(elf, addr)) return;
        if (result.import_stubs.count(addr) != 0) return;
        if (discovered_starts.insert(addr).second) {
            worklist.push(addr);
        }
    };

    enqueue(elf.entry_point);
    for (const auto& exp : elf.exports) {
        if (!exp.is_variable) {
            enqueue(exp.target_addr);
        }
    }
    for (const auto& rel : elf.relocations) {
        if (rel.type == loader::R_MIPS_26) {
            uint32_t raw = 0;
            if (elf.read_u32(rel.offset, raw)) {
                auto insn = mips::decode(raw, rel.offset);
                if (insn.op == mips::Op::Jal) {
                    enqueue(insn.branch_target());
                }
            }
        }
    }

    // Explore reachable instructions & discover jal targets
    while (!worklist.empty()) {
        const uint32_t start = worklist.front();
        worklist.pop();

        DiscoveredFunction fn;
        fn.start = start;
        fn.name = make_func_name(start);

        uint32_t max_addr = start;
        std::set<uint32_t> visited;
        std::queue<uint32_t> bb_queue;
        bb_queue.push(start);

        while (!bb_queue.empty()) {
            uint32_t pc = bb_queue.front();
            bb_queue.pop();

            while (is_exec_addr(elf, pc) && visited.insert(pc).second) {
                uint32_t raw = 0;
                if (!elf.read_u32(pc, raw)) {
                    break;
                }
                const auto insn = mips::decode(raw, pc);
                if (insn.op == mips::Op::Unknown) {
                    ++result.unknown_opcodes;
                } else if (insn.is_vfpu) {
                    ++result.vfpu_opcodes;
                }
                // Heuristic: track lui + addiu/ori pairs that form a 32-bit pointer
                // inside an executable segment (e.g., sceKernelCreateThread entry func).
                if (insn.op == mips::Op::Lui) {
                    uint32_t next_raw = 0;
                    if (elf.read_u32(pc + 4, next_raw)) {
                        const auto nxt = mips::decode(next_raw, pc + 4);
                        if (nxt.op == mips::Op::Addiu && nxt.rs == insn.rt) {
                            const uint32_t addr = (static_cast<uint32_t>(insn.imm) << 16) +
                                                  static_cast<uint32_t>(nxt.simm);
                            enqueue(addr);
                        } else if (nxt.op == mips::Op::Ori && nxt.rs == insn.rt) {
                            const uint32_t addr = (static_cast<uint32_t>(insn.imm) << 16) |
                                                  static_cast<uint32_t>(nxt.imm);
                            enqueue(addr);
                        }
                    }
                }
                max_addr = std::max(max_addr, pc + 4);

                if (insn.has_delay_slot) {
                    max_addr = std::max(max_addr, pc + 8);
                    visited.insert(pc + 4);

                    if (insn.op == mips::Op::Jal) {
                        enqueue(insn.branch_target());
                        pc += 8;
                        continue;
                    }
                    if (insn.is_return) {
                        break;
                    }
                    if (insn.op == mips::Op::J) {
                        const uint32_t tgt = insn.branch_target();
                        if (is_exec_addr(elf, tgt) && tgt >= start && !result.import_stubs.count(tgt)) {
                            fn.internal_labels.insert(tgt);
                            bb_queue.push(tgt);
                        } else {
                            enqueue(tgt);
                        }
                        break;
                    }
                    if (insn.op == mips::Op::Jr || insn.op == mips::Op::Jalr) {
                        if (insn.op == mips::Op::Jalr) {
                            pc += 8;
                            continue;
                        }
                        break;
                    }
                    // Conditional branch
                    const uint32_t tgt = insn.branch_target();
                    if (is_exec_addr(elf, tgt)) {
                        fn.internal_labels.insert(tgt);
                        bb_queue.push(tgt);
                    }
                    pc += 8;
                    continue;
                }

                pc += 4;
            }
        }

        fn.end = max_addr;
        result.functions[fn.start] = std::move(fn);
    }

    return result;
}

} // namespace anypsp::recompiler
