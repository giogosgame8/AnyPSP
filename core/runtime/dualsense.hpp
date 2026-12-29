#pragma once

#include "runtime/host_settings.hpp"

#include <cstdint>
#include <span>

namespace anypsp {

/// Reads what a DualSense (PlayStation 5 controller) sends, by USB or Bluetooth. Its buttons get the names that
/// the ones in the same place have on an Xbox controller, so Cross is kPadA. Adds the buttons that are held, and
/// the right stick, to `down`; `x` and `y` are the left stick, -1 to 1 with up and right positive. False when it is something else.
bool read_dualsense_report(std::span<const uint8_t> report, HostKeys& down, float& x, float& y);

} // namespace anypsp
