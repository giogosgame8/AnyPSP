#include "loader/elf_loader.hpp"
#include "loader/program_file.hpp"
#include "recompiler/cfg.hpp"
#include "recompiler/emitter.hpp"
#include "runtime/dispatch.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

/// The addresses in the part `interpreted` of a report that a recompiled program wrote.
std::vector<uint32_t> interpreted_addresses(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error(std::string("Cannot open the report ") + path);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    static const std::string kKey = "\"address\": \"";
    std::vector<uint32_t> addresses;
    for (size_t at = text.find(kKey); at != std::string::npos; at = text.find(kKey, at + 1u)) {
        addresses.push_back(static_cast<uint32_t>(std::strtoul(text.c_str() + at + kKey.size(), nullptr, 16)));
    }
    return addresses;
}

/// The modules that a recompiled program saved with `--keep-modules`: `<address>_<checksum>.prx`.
std::vector<anypsp::recompiler::RecompiledModule> open_modules(const std::string& folder,
                                                               const std::vector<uint32_t>& entries) {
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        if (entry.is_regular_file() && entry.path().extension() == ".prx") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    std::vector<anypsp::recompiler::RecompiledModule> modules;
    for (const auto& path : files) {
        const std::string name = path.filename().string();
        char* end = nullptr;
        const auto address = static_cast<uint32_t>(std::strtoul(name.c_str(), &end, 16));
        if (end != name.c_str() + 8 || *end != '_') {
            throw std::runtime_error(name + " is not named like a module that --keep-modules saved");
        }
        std::ifstream in(path, std::ios::binary);
        const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto& module = modules.emplace_back();
        module.elf = anypsp::loader::load_elf_from_memory(file);
        module.elf.rebase(address);
        module.address = address;
        module.checksum = anypsp::code_checksum(file);
        std::vector<uint32_t> inside;
        std::copy_if(entries.begin(), entries.end(), std::back_inserter(inside),
                     [&](uint32_t entry) { return module.elf.find_segment(entry) != nullptr; });
        module.cfg = anypsp::recompiler::analyze_cfg(module.elf, inside);
        std::cout << "Module " << module.elf.module_info.name << " at 0x" << std::hex << address << std::dec << ": "
                  << module.cfg.functions.size() << " functions\n";
    }
    return modules;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: anypsp-recomp <program: .elf, .prx, .pbp, .iso or .cso> [--out <output_dir>] [--inspect] [--emit-report] [--reloc-base <hex>] [--entries <report.json>] [--modules <folder>]\n";
        return 1;
    }

    std::string input_path = argv[1];
    std::string out_dir, module_folder;
    bool inspect = false;
    bool emit_report = false;
    uint32_t reloc_base = 0;
    std::vector<uint32_t> entries;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--inspect") {
            inspect = true;
        } else if (arg == "--emit-report") {
            emit_report = true;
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

        const auto cfg = anypsp::recompiler::analyze_cfg(elf, entries);
        const auto summary = anypsp::recompiler::emit_cpp_project(
            elf, cfg,
            {out_dir, emit_report, input_path, program.title,
             program.on_disc ? utf8(std::filesystem::absolute(input_path)) : std::string(),
             anypsp::code_checksum(program.executable),
             module_folder.empty() ? std::vector<anypsp::recompiler::RecompiledModule>()
                                   : open_modules(module_folder, entries)});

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
