#pragma once

#include <cstdint>

namespace anypsp::prx {
bool kernel_callback_exists(uint32_t id);
bool notify_kernel_callback(uint32_t id, uint32_t arg);
} // namespace anypsp::prx
