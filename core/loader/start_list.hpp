#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace anypsp::loader {

/// The modules that the PSP starts for one of its modes, in this order.
constexpr uint32_t kMenuMode = 0x1;

/// Reads a firmware's list of modules to start, `flash0:/kd/pspbtcnf.bin`. Gives the ones for `mode`, without
/// the program that comes last. Empty when the file is something else.
std::vector<std::string> read_start_list(std::span<const uint8_t> file, uint32_t mode);

/// Those of the list that AnyPSP needs from the firmware to start the PSP's menu. It stands in for the other drivers.
std::vector<std::string> menu_modules(std::span<const uint8_t> file);

} // namespace anypsp::loader
