#pragma once

#include "loader/elf_loader.hpp"
#include "recompiler/cfg.hpp"

#include <string>
#include <vector>

namespace anypsp::recompiler {

/// A module that the program loads while it runs, relocated to the address it gets, or other code
/// that it reads into memory.
struct RecompiledModule {
    loader::LoadedElf elf;
    CfgResult cfg;
    uint64_t checksum = 0; ///< code_checksum() of its file
    uint32_t address = 0;
    bool is_module = true;
};

struct EmitOptions {
    std::string output_dir;
    bool emit_report = false;
    std::string input_elf_path;
    std::string title;
    std::string disc_image; ///< the disc that the program comes from, or empty
    uint64_t checksum = 0;  ///< code_checksum() of the program's ELF file
    std::vector<RecompiledModule> modules;
    bool large_memory = false; ///< it gets the memory of a PSP-2000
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
