#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace anypsp::loader {

/// A program taken out of the file it comes in.
struct ProgramFile {
    std::vector<uint8_t> executable; ///< an ELF file
    std::string title;               ///< from its PARAM.SFO, or empty
    bool on_disc = false;            ///< the file is the image of a disc
};

/// Reads an ELF or PRX file, an EBOOT.PBP, or an ISO or CSO image of a disc. Throws
/// std::runtime_error when there is no program in it that is not encrypted: AnyPSP has no keys.
ProgramFile open_program(const std::filesystem::path& path);

} // namespace anypsp::loader
