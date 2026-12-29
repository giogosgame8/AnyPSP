#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace anypsp::loader {

/// One place that a packed list names.
struct PackedRelocation {
    uint32_t segment = 0, offset = 0; // of the word to change
    uint32_t target = 0;              // the segment that the address in it belongs to
    uint8_t type = 0;                 // R_MIPS_*
    int16_t low = 0;                  // the lower half that belongs to an upper one
};

/// Reads the packed list of the segment type 0x700000A1, which the firmware and later games have. `segment` is
/// the place of the list among the program headers. Throws std::runtime_error when it makes no sense.
std::vector<PackedRelocation> read_packed_relocations(std::span<const uint8_t> list, size_t segment);

} // namespace anypsp::loader
