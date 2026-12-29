#include "loader/elf_loader.hpp"

#include "libs/nid/sha1.hpp"
#include "loader/packed_relocations.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace anypsp::loader {
namespace {

uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

std::string read_fixed_cstr(const uint8_t* p, size_t max_len) {
    size_t n = 0;
    while (n < max_len && p[n] != '\0') {
        ++n;
    }
    return std::string(reinterpret_cast<const char*>(p), n);
}

bool read_bytes_from_segments(const LoadedElf& elf, uint32_t vaddr, uint8_t* dst, size_t len) {
    const Segment* seg = elf.find_segment(vaddr);
    if (!seg) {
        return false;
    }
    const uint32_t rel = vaddr - seg->vaddr;
    if (rel + len > seg->data.size()) {
        return false;
    }
    std::memcpy(dst, seg->data.data() + rel, len);
    return true;
}

void parse_module_info_from_bytes(LoadedElf& elf, const uint8_t* buf, size_t len) {
    if (len < 52) {
        return;
    }
    elf.module_info.valid = true;
    elf.module_info.attributes = read_le16(buf + 0);
    elf.module_info.version = read_le16(buf + 2);
    elf.module_info.name = read_fixed_cstr(buf + 4, 28);
    elf.module_info.gp_value = read_le32(buf + 32);
    elf.module_info.ent_top = read_le32(buf + 36);
    elf.module_info.ent_end = read_le32(buf + 40);
    elf.module_info.stub_top = read_le32(buf + 44);
    elf.module_info.stub_end = read_le32(buf + 48);
}

void parse_exports(LoadedElf& elf) {
    if (!elf.module_info.valid || elf.module_info.ent_end <= elf.module_info.ent_top) {
        return;
    }
    // The addresses count from the start of a segment, which the relocation of each one names.
    std::unordered_map<uint32_t, uint32_t> segment_starts;
    for (const Relocation& relocation : elf.relocations) {
        if (relocation.type == R_MIPS_32 && relocation.addend != 0) segment_starts[relocation.offset] = relocation.addend;
    }
    uint32_t cur = elf.module_info.ent_top;
    while (cur + 16 <= elf.module_info.ent_end) {
        uint8_t hdr[16]{};
        if (!read_bytes_from_segments(elf, cur, hdr, sizeof(hdr))) {
            break;
        }
        const uint32_t name_ptr = read_le32(hdr + 0);
        // version at +4, attr at +6
        const uint8_t ent_len = hdr[8]; // in 32-bit words
        const uint8_t var_count = hdr[9];
        const uint16_t func_count = read_le16(hdr + 10);
        const uint32_t table_ptr = read_le32(hdr + 12);

        std::string lib_name = "root";
        if (name_ptr != 0) {
            elf.read_cstr(name_ptr, lib_name);
        }

        const uint32_t total = static_cast<uint32_t>(func_count) + static_cast<uint32_t>(var_count);
        for (uint32_t i = 0; i < total; ++i) {
            uint32_t nid = 0;
            uint32_t target = 0;
            if (!elf.read_u32(table_ptr + i * 4, nid) ||
                !elf.read_u32(table_ptr + (total + i) * 4, target)) {
                break;
            }
            if (const auto start = segment_starts.find(table_ptr + (total + i) * 4); start != segment_starts.end()) {
                target += start->second;
            }
            elf.exports.push_back(ExportEntry{
                lib_name,
                nid,
                target,
                i >= func_count,
            });
        }

        const uint32_t step = std::max<uint32_t>(ent_len * 4u, 16u);
        cur += step;
    }
}

constexpr uint32_t SHT_PRXRELOC = 0x700000A0u;
constexpr uint32_t PT_PRXRELOC = 0x700000A0u;
constexpr uint32_t PT_PRXRELOC_PACKED = 0x700000A1u;
constexpr size_t kModuleInfoSize = 52;
constexpr uint32_t SHF_ALLOC = 0x2u;
constexpr uint16_t SHN_UNDEF = 0u;
constexpr uint16_t SHN_ABS = 0xFFF1u;

void parse_imports(LoadedElf& elf) {
    if (!elf.module_info.valid || elf.module_info.stub_end <= elf.module_info.stub_top) {
        return;
    }
    uint32_t cur = elf.module_info.stub_top;
    while (cur + 20 <= elf.module_info.stub_end) {
        uint8_t hdr[20]{};
        if (!read_bytes_from_segments(elf, cur, hdr, sizeof(hdr))) {
            break;
        }
        const uint32_t name_ptr = read_le32(hdr + 0);
        const uint8_t ent_len = hdr[8]; // in 32-bit words
        const uint8_t var_count = hdr[9];
        const uint16_t func_count = read_le16(hdr + 10);
        const uint32_t nid_table = read_le32(hdr + 12);
        const uint32_t stub_table = read_le32(hdr + 16);

        std::string lib_name = "unknown";
        if (name_ptr != 0) {
            elf.read_cstr(name_ptr, lib_name);
        }

        for (uint32_t i = 0; i < func_count; ++i) {
            uint32_t nid = 0;
            if (!elf.read_u32(nid_table + i * 4, nid)) {
                break;
            }
            const uint32_t stub_addr = stub_table + i * 8;
            bool dup = false;
            for (auto& existing : elf.imports) {
                if (!existing.is_variable && existing.stub_addr == stub_addr) {
                    // Tables can overlap (a count that is one too high). The PSP links them in
                    // order, so the last one stays.
                    existing.library = lib_name;
                    existing.nid = nid;
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            elf.imports.push_back(ImportEntry{
                lib_name,
                nid,
                stub_addr, // Each MIPS import stub is 2 instructions (8 bytes)
                false,
            });
        }

        if (var_count > 0 && ent_len >= 6) {
            uint32_t var_table = 0;
            if (elf.read_u32(cur + 20, var_table)) {
                for (uint32_t i = 0; i < var_count; ++i) {
                    // A list of the places, each a type and an address like in a jump, and then the NID.
                    uint32_t list = 0, nid = 0, use = 0;
                    if (!elf.read_u32(var_table + i * 8, list) || !elf.read_u32(var_table + i * 8 + 4, nid)) break;
                    auto& import = elf.imports.emplace_back(ImportEntry{lib_name, nid, 0, true});
                    for (; elf.read_u32(list, use) && use != 0; list += 4) {
                        import.uses.push_back({static_cast<uint8_t>(use >> 26), (use & 0x03FFFFFFu) << 2});
                    }
                }
            }
        }

        const uint32_t step = std::max<uint32_t>(ent_len * 4u, 20u);
        cur += step;
    }
}

} // namespace

const Segment* LoadedElf::find_segment(uint32_t vaddr) const {
    for (const auto& seg : segments) {
        if (vaddr >= seg.vaddr && vaddr < seg.vaddr + seg.memsz) {
            return &seg;
        }
    }
    return nullptr;
}

Segment* LoadedElf::find_segment_mut(uint32_t vaddr) {
    for (auto& seg : segments) {
        if (vaddr >= seg.vaddr && vaddr < seg.vaddr + seg.memsz) {
            return &seg;
        }
    }
    return nullptr;
}

bool LoadedElf::read_u32(uint32_t vaddr, uint32_t& out) const {
    uint8_t b[4]{};
    if (!read_bytes_from_segments(*this, vaddr, b, 4)) {
        return false;
    }
    out = read_le32(b);
    return true;
}

bool LoadedElf::write_u32(uint32_t vaddr, uint32_t value) {
    Segment* seg = find_segment_mut(vaddr);
    if (!seg) {
        return false;
    }
    const uint32_t rel = vaddr - seg->vaddr;
    if (rel + 4 > seg->data.size()) {
        return false;
    }
    seg->data[rel + 0] = static_cast<uint8_t>(value & 0xFFu);
    seg->data[rel + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    seg->data[rel + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    seg->data[rel + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    return true;
}

size_t LoadedElf::apply_relocations(uint32_t reloc_base) {
    size_t applied = 0;
    std::vector<uint32_t> pending_hi16;

    for (const auto& rel : relocations) {
        uint32_t word = 0;
        if (!read_u32(rel.offset, word)) {
            continue;
        }
        switch (rel.type) {
        case R_MIPS_NONE:
            break;
        case R_MIPS_32:
            if (write_u32(rel.offset, word + reloc_base + rel.addend)) ++applied;
            break;
        case R_MIPS_26: {
            const uint32_t target = (word & 0x03FFFFFFu) + ((reloc_base + rel.addend) >> 2);
            const uint32_t patched = (word & 0xFC000000u) | (target & 0x03FFFFFFu);
            if (write_u32(rel.offset, patched)) ++applied;
            break;
        }
        case R_MIPS_HI16:
            if (!rel.low) {
                pending_hi16.push_back(rel.offset);
            } else {
                const uint32_t full = (word << 16) + static_cast<uint32_t>(int32_t{*rel.low}) + reloc_base + rel.addend;
                if (write_u32(rel.offset, (word & 0xFFFF0000u) | (full + 0x8000u) >> 16)) ++applied;
            }
            break;
        case R_MIPS_LO16: {
            const int32_t lo_s = static_cast<int16_t>(word & 0xFFFFu);
            for (const uint32_t hi_off : pending_hi16) {
                uint32_t hi_word = 0;
                if (read_u32(hi_off, hi_word)) {
                    const uint32_t full = ((hi_word & 0xFFFFu) << 16) + static_cast<uint32_t>(lo_s) + reloc_base + rel.addend;
                    const uint32_t new_hi = (full + 0x8000u) >> 16;
                    if (write_u32(hi_off, (hi_word & 0xFFFF0000u) | (new_hi & 0xFFFFu))) {
                        ++applied;
                    }
                }
            }
            pending_hi16.clear();
            const uint32_t new_lo = (word & 0xFFFFu) + reloc_base + rel.addend;
            if (write_u32(rel.offset, (word & 0xFFFF0000u) | (new_lo & 0xFFFFu))) ++applied;
            break;
        }
        default:
            break;
        }
    }
    return applied;
}

size_t LoadedElf::rebase(uint32_t base) {
    const size_t applied = apply_relocations(base);
    for (auto& segment : segments) segment.vaddr += base;
    for (auto& section : sections) {
        if (section.flags & SHF_ALLOC) section.addr += base;
    }
    if (entry_point != kNoEntryPoint) entry_point += base;
    for (auto& relocation : relocations) relocation.offset += base;
    if (module_info.valid) {
        // GP often counts from the second segment, which only its own relocation knows.
        const uint32_t place = module_info.address + 32u;
        const bool relocated = module_info.address != 0u && std::ranges::any_of(relocations, [&](const auto& relocation) {
            return relocation.type == R_MIPS_32 && relocation.offset == place + base;
        });
        if (!relocated || !read_u32(place + base, module_info.gp_value)) module_info.gp_value += base;
        if (module_info.address != 0u) module_info.address += base;
    }
    for (auto& import : imports) {
        if (!import.is_variable) import.stub_addr += base;
        for (auto& use : import.uses) use.address += base;
    }
    for (auto& exported : exports) exported.target_addr += base;
    return applied;
}

void move_variable(std::span<const VariableUse> uses, uint32_t distance, const std::function<uint32_t(uint32_t)>& read,
                   const std::function<void(uint32_t, uint32_t)>& write) {
    std::vector<uint32_t> upper; // wait for the lower half
    for (const VariableUse& use : uses) {
        const uint32_t word = read(use.address);
        if (use.type == R_MIPS_32) {
            write(use.address, word + distance);
        } else if (use.type == R_MIPS_HI16) {
            upper.push_back(use.address);
        } else if (use.type == R_MIPS_LO16) {
            const uint32_t low = static_cast<uint32_t>(int32_t{static_cast<int16_t>(word)});
            for (const uint32_t at : upper) {
                const uint32_t first = read(at);
                write(at, (first & 0xFFFF0000u) | ((first << 16) + low + distance + 0x8000u) >> 16);
            }
            upper.clear();
            write(use.address, (word & 0xFFFF0000u) | ((word + distance) & 0xFFFFu));
        }
    }
}

void LoadedElf::link_variable(ImportEntry& import, uint32_t address) {
    move_variable(import.uses, address - import.linked_to,
                  [&](uint32_t at) {
                      uint32_t word = 0;
                      read_u32(at, word);
                      return word;
                  },
                  [&](uint32_t at, uint32_t word) { write_u32(at, word); });
    import.linked_to = address;
}

std::optional<uint32_t> LoadedElf::find_variable(std::string_view library, uint32_t nid) const {
    for (const ExportEntry& entry : exports) {
        if (entry.is_variable && entry.nid == nid && entry.library == library && library != "root") return entry.target_addr;
    }
    return std::nullopt;
}

LoadedElf::MemorySizes LoadedElf::memory_sizes() const {
    constexpr uint32_t kProgramBits = 1;
    constexpr uint32_t kNoBits = 8;
    constexpr uint32_t kWritable = 0x1;
    MemorySizes sizes;
    for (const auto& section : sections) {
        if (!(section.flags & SHF_ALLOC)) continue;
        if (section.type == kNoBits) sizes.bss += section.size;
        else if (section.type != kProgramBits) continue;
        else if (section.flags & kWritable) sizes.data += section.size;
        else sizes.text += section.size;
    }
    if (sizes.text != 0) return sizes;
    // Stripped file: only the segments are known.
    for (const auto& segment : segments) {
        (segment.flags & PF_X ? sizes.text : sizes.data) += std::min(segment.filesz, segment.memsz);
        sizes.bss += segment.memsz - std::min(segment.filesz, segment.memsz);
    }
    return sizes;
}

std::optional<uint32_t> LoadedElf::find_module_export(std::string_view name) const {
    const uint32_t nid = nid::compute_nid(name);
    for (const auto& entry : exports) {
        if (entry.library == "root" && entry.nid == nid) return entry.target_addr;
    }
    return std::nullopt;
}

std::optional<std::array<uint32_t, 4>> LoadedElf::thread_parameters(std::string_view name) const {
    const auto address = find_module_export(name);
    std::array<uint32_t, 4> words{};
    if (!address) return std::nullopt;
    for (uint32_t i = 0; i < words.size(); ++i) {
        if (!read_u32(*address + i * 4u, words[i])) return std::nullopt;
    }
    return words;
}

LoadedElf::StartThread LoadedElf::start_thread() const {
    constexpr uint32_t kDefault = 0xFFFFFFFFu, kMaxStack = 0x00400000u, kMaxPriority = 0x77u;
    StartThread thread;
    if (const auto words = thread_parameters("module_start_thread_parameter")) {
        const auto [count, priority, stack_size, attributes] = *words;
        if (priority != kDefault && priority > 0u && priority <= kMaxPriority) thread.priority = priority;
        if (stack_size != 0u && stack_size <= kMaxStack) thread.stack_size = std::max(stack_size, 0x200u);
    }
    return thread;
}

uint32_t LoadedElf::end_address() const {
    uint32_t end = 0;
    for (const auto& segment : segments) end = std::max(end, segment.vaddr + segment.memsz);
    return end;
}

bool LoadedElf::read_cstr(uint32_t vaddr, std::string& out, size_t max_len) const {
    const Segment* seg = find_segment(vaddr);
    if (!seg) {
        return false;
    }
    const uint32_t rel = vaddr - seg->vaddr;
    if (rel >= seg->data.size()) {
        return false;
    }
    out.clear();
    for (size_t i = rel; i < seg->data.size() && out.size() < max_len; ++i) {
        if (seg->data[i] == '\0') {
            return true;
        }
        out.push_back(static_cast<char>(seg->data[i]));
    }
    return false;
}

std::string LoadedElf::format_inspect_summary() const {
    std::ostringstream oss;
    oss << "AnyPSP ELF/PRX Inspection\n";
    oss << "  Type:        " << (is_prx ? "PRX (0xFFA0)" : "ELF32") << " (e_type=0x"
        << std::hex << std::uppercase << type << ")\n";
    oss << "  Machine:     MIPS (" << std::dec << machine << ")\n";
    oss << "  Entry Point: 0x" << std::hex << std::uppercase << std::setw(8)
        << std::setfill('0') << entry_point << "\n";
    oss << "  Segments:    " << std::dec << segments.size() << "\n";
    for (size_t i = 0; i < segments.size(); ++i) {
        const auto& s = segments[i];
        oss << "    [" << i << "] vaddr=0x" << std::hex << std::setw(8) << std::setfill('0')
            << s.vaddr << " filesz=0x" << s.filesz << " memsz=0x" << s.memsz << " flags="
            << ((s.flags & PF_R) ? 'R' : '-') << ((s.flags & PF_W) ? 'W' : '-')
            << ((s.flags & PF_X) ? 'X' : '-') << "\n";
    }
    if (module_info.valid) {
        oss << "  sceModuleInfo:\n";
        oss << "    Name:     " << module_info.name << "\n";
        oss << "    Attr:     0x" << std::hex << std::setw(4) << std::setfill('0')
            << module_info.attributes << "  Version: 0x" << module_info.version << "\n";
        oss << "    GP:       0x" << std::hex << std::setw(8) << std::setfill('0')
            << module_info.gp_value << "\n";
    }
    oss << "  Relocations: " << std::dec << relocations.size() << "\n";
    oss << "  Exports:     " << exports.size() << "\n";
    for (const auto& e : exports) {
        oss << "    [EXP] " << e.library << " NID=0x" << std::hex << std::setw(8)
            << std::setfill('0') << e.nid << " addr=0x" << e.target_addr << "\n";
    }
    oss << "  Imports:     " << std::dec << imports.size() << "\n";
    for (const auto& imp : imports) {
        oss << "    [IMP] " << imp.library << " NID=0x" << std::hex << std::setw(8)
            << std::setfill('0') << imp.nid << " stub=0x" << imp.stub_addr << "\n";
    }
    return oss.str();
}

LoadedElf load_elf_from_memory(std::span<const uint8_t> bytes) {
    if (bytes.size() < 52) {
        throw std::runtime_error("ELF file is too small to contain an ELF32 header");
    }
    if (read_le32(bytes.data()) != ELF_MAGIC) {
        throw std::runtime_error("Invalid ELF magic (expected decrypted ELF32)");
    }
    if (bytes[4] != 1) {
        throw std::runtime_error("Unsupported ELF class (expected ELF32)");
    }
    if (bytes[5] != 1) {
        throw std::runtime_error("Unsupported ELF endianness (expected little-endian)");
    }

    LoadedElf elf;
    std::vector<std::pair<uint32_t, uint32_t>> relocation_segments; // file offset, size
    size_t packed_segment = 0;                                      // the place of one with a packed list, or 0
    std::span<const uint8_t> packed_list;
    elf.type = read_le16(bytes.data() + 16);
    elf.machine = read_le16(bytes.data() + 18);
    if (elf.machine != EM_MIPS) {
        throw std::runtime_error("Unsupported ELF machine type (expected MIPS)");
    }
    elf.is_prx = (elf.type == 0xFFA0u);
    elf.entry_point = read_le32(bytes.data() + 24);
    const uint32_t phoff = read_le32(bytes.data() + 28);
    const uint32_t shoff = read_le32(bytes.data() + 32);
    elf.flags = read_le32(bytes.data() + 36);
    const uint16_t phentsize = read_le16(bytes.data() + 42);
    const uint16_t phnum = read_le16(bytes.data() + 44);
    const uint16_t shentsize = read_le16(bytes.data() + 46);
    const uint16_t shnum = read_le16(bytes.data() + 48);
    const uint16_t shstrndx = read_le16(bytes.data() + 50);

    // Program headers
    for (uint16_t i = 0; i < phnum; ++i) {
        const size_t off = static_cast<size_t>(phoff) + static_cast<size_t>(i) * phentsize;
        if (off + 32 > bytes.size()) {
            throw std::runtime_error("Program header out of bounds");
        }
        Segment seg;
        seg.type = read_le32(bytes.data() + off + 0);
        seg.offset = read_le32(bytes.data() + off + 4);
        seg.vaddr = read_le32(bytes.data() + off + 8);
        seg.paddr = read_le32(bytes.data() + off + 12);
        seg.filesz = read_le32(bytes.data() + off + 16);
        seg.memsz = read_le32(bytes.data() + off + 20);
        seg.flags = read_le32(bytes.data() + off + 24);
        seg.align = read_le32(bytes.data() + off + 28);

        if (seg.type == PT_LOAD) {
            if (static_cast<size_t>(seg.offset) + seg.filesz > bytes.size()) {
                throw std::runtime_error("PT_LOAD segment extends past end of ELF file");
            }
            seg.data.assign(seg.memsz, 0);
            if (seg.filesz > 0) {
                const size_t copy_len = std::min<size_t>(seg.filesz, seg.memsz);
                std::memcpy(seg.data.data(), bytes.data() + seg.offset, copy_len);
            }
            elf.segments.push_back(std::move(seg));
        } else if (seg.type == PT_PRXRELOC) {
            relocation_segments.emplace_back(seg.offset, seg.filesz);
        } else if (seg.type == PT_PRXRELOC_PACKED && i != 0) {
            if (static_cast<size_t>(seg.offset) + seg.filesz > bytes.size()) throw std::runtime_error("The relocations extend past the end of the file");
            packed_segment = i;
            packed_list = {bytes.data() + seg.offset, seg.filesz};
        }
    }

    // PRX relocations name the segments of the changed word and of the address in it.
    const auto add_prx_relocation = [&elf](uint32_t offset, uint32_t info, const std::string& source) {
        const auto start_of = [&elf](uint32_t segment) {
            return segment < elf.segments.size() ? elf.segments[segment].vaddr : 0u;
        };
        elf.relocations.push_back(Relocation{offset + start_of((info >> 8) & 0xFFu), start_of((info >> 16) & 0xFFu),
                                             static_cast<uint8_t>(info & 0xFFu), info >> 8, source});
    };

    // Section headers
    if (shnum > 0 && shoff > 0 && shentsize >= 40) {
        std::vector<Section> raw_sections;
        raw_sections.reserve(shnum);
        for (uint16_t i = 0; i < shnum; ++i) {
            const size_t off = static_cast<size_t>(shoff) + static_cast<size_t>(i) * shentsize;
            if (off + 40 > bytes.size()) {
                throw std::runtime_error("Section header out of bounds");
            }
            Section s;
            s.info = 0;
            s.type = read_le32(bytes.data() + off + 4);
            s.flags = read_le32(bytes.data() + off + 8);
            s.addr = read_le32(bytes.data() + off + 12);
            s.offset = read_le32(bytes.data() + off + 16);
            s.size = read_le32(bytes.data() + off + 20);
            s.link = read_le32(bytes.data() + off + 24);
            s.info = read_le32(bytes.data() + off + 28);
            s.addralign = read_le32(bytes.data() + off + 32);
            s.entsize = read_le32(bytes.data() + off + 36);
            // Store sh_name temporarily in addr? No, re-read below.
            raw_sections.push_back(std::move(s));
        }

        const uint8_t* strtab = nullptr;
        size_t strtab_size = 0;
        if (shstrndx < shnum) {
            const auto& shs = raw_sections[shstrndx];
            if (static_cast<size_t>(shs.offset) + shs.size <= bytes.size()) {
                strtab = bytes.data() + shs.offset;
                strtab_size = shs.size;
            }
        }

        for (uint16_t i = 0; i < shnum; ++i) {
            const size_t off = static_cast<size_t>(shoff) + static_cast<size_t>(i) * shentsize;
            const uint32_t name_off = read_le32(bytes.data() + off + 0);
            if (strtab && name_off < strtab_size) {
                raw_sections[i].name =
                    read_fixed_cstr(strtab + name_off, strtab_size - name_off);
            }
        }

        // Undefined weak symbols resolve to 0 and absolute symbols are fixed, so
        // SHT_REL entries against them must not follow the load address.
        const auto symbol_moves = [&](uint32_t symtab, uint32_t index) {
            if (index == 0 || symtab >= raw_sections.size()) return true;
            const auto& table = raw_sections[symtab];
            const uint64_t entry = static_cast<uint64_t>(table.offset) + index * 16ull;
            if (index >= table.size / 16u || entry + 16u > bytes.size()) return true;
            const uint16_t section = read_le16(bytes.data() + entry + 14);
            return section != SHN_UNDEF && section != SHN_ABS;
        };

        for (const auto& s : raw_sections) {
            if (s.name == ".rodata.sceModuleInfo" &&
                static_cast<size_t>(s.offset) + s.size <= bytes.size()) {
                parse_module_info_from_bytes(elf, bytes.data() + s.offset, s.size);
                elf.module_info.address = s.addr;
            }
            // A linked ELF keeps SHT_REL tables for its debug sections too. Their
            // offsets are section-relative, so applying them would corrupt code.
            const bool targets_memory = s.type != SHT_REL || s.info == 0 || s.info >= shnum ||
                                        (raw_sections[s.info].flags & SHF_ALLOC) != 0;
            if ((s.type == SHT_REL || s.type == SHT_PRXRELOC) && targets_memory && s.entsize >= 8 &&
                static_cast<size_t>(s.offset) + s.size <= bytes.size()) {
                for (uint32_t pos = 0; pos + 8 <= s.size; pos += s.entsize) {
                    const uint32_t r_offset = read_le32(bytes.data() + s.offset + pos);
                    const uint32_t r_info = read_le32(bytes.data() + s.offset + pos + 4);
                    if (s.type == SHT_REL && !symbol_moves(s.link, r_info >> 8)) continue;
                    if (s.type == SHT_PRXRELOC) {
                        add_prx_relocation(r_offset, r_info, s.name);
                    } else {
                        elf.relocations.push_back(
                            Relocation{r_offset, 0u, static_cast<uint8_t>(r_info & 0xFFu), r_info >> 8, s.name});
                    }
                }
            }
        }

        elf.sections = std::move(raw_sections);
    }

    // Files without section names or headers: the first segment's physical address is the file
    // offset of the module info, and relocations are segments of their own.
    if (!elf.module_info.valid && elf.is_prx && !elf.segments.empty()) {
        const size_t offset = elf.segments[0].paddr & 0x7FFFFFFFu;
        if (offset != 0 && offset + kModuleInfoSize <= bytes.size()) {
            parse_module_info_from_bytes(elf, bytes.data() + offset, kModuleInfoSize);
            const auto& first = elf.segments[0];
            if (offset >= first.offset) elf.module_info.address = first.vaddr + static_cast<uint32_t>(offset - first.offset);
        }
    }
    if (elf.relocations.empty()) {
        for (const auto& [offset, size] : relocation_segments) {
            if (static_cast<size_t>(offset) + size > bytes.size()) continue;
            for (uint32_t pos = 0; pos + 8 <= size; pos += 8) {
                add_prx_relocation(read_le32(bytes.data() + offset + pos), read_le32(bytes.data() + offset + pos + 4), "");
            }
        }
    }

    if (elf.relocations.empty() && packed_segment != 0) {
        for (const PackedRelocation& packed : read_packed_relocations(packed_list, packed_segment)) {
            add_prx_relocation(packed.offset, packed.target << 16 | packed.segment << 8 | packed.type, "");
            if (packed.type == R_MIPS_HI16) elf.relocations.back().low = packed.low;
        }
    }

    parse_exports(elf);
    parse_imports(elf);
    return elf;
}

LoadedElf load_elf_from_file(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        throw std::runtime_error("Failed to open ELF file: " + path);
    }
    const auto size = static_cast<size_t>(ifs.tellg());
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(size);
    if (size > 0 && !ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(size))) {
        throw std::runtime_error("Failed to read ELF file: " + path);
    }
    return load_elf_from_memory(buf);
}

} // namespace anypsp::loader
