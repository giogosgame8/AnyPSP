#include "loader/elf_loader.hpp"
#include "recompiler/cfg.hpp"
#include "recompiler/emitter.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: anypsp-recomp <input.elf> [--out <output_dir>] [--inspect] [--emit-report] [--reloc-base <hex>]\n";
        return 1;
    }

    std::string input_path = argv[1];
    std::string out_dir;
    bool inspect = false;
    bool emit_report = false;
    uint32_t reloc_base = 0;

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
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            return 1;
        }
    }

    try {
        auto elf = anypsp::loader::load_elf_from_file(input_path);
        // Auto-rebase relocatable PSP PRX EBOOTs (ET_PRX / vaddr < 0x08000000) into user RAM
        // so generated executables map cleanly into GuestMemory without manual flags.
        const bool needs_rebase = (elf.is_prx || elf.entry_point < 0x08000000u) &&
                                  !elf.segments.empty() && elf.segments[0].vaddr < 0x08000000u;
        if (reloc_base == 0 && needs_rebase) {
            reloc_base = 0x08804000u; // where the PSP loads a program
        }
        if (reloc_base != 0) {
            const size_t applied = elf.apply_relocations(reloc_base);
            if (needs_rebase) {
                for (auto& s : elf.segments) s.vaddr += reloc_base;
                for (auto& sc : elf.sections) {
                    if (sc.addr != 0 || (sc.flags & 0x2u) != 0) sc.addr += reloc_base;
                }
                elf.entry_point += reloc_base;
                if (elf.module_info.valid) elf.module_info.gp_value += reloc_base;
                for (auto& imp : elf.imports) {
                    if (imp.stub_addr != 0) imp.stub_addr += reloc_base;
                }
                for (auto& exp : elf.exports) {
                    if (exp.target_addr != 0) exp.target_addr += reloc_base;
                }
                for (auto& rel : elf.relocations) {
                    rel.offset += reloc_base;
                }
            }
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

        const auto cfg = anypsp::recompiler::analyze_cfg(elf);
        const auto summary = anypsp::recompiler::emit_cpp_project(
            elf, cfg, {out_dir, emit_report, input_path});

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
