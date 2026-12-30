#pragma once

#include <cstdint>

namespace anypsp::prx {

/// 0 when the USB driver of that name is stopped, else a number that is new for every start.
uint32_t usb_driver_session(const char* name);

} // namespace anypsp::prx
