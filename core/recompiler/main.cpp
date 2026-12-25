#include "loader/elf_loader.hpp"
#include "recompiler/cfg.hpp"
#include "recompiler/emitter.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: anypsp-recomp <input.elf> [--out <output_dir>] [--inspect] [--emit-report]\n";
        return 1;
    }

    std::string input_path = argv[1];
    std::string out_dir;
    bool inspect = false;
    bool emit_report = false;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--inspect") {
            inspect = true;
        } else if (arg == "--emit-report") {
            emit_report = true;
        } else if (arg == "--out" && i + 1 < argc) {
            out_dir = argv[++i];
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            return 1;
        }
    }

    try {
        const auto elf = anypsp::loader::load_elf_from_file(input_path);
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
