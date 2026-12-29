#include "recompiler/cfg.hpp"
#include "mips/decoder.hpp"

#include <algorithm>
#include <iomanip>
#include <map>
#include <queue>
#include <set>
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
        // Without section headers. The linker puts the import stubs behind the code; what follows
        // them in the same segment is data.
        for (const auto& seg : elf.segments) {
            if (!seg.is_executable() || seg.memsz == 0) continue;
            uint32_t end = seg.vaddr;
            for (const auto& import : elf.imports) {
                if (!import.is_variable && import.stub_addr >= seg.vaddr && import.stub_addr < seg.vaddr + seg.memsz) {
                    end = std::max(end, import.stub_addr + 8u);
                }
            }
            ranges.push_back({seg.vaddr, end != seg.vaddr ? end : seg.vaddr + seg.memsz});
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
/// `lw $r, lo(table + index * 4); jr $r`. Without the check, the table ends where the words
/// stop that are in `pointers`, the addresses that get relocated. Returns nothing if the
/// pattern does not match; the generated code then dispatches at run time.
std::set<uint32_t> find_jump_table(const loader::LoadedElf& elf, const std::vector<ExecRange>& ranges,
                                   const std::unordered_set<uint32_t>& pointers, uint32_t function_start,
                                   uint32_t jr_pc, uint8_t jr_reg) {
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
    if (state != kDone || cases > kMaxCases) return targets;
    if (cases == 0) {
        while (cases < kMaxCases && pointers.count(table + cases * 4u) != 0) ++cases;
    }
    for (uint32_t i = 0; i < cases; ++i) {
        uint32_t target = 0;
        if (!elf.read_u32(table + i * 4u, target) || (target & 3u) != 0 || !in_exec_ranges(ranges, target)) return {};
        targets.insert(target);
    }
    return targets;
}

} // namespace

std::vector<std::pair<uint32_t, uint32_t>> code_ranges(const loader::LoadedElf& elf) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const auto& range : build_exec_ranges(elf)) out.emplace_back(range.start, range.end);
    return out;
}

CfgResult analyze_cfg(const loader::LoadedElf& elf, std::span<const uint32_t> known_entries) {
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

    // Where the program keeps addresses of code, and such addresses that the code puts together.
    std::unordered_set<uint32_t> pointers;
    std::set<uint32_t> pointed_to;
    for (const auto& rel : elf.relocations) {
        if (rel.type == loader::R_MIPS_32) pointers.insert(rel.offset);
    }
    if (elf.relocations.empty()) {
        // Linked to a fixed address: every word of the data can be one.
        for (const auto& seg : elf.segments) {
            for (uint32_t at = (seg.vaddr + 3u) & ~3u; at + 4u <= seg.vaddr + seg.filesz; at += 4u) {
                uint32_t value = 0;
                if (in_exec_ranges(exec_ranges, at) || !elf.read_u32(at, value) || (value & 3u) != 0) continue;
                if (in_exec_ranges(exec_ranges, value)) pointers.insert(at);
            }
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
    std::map<uint32_t, std::set<uint32_t>> jumps; // instruction -> where it jumps to
    std::map<uint32_t, std::set<uint32_t>> jump_tables;
    std::map<uint32_t, std::set<uint32_t>> roots; // function -> ways into its middle
    std::unordered_set<uint32_t> explored;        // instructions
    const auto explore_function = [&] {
        const uint32_t start = worklist.front();
        worklist.pop();

        DiscoveredFunction fn;
        fn.start = start;
        fn.name = make_func_name(start);

        uint32_t max_addr = start;
        visited.clear();
        std::queue<uint32_t> bb_queue;
        bb_queue.push(start);
        for (const uint32_t root : roots[start]) bb_queue.push(root);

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
                    // The compiler may also put other instructions between the two.
                    constexpr uint32_t kDistance = 12;
                    for (uint32_t i = 2; i <= kDistance && elf.read_u32(pc + i * 4u, next_raw); ++i) {
                        const auto nxt = mips::decode(next_raw, pc + i * 4u);
                        if (nxt.op == mips::Op::Lui && nxt.rt == insn.rt) break;
                        if (nxt.op == mips::Op::Addiu && nxt.rs == insn.rt) {
                            pointed_to.insert((static_cast<uint32_t>(insn.imm) << 16) + static_cast<uint32_t>(nxt.simm));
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
                        jumps[pc].insert(tgt);
                        if (in_exec_ranges(exec_ranges, tgt) && tgt >= start &&
                            discovered_starts.count(tgt) == 0 && !result.import_stubs.count(tgt)) {
                            fn.internal_labels.insert(tgt);
                            bb_queue.push(tgt);
                        }
                        break;
                    }
                    if (insn.op == mips::Op::Jr || insn.op == mips::Op::Jalr) {
                        if (insn.op == mips::Op::Jalr) {
                            pc += 8;
                            continue;
                        }
                        const auto targets = find_jump_table(elf, exec_ranges, pointers, start, pc, insn.rs);
                        jumps[pc].insert(targets.begin(), targets.end());
                        if (!targets.empty()) jump_tables[pc] = targets;
                        for (const uint32_t tgt : targets) {
                            if (tgt < start || discovered_starts.count(tgt) != 0) continue;
                            fn.internal_labels.insert(tgt);
                            bb_queue.push(tgt);
                        }
                        break;
                    }
                    // Conditional branch
                    const uint32_t tgt = insn.branch_target();
                    jumps[pc].insert(tgt);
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
        explored.insert(visited.begin(), visited.end());
        result.functions[fn.start] = std::move(fn);
    };
    const auto explore = [&] {
        while (!worklist.empty()) explore_function();
    };
    explore();

    // The function that the instruction becomes a part of: each one ends where the next starts.
    const auto owner_of = [&](uint32_t addr) -> DiscoveredFunction* {
        auto it = result.functions.upper_bound(addr);
        if (it == result.functions.begin()) return nullptr;
        --it;
        return addr < it->second.end ? &it->second : nullptr;
    };

    // Pointers in data: virtual functions and tables of callbacks. Those to code that nothing
    // else reaches count when a function ended before them.
    const auto ends_code = [&](uint32_t pc) { // whether the instruction always goes elsewhere for good
        uint32_t raw = 0;
        if (!elf.read_u32(pc, raw)) return false;
        const auto insn = mips::decode(raw, pc);
        return insn.op == mips::Op::Jr || insn.op == mips::Op::J ||
               (insn.op == mips::Op::Beq && insn.rs == 0 && insn.rt == 0);
    };
    const auto follows_end = [&](uint32_t addr) {
        for (uint32_t pc = addr; pc >= 8u && addr - pc <= 16u; pc -= 4u) {
            uint32_t raw = 0;
            if (ends_code(pc - 8u)) return true;
            if (!elf.read_u32(pc - 4u, raw) || raw != 0u) return false; // only padding may be between
        }
        return false;
    };
    const auto is_code = [&](uint32_t addr) {
        return (addr & 3u) == 0 && in_exec_ranges(exec_ranges, addr) && result.import_stubs.count(addr) == 0;
    };
    const auto explore_from = [&](uint32_t addr) {
        if (!is_code(addr) || explored.count(addr) != 0) return;
        if (const auto* const fn = owner_of(addr)) {
            roots[fn->start].insert(addr);
            worklist.push(fn->start);
        } else {
            enqueue(addr);
        }
        explore();
    };
    for (const uint32_t addr : known_entries) {
        explore_from(addr);
    }
    for (const uint32_t at : pointers) {
        uint32_t target = 0;
        if (elf.read_u32(at, target)) pointed_to.insert(target);
    }
    // Whether all is code from here to where it ends.
    const auto looks_like_code = [&](uint32_t addr) {
        constexpr uint32_t kMaxLength = 0x4000;
        for (uint32_t pc = addr; pc < addr + kMaxLength && is_code(pc) && !owner_of(pc); pc += 4u) {
            uint32_t raw = 0;
            if (!elf.read_u32(pc, raw) || mips::decode(raw, pc).op == mips::Op::Unknown) return false;
            if (ends_code(pc)) return elf.read_u32(pc + 4u, raw) && mips::decode(raw, pc + 4u).op != mips::Op::Unknown;
        }
        return false;
    };
    // Functions between others that nothing seems to lead to, such as small ones that the
    // program finds by calculating with addresses.
    const auto explore_gaps = [&] {
        for (const auto& range : exec_ranges) {
            for (uint32_t pc = range.start; pc < range.end;) {
                uint32_t raw = 0;
                const auto* const fn = result.import_stubs.count(pc) == 0 ? owner_of(pc) : nullptr;
                if (fn) {
                    const auto next = result.functions.upper_bound(pc);
                    pc = next == result.functions.end() ? fn->end : std::min(fn->end, next->first);
                    continue;
                }
                if (elf.read_u32(pc, raw) && raw != 0u && (pc == range.start || follows_end(pc)) && looks_like_code(pc)) explore_from(pc);
                pc += 4u;
            }
        }
    };
    // Exploring finds more of both, and a new function can cut off the rest of another one.
    for (size_t known = 0; known != result.functions.size() + explored.size();) {
        known = result.functions.size() + explored.size();
        for (const uint32_t addr : std::set<uint32_t>(pointed_to)) {
            if (is_code(addr) && (owner_of(addr) || follows_end(addr))) explore_from(addr);
        }
        for (const auto& [pc, targets] : std::map<uint32_t, std::set<uint32_t>>(jumps)) {
            for (const uint32_t addr : targets) {
                if (is_code(addr) && !owner_of(addr)) enqueue(addr);
                explore();
                explore_from(addr);
            }
        }
        if (known == result.functions.size() + explored.size()) explore_gaps();
    }

    // What remains are ways into the middle of a function.
    const auto add_entry = [&](uint32_t addr) {
        auto* const fn = is_code(addr) ? owner_of(addr) : nullptr;
        if (!fn || fn->start == addr) return;
        fn->entries.insert(addr);
        fn->internal_labels.insert(addr);
    };
    for (const uint32_t addr : known_entries) add_entry(addr);
    for (const auto& [pc, targets] : jump_tables) {
        if (auto* const fn = owner_of(pc)) fn->jump_tables[pc] = targets;
    }
    for (const auto& [pc, targets] : jumps) {
        auto* const from = owner_of(pc);
        for (const uint32_t addr : targets) {
            if (owner_of(addr) != from) add_entry(addr);
            else if (from && from->start != addr) from->internal_labels.insert(addr);
        }
    }
    for (const uint32_t addr : pointed_to) {
        // Not those that only are the cases of a `switch` in the function.
        const auto* const fn = owner_of(addr);
        if (fn && std::none_of(fn->jump_tables.begin(), fn->jump_tables.end(),
                               [&](const auto& table) { return table.second.count(addr) != 0; })) {
            add_entry(addr);
        }
    }

    return result;
}

} // namespace anypsp::recompiler
