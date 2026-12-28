#pragma once

#include <cstdint>

namespace anypsp {

/// Microseconds of the host's monotonic clock.
uint64_t host_now_us();

/// Sleeps until host_now_us() reaches `time`, exact to a few microseconds: the host is
/// woken early and the rest is spent yielding.
void host_sleep_until_us(uint64_t time);

} // namespace anypsp
