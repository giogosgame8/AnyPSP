#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace anypsp::prx {

/// The modules that the PSP starts for one of its modes, in this order.
constexpr uint32_t kMenuMode = 0x1;

/// Reads a firmware's list of modules to start, `flash0:/kd/pspbtcnf.bin`. Gives the ones for `mode`, without
/// the program that comes last. Empty when the file is something else.
std::vector<std::string> read_start_list(std::span<const uint8_t> file, uint32_t mode);

} // namespace anypsp::prx
