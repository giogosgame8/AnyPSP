#pragma once

#include "loader/elf_loader.hpp"
#include "recompiler/cfg.hpp"

#include <string>

namespace anypsp::recompiler {

struct EmitOptions {
    std::string output_dir;
    bool emit_report = false;
    std::string input_elf_path;
    std::string title;
    std::string disc_image; ///< the disc that the program comes from, or empty
    uint64_t checksum = 0;  ///< code_checksum() of the program's ELF file
};

struct EmitSummary {
    size_t functions_emitted = 0;
    size_t import_stubs_emitted = 0;
    size_t unknown_opcodes = 0;
    size_t vfpu_opcodes = 0;
};

EmitSummary emit_cpp_project(const loader::LoadedElf& elf, const CfgResult& cfg,
                             const EmitOptions& options);

} // namespace anypsp::recompiler
