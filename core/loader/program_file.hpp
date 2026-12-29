#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace anypsp::loader {

/// A program taken out of the file it comes in.
struct ProgramFile {
    std::vector<uint8_t> executable; ///< an ELF file
    std::string title;               ///< from its PARAM.SFO, or empty
    bool on_disc = false;            ///< the file is the image of a disc
    bool large_memory = false;       ///< homebrew that asks for the memory of a PSP-2000
};

/// Reads an ELF or PRX file, an EBOOT.PBP, or an ISO or CSO image of a disc. Throws
/// std::runtime_error when there is no program in it that is not encrypted: AnyPSP has no keys.
ProgramFile open_program(const std::filesystem::path& path);

/// The same for an ELF, PRX or PBP file in memory.
ProgramFile open_program(std::span<const uint8_t> file);

} // namespace anypsp::loader
