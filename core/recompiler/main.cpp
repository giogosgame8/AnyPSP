#include "loader/elf_loader.hpp"
#include "loader/program_file.hpp"
#include "recompiler/cfg.hpp"
#include "recompiler/emitter.hpp"
#include "runtime/code_recorder.hpp"
#include "runtime/dispatch.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

/// The addresses in the part `interpreted` of a report that a recompiled program wrote.
std::vector<uint32_t> interpreted_addresses(const std::filesystem::path& path) {
    std::vector<uint32_t> addresses;
    if (std::filesystem::is_directory(path)) {
        for (const auto& entry : std::filesystem::directory_iterator(path)) {
            if (entry.path().extension() != ".json") continue;
            const auto more = interpreted_addresses(entry.path());
            addresses.insert(addresses.end(), more.begin(), more.end());
        }
        std::sort(addresses.begin(), addresses.end());
        addresses.erase(std::unique(addresses.begin(), addresses.end()), addresses.end());
        return addresses;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open the report " + path.string());
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    static const std::string kKey = "\"address\": \"";
    for (size_t at = text.find(kKey); at != std::string::npos; at = text.find(kKey, at + 1u)) {
        addresses.push_back(static_cast<uint32_t>(std::strtoul(text.c_str() + at + kKey.size(), nullptr, 16)));
    }
    return addresses;
}

/// Code that the program read into memory by itself, or that it keeps among its data. Pages that only have code from
/// the code_ranges() of `program` are left out: `--entries` recompiles that as a part of the program.
std::optional<anypsp::recompiler::RecompiledModule> open_code(std::span<const uint8_t> file,
                                                              const anypsp::loader::LoadedElf& program) {
    using Recorded = anypsp::RecordedCode;
    const auto code = Recorded::from_file(file);
    anypsp::recompiler::RecompiledModule module;
    module.is_module = false;
    module.elf.module_info.name = "(code)";
    const auto parts = anypsp::recompiler::code_ranges(program);
    const auto among_data = [&](uint32_t address) {
        return std::none_of(parts.begin(), parts.end(), [&](const auto& part) { return address >= part.first && address < part.second; });
    };
    const auto is_new = [&](uint32_t address, const Recorded::Page& page) {
        for (uint32_t i = 0; i < page.code.size(); ++i) {
            uint32_t now = 0, before = 0;
            std::memcpy(&now, page.bytes.data() + i * 4u, sizeof(now));
            if (!page.code[i]) continue;
            if (!program.read_u32(address + i * 4u, before) || now != before || among_data(address + i * 4u)) return true;
        }
        return false;
    };
    for (const auto& [address, page] : code.pages) {
        auto& segments = module.elf.segments;
        if (segments.empty() || segments.back().vaddr + segments.back().memsz != address) {
            auto& segment = segments.emplace_back();
            segment.type = 1u; // PT_LOAD
            segment.vaddr = segment.paddr = address;
        }
        auto& segment = segments.back();
        segment.data.insert(segment.data.end(), page.bytes.begin(), page.bytes.end());
        segment.filesz = segment.memsz = static_cast<uint32_t>(segment.data.size());
        if (!is_new(address, page)) continue;
        auto& sections = module.elf.sections;
        if (sections.empty() || sections.back().addr + sections.back().size != address) {
            uint32_t first = 0;
            while (!page.code[first]) ++first;
            auto& section = sections.emplace_back();
            section.flags = 0x4u; // SHF_EXECINSTR
            section.addr = address + first * 4u;
        }
        sections.back().size = address + Recorded::kPageSize - sections.back().addr;
    }
    if (module.elf.sections.empty()) return std::nullopt;
    // The program's import stubs are still functions of the PSP. As code they would do nothing.
    for (const auto& import : program.imports) {
        const auto same = [&](uint32_t address) {
            uint32_t now = 0, before = 0;
            return module.elf.read_u32(address, now) && program.read_u32(address, before) && now == before;
        };
        if (!import.is_variable && import.stub_addr != 0 && same(import.stub_addr) && same(import.stub_addr + 4u)) {
            module.elf.imports.push_back(import);
        }
    }
    module.address = *code.entries.begin();
    module.elf.entry_point = module.address;
    module.cfg = anypsp::recompiler::analyze_cfg(module.elf, std::vector<uint32_t>(code.entries.begin(), code.entries.end()));
    return module;
}

/// What a recompiled program saved with `--keep-modules`: modules as `<address>_<checksum>.prx`, and
/// other code as `<address>_<checksum>.code`.
std::vector<anypsp::recompiler::RecompiledModule> open_modules(const std::string& folder,
                                                               const std::vector<uint32_t>& entries,
                                                               anypsp::loader::LoadedElf& program) {
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const auto type = entry.path().extension();
        if (entry.is_regular_file() && (type == ".prx" || type == ".code")) files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    std::vector<anypsp::recompiler::RecompiledModule> modules;
    const auto announce = [](const anypsp::recompiler::RecompiledModule& module) {
        std::cout << "Module " << module.elf.module_info.name << " at 0x" << std::hex << module.address << std::dec << ": "
                  << module.cfg.functions.size() << " functions\n";
    };
    for (const auto& path : files) {
        std::ifstream in(path, std::ios::binary);
        const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (path.extension() == ".code") {
            if (auto code = open_code(file, program)) {
                modules.push_back(std::move(*code));
                announce(modules.back());
            }
            continue;
        }
        const std::string name = path.filename().string();
        char* end = nullptr;
        const auto address = static_cast<uint32_t>(std::strtoul(name.c_str(), &end, 16));
        if (end != name.c_str() + 8 || *end != '_') {
            throw std::runtime_error(name + " is not named like a module that --keep-modules saved");
        }
        auto& module = modules.emplace_back();
        module.elf = anypsp::loader::load_elf_from_memory(file);
        module.elf.rebase(address);
        module.address = address;
        module.checksum = anypsp::code_checksum(file);
    }
    // The addresses of variables are part of the code, which only then is the same as at run time.
    const auto link = [&](anypsp::loader::LoadedElf& user) {
        for (auto& import : user.imports) {
            if (!import.is_variable) continue;
            for (const auto& module : modules) {
                if (const auto at = module.elf.find_variable(import.library, import.nid)) user.link_variable(import, *at);
            }
            if (const auto at = program.find_variable(import.library, import.nid)) user.link_variable(import, *at);
        }
    };
    link(program);
    for (auto& module : modules) {
        if (!module.is_module) continue;
        link(module.elf);
        std::vector<uint32_t> inside;
        std::copy_if(entries.begin(), entries.end(), std::back_inserter(inside),
                     [&](uint32_t entry) { return module.elf.find_segment(entry) != nullptr; });
        module.cfg = anypsp::recompiler::analyze_cfg(module.elf, inside);
        announce(module);
    }
    return modules;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: anypsp-recomp <program: .elf, .prx, .pbp, .iso or .cso> [--out <output_dir>] [--inspect] [--emit-report] [--reloc-base <hex>] [--entries <report.json or folder>] [--modules <folder>] [--large-memory]\n";
        return 1;
    }

    std::string input_path = argv[1];
    std::string out_dir, module_folder;
    bool inspect = false;
    bool emit_report = false, large_memory = false;
    uint32_t reloc_base = 0;
    std::vector<uint32_t> entries;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--inspect") {
            inspect = true;
        } else if (arg == "--emit-report") {
            emit_report = true;
        } else if (arg == "--large-memory") {
            large_memory = true;
        } else if (arg == "--out" && i + 1 < argc) {
            out_dir = argv[++i];
        } else if (arg == "--reloc-base" && i + 1 < argc) {
            reloc_base = static_cast<uint32_t>(std::stoul(argv[++i], nullptr, 0));
        } else if (arg == "--modules" && i + 1 < argc) {
            module_folder = argv[++i];
        } else if (arg == "--entries" && i + 1 < argc) {
            entries = interpreted_addresses(argv[++i]);
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            return 1;
        }
    }

    try {
        const auto program = anypsp::loader::open_program(input_path);
        auto elf = anypsp::loader::load_elf_from_memory(program.executable);
        // Auto-rebase relocatable PSP PRX EBOOTs (ET_PRX / vaddr < 0x08000000) into user RAM
        // so generated executables map cleanly into GuestMemory without manual flags.
        const bool needs_rebase = (elf.is_prx || elf.entry_point < 0x08000000u) &&
                                  !elf.segments.empty() && elf.segments[0].vaddr < 0x08000000u;
        if (reloc_base == 0 && needs_rebase) {
            reloc_base = 0x08804000u; // where the PSP loads a program
        }
        if (reloc_base != 0) {
            const size_t applied = needs_rebase ? elf.rebase(reloc_base) : elf.apply_relocations(reloc_base);
            std::cout << "Applied " << applied << " relocations with base 0x"
                      << std::hex << reloc_base << std::dec << "\n";
        }
        if (inspect) {
            std::cout << elf.format_inspect_summary();
            if (out_dir.empty()) {
                return 0;
            }
        }

        if (out_dir.empty()) {
            std::cerr << "Error: specify --out <output_dir> or --inspect\n";
            return 1;
        }

        auto modules = module_folder.empty() ? std::vector<anypsp::recompiler::RecompiledModule>()
                                             : open_modules(module_folder, entries, elf);
        const auto cfg = anypsp::recompiler::analyze_cfg(elf, entries);
        const auto summary = anypsp::recompiler::emit_cpp_project(
            elf, cfg,
            {out_dir, emit_report, input_path, program.title,
             program.on_disc ? utf8(std::filesystem::absolute(input_path)) : std::string(),
             anypsp::code_checksum(program.executable),
             std::move(modules),
             large_memory || program.large_memory});

        std::cout << "Recompiled " << input_path << " -> " << out_dir << "\n"
                  << "  Functions emitted:    " << summary.functions_emitted << "\n"
                  << "  Import stubs emitted: " << summary.import_stubs_emitted << "\n"
                  << "  VFPU opcodes seen:    " << summary.vfpu_opcodes << "\n"
                  << "  Unknown opcodes:      " << summary.unknown_opcodes << "\n";
    } catch (const std::exception& ex) {
        std::cerr << "[anypsp-recomp error] " << ex.what() << "\n";
        return 1;
    }

    return 0;
}
