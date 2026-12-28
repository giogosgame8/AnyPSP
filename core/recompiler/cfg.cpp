#include "recompiler/cfg.hpp"
#include "mips/decoder.hpp"

#include <algorithm>
#include <iomanip>
#include <queue>
#include <sstream>
#include <unordered_set>
#include <utility>
#include <vector>

namespace anypsp::recompiler {
namespace {

std::string make_func_name(uint32_t addr) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "func_00000000";
    for (int i = 0; i < 8; ++i) {
        out[12 - i] = kHex[(addr >> (i * 4)) & 0xFu];
    }
    return out;
}

constexpr uint32_t SHF_EXECINSTR = 0x4u;

struct ExecRange {
    uint32_t start = 0;
    uint32_t end = 0;
};

std::vector<ExecRange> build_exec_ranges(const loader::LoadedElf& elf) {
    std::vector<ExecRange> ranges;
    for (const auto& s : elf.sections) {
        if ((s.flags & SHF_EXECINSTR) != 0 && s.size > 0) {
            ranges.push_back({s.addr, s.addr + s.size});
        }
    }
    if (ranges.empty()) {
        for (const auto& seg : elf.segments) {
            if (seg.is_executable() && seg.memsz > 0) {
                ranges.push_back({seg.vaddr, seg.vaddr + seg.memsz});
            }
        }
    }
    std::sort(ranges.begin(), ranges.end(), [](const ExecRange& a, const ExecRange& b) {
        return a.start < b.start;
    });
    return ranges;
}

bool in_exec_ranges(const std::vector<ExecRange>& ranges, uint32_t addr) {
    for (const auto& r : ranges) {
        if (addr < r.start) return false;
        if (addr < r.end) return true;
    }
    return false;
}

/// Recovers the targets of a compiled `switch`: a bounds check, then
/// `lw $r, lo(table + index * 4); jr $r`. Returns nothing if the pattern does not
/// match; the generated code then dispatches at run time.
std::set<uint32_t> find_jump_table(const loader::LoadedElf& elf, const std::vector<ExecRange>& ranges,
                                   uint32_t function_start, uint32_t jr_pc, uint8_t jr_reg) {
    constexpr uint32_t kWindow = 32;     // instructions to look back
    constexpr uint32_t kMaxCases = 1024;
    enum { kFindLoad, kFindAdd, kFindBase, kDone } state = kFindLoad;
    uint32_t offset = 0, table = 0, cases = 0;
    std::set<uint8_t> base{jr_reg};
    for (uint32_t back = 1; back <= kWindow && jr_pc - back * 4u >= function_start; ++back) {
        const uint32_t pc = jr_pc - back * 4u;
        uint32_t raw = 0;
        if (!elf.read_u32(pc, raw)) break;
        const auto insn = mips::decode(raw, pc);
        if (insn.op == mips::Op::Sltiu && cases == 0) {
            cases = static_cast<uint32_t>(insn.simm);
        } else if (state == kFindLoad && insn.op == mips::Op::Lw && insn.rt == jr_reg) {
            offset = static_cast<uint32_t>(insn.simm);
            base = {insn.rs};
            state = kFindAdd;
        } else if (state == kFindAdd && insn.op == mips::Op::Addu && base.count(insn.rd) != 0) {
            base = {insn.rs, insn.rt};
            state = kFindBase;
        } else if (state == kFindBase && insn.op == mips::Op::Sll && base.count(insn.rd) != 0) {
            base.erase(insn.rd);
        } else if (state == kFindBase && insn.op == mips::Op::Addiu && base.count(insn.rt) != 0) {
            offset += static_cast<uint32_t>(insn.simm);
            base = {insn.rs};
        } else if (state == kFindBase && insn.op == mips::Op::Lui && base.count(insn.rt) != 0) {
            table = (static_cast<uint32_t>(insn.imm) << 16) + offset;
            state = kDone;
        }
        if (state == kDone && cases != 0) break;
    }
    std::set<uint32_t> targets;
    if (state != kDone || cases == 0 || cases > kMaxCases) return targets;
    for (uint32_t i = 0; i < cases; ++i) {
        uint32_t target = 0;
        if (!elf.read_u32(table + i * 4u, target) || (target & 3u) != 0 || !in_exec_ranges(ranges, target)) return {};
        targets.insert(target);
    }
    return targets;
}

} // namespace

CfgResult analyze_cfg(const loader::LoadedElf& elf) {
    CfgResult result;
    const auto exec_ranges = build_exec_ranges(elf);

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

    std::unordered_set<uint32_t> discovered_starts;
    discovered_starts.reserve(4096);
    std::queue<uint32_t> worklist;

    auto enqueue = [&](uint32_t addr) {
        if (addr == 0 || (addr & 3u) != 0) return;
        if (!in_exec_ranges(exec_ranges, addr)) return;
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
    // Seed direct jal targets and split HI16/LO16 code pointers from relocations
    // (catches callbacks/vtables even when the compiler schedules instructions between HI16 and LO16).
    std::vector<std::pair<uint8_t, uint16_t>> pending_hi16;
    for (const auto& rel : elf.relocations) {
        uint32_t raw = 0;
        if (!elf.read_u32(rel.offset, raw)) continue;
        const auto insn = mips::decode(raw, rel.offset);
        if (rel.type == loader::R_MIPS_26) {
            if (insn.op == mips::Op::Jal) {
                enqueue(insn.branch_target());
            }
        } else if (rel.type == loader::R_MIPS_HI16 && insn.op == mips::Op::Lui) {
            pending_hi16.push_back({insn.rt, insn.imm});
        } else if (rel.type == loader::R_MIPS_LO16 && !pending_hi16.empty()) {
            const int32_t lo = (insn.op == mips::Op::Ori) ? static_cast<int32_t>(insn.imm) : insn.simm;
            for (const auto& hi : pending_hi16) {
                const uint32_t addr = (insn.op == mips::Op::Ori)
                    ? ((static_cast<uint32_t>(hi.second) << 16) | static_cast<uint32_t>(insn.imm))
                    : ((static_cast<uint32_t>(hi.second) << 16) + static_cast<uint32_t>(lo));
                enqueue(addr);
            }
            pending_hi16.clear();
        }
    }

    // Seed standard MIPS function prologues (addiu $sp, $sp, -N) following a `jr $ra` + delay slot
    // (catches functions only reached indirectly via function pointers or vtables).
    for (const auto& r : exec_ranges) {
        for (uint32_t pc = r.start; pc + 12u <= r.end; pc += 4u) {
            uint32_t raw = 0;
            if (!elf.read_u32(pc, raw)) break;
            const auto insn = mips::decode(raw, pc);
            if (!insn.is_return) continue;
            uint32_t next_pc = pc + 8u; // skip delay slot
            while (next_pc + 4u <= r.end) {
                uint32_t nraw = 0;
                if (!elf.read_u32(next_pc, nraw) || nraw != 0u) break;
                next_pc += 4u;
            }
            uint32_t praw = 0;
            if (next_pc + 4u <= r.end && elf.read_u32(next_pc, praw)) {
                const auto p = mips::decode(praw, next_pc);
                if (p.op == mips::Op::Addiu && p.rs == 29 && p.rt == 29 && p.simm <= -16) {
                    enqueue(next_pc);
                }
            }
        }
    }

    // Explore reachable instructions & discover jal targets
    std::unordered_set<uint32_t> visited;
    visited.reserve(1024);
    while (!worklist.empty()) {
        const uint32_t start = worklist.front();
        worklist.pop();

        DiscoveredFunction fn;
        fn.start = start;
        fn.name = make_func_name(start);

        uint32_t max_addr = start;
        visited.clear();
        std::queue<uint32_t> bb_queue;
        bb_queue.push(start);

        while (!bb_queue.empty()) {
            uint32_t pc = bb_queue.front();
            bb_queue.pop();

            while (in_exec_ranges(exec_ranges, pc) && visited.insert(pc).second) {
                // Stop falling through into another discovered function or import stub.
                if (pc != start && (discovered_starts.count(pc) != 0 || result.import_stubs.count(pc) != 0)) {
                    break;
                }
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
                        if (in_exec_ranges(exec_ranges, tgt) && tgt >= start &&
                            discovered_starts.count(tgt) == 0 && !result.import_stubs.count(tgt)) {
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
                        const auto targets = find_jump_table(elf, exec_ranges, start, pc, insn.rs);
                        for (const uint32_t tgt : targets) {
                            if (tgt < start || discovered_starts.count(tgt) != 0) continue;
                            fn.internal_labels.insert(tgt);
                            bb_queue.push(tgt);
                        }
                        if (!targets.empty()) fn.jump_tables[pc] = targets;
                        break;
                    }
                    // Conditional branch
                    const uint32_t tgt = insn.branch_target();
                    if (in_exec_ranges(exec_ranges, tgt) && tgt >= start &&
                        discovered_starts.count(tgt) == 0 && !result.import_stubs.count(tgt)) {
                        fn.internal_labels.insert(tgt);
                        bb_queue.push(tgt);
                        // A branch-and-link inside the function is emitted as a jump, and
                        // the return finds its way back to this label.
                        if (insn.is_call) fn.internal_labels.insert(pc + 8);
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
