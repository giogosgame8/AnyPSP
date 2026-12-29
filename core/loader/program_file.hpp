#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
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

/// The files in a PBP that say what it is, by their place in it.
enum class PbpPart : size_t { Param = 0, Icon = 1, Background = 4 };

/// Reads one of them without the rest of the PBP, which can be large. Nothing when the file is not a PBP or is
/// damaged; an empty file when the PBP lacks it or it is larger than `largest` bytes.
std::optional<std::vector<uint8_t>> read_pbp_part(const std::filesystem::path& path, PbpPart part, uint32_t largest);

} // namespace anypsp::loader
