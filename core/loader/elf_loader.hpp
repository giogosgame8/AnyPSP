#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anypsp::loader {

constexpr uint32_t ELF_MAGIC = 0x464C457Fu; // "\x7FELF" LE
constexpr uint16_t EM_MIPS = 8;
constexpr uint32_t PT_LOAD = 1;
constexpr uint32_t SHT_REL = 9;
constexpr uint32_t PF_X = 0x1;
constexpr uint32_t PF_W = 0x2;
constexpr uint32_t PF_R = 0x4;

// PSP/MIPS relocation types
constexpr uint8_t R_MIPS_NONE = 0;
constexpr uint8_t R_MIPS_16 = 1;
constexpr uint8_t R_MIPS_32 = 2;
constexpr uint8_t R_MIPS_26 = 4;
constexpr uint8_t R_MIPS_HI16 = 5;
constexpr uint8_t R_MIPS_LO16 = 6;

struct Segment {
    uint32_t type = 0;
    uint32_t offset = 0;
    uint32_t vaddr = 0;
    uint32_t paddr = 0;
    uint32_t filesz = 0;
    uint32_t memsz = 0;
    uint32_t flags = 0;
    uint32_t align = 0;
    std::vector<uint8_t> data;

    bool is_executable() const { return (flags & PF_X) != 0; }
};

struct Section {
    std::string name;
    uint32_t type = 0;
    uint32_t flags = 0;
    uint32_t addr = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    uint32_t link = 0;
    uint32_t info = 0;
    uint32_t addralign = 0;
    uint32_t entsize = 0;
};

struct Relocation {
    uint32_t offset = 0; // address of the word to change
    uint32_t addend = 0; // start of the segment the address in it belongs to
    uint8_t type = 0;
    uint32_t sym_info = 0;
    std::string section_name;
    std::optional<int16_t> low = {}; // for R_MIPS_HI16, when the file names its lower half; otherwise the next R_MIPS_LO16
};

struct ModuleInfo {
    bool valid = false;
    uint16_t attributes = 0;
    uint16_t version = 0;
    std::string name;
    uint32_t address = 0; // of this record in memory, 0 when unknown
    uint32_t gp_value = 0;
    uint32_t ent_top = 0;
    uint32_t ent_end = 0;
    uint32_t stub_top = 0;
    uint32_t stub_end = 0;
};

struct ExportEntry {
    std::string library;
    uint32_t nid = 0;
    uint32_t target_addr = 0;
    bool is_variable = false;
};

/// A place in the program that holds the address of an imported variable, or half of it.
struct VariableUse {
    uint8_t type = 0; // R_MIPS_32, R_MIPS_HI16 or R_MIPS_LO16
    uint32_t address = 0;
};

/// Moves the address in all these places by `distance`: before the first time, they hold an offset.
void move_variable(std::span<const VariableUse> uses, uint32_t distance, const std::function<uint32_t(uint32_t)>& read,
                   const std::function<void(uint32_t, uint32_t)>& write);

struct ImportEntry {
    std::string library;
    uint32_t nid = 0;
    uint32_t stub_addr = 0;
    bool is_variable = false;
    std::vector<VariableUse> uses = {};
    uint32_t linked_to = 0; // the variable's address when link_variable() has put it in
};

struct LoadedElf {
    uint16_t type = 0;
    uint16_t machine = 0;
    uint32_t entry_point = 0;
    uint32_t flags = 0;
    bool is_prx = false;

    std::vector<Segment> segments;
    std::vector<Section> sections;
    std::vector<Relocation> relocations;
    ModuleInfo module_info;
    std::vector<ExportEntry> exports;
    std::vector<ImportEntry> imports;

    bool read_u32(uint32_t vaddr, uint32_t& out) const;
    bool write_u32(uint32_t vaddr, uint32_t value);
    bool read_cstr(uint32_t vaddr, std::string& out, size_t max_len = 128) const;
    const Segment* find_segment(uint32_t vaddr) const;
    Segment* find_segment_mut(uint32_t vaddr);
    /// Applies MIPS/PSP relocations (R_MIPS_32, R_MIPS_26, R_MIPS_HI16, R_MIPS_LO16)
    /// relative to `reloc_base`. Returns number of relocations applied.
    size_t apply_relocations(uint32_t reloc_base);
    /// Relocates a PRX linked at address 0 to `base` and moves every address in this structure.
    /// Returns the number of relocations applied.
    size_t rebase(uint32_t base);
    /// Puts the address of an imported variable everywhere it belongs.
    void link_variable(ImportEntry& import, uint32_t address);
    /// Address of an exported variable.
    std::optional<uint32_t> find_variable(std::string_view library, uint32_t nid) const;
    /// Bytes of code and read-only data, writable data, and zeroed memory, as the PSP reports them.
    struct MemorySizes {
        uint32_t text = 0;
        uint32_t data = 0;
        uint32_t bss = 0;
    };
    MemorySizes memory_sizes() const;
    /// Address of an export without a library name, such as `module_start`.
    std::optional<uint32_t> find_module_export(std::string_view name) const;
    /// The words that an export such as `module_start_thread_parameter` points to: count, priority,
    /// stack size, attributes.
    std::optional<std::array<uint32_t, 4>> thread_parameters(std::string_view name) const;
    /// What the thread that runs a program's module_start gets.
    struct StartThread {
        uint32_t priority = 0x20;
        uint32_t stack_size = 0x40000;
    };
    StartThread start_thread() const;
    /// First address after the loaded segments.
    uint32_t end_address() const;
    std::string format_inspect_summary() const;
};

constexpr uint32_t kNoEntryPoint = 0xFFFFFFFFu;

LoadedElf load_elf_from_memory(std::span<const uint8_t> bytes);
LoadedElf load_elf_from_file(const std::string& path);

} // namespace anypsp::loader
