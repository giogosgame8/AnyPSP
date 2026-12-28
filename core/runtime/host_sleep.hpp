#pragma once

#include <cstdint>

namespace anypsp {

/// Microseconds of the host's monotonic clock, without the time that it was stopped.
uint64_t host_now_us();

/// Stops the clock, and with it all time in the guest, while the program is paused.
void host_clock_stop();
void host_clock_resume();

/// For tests: the clock stands still, and only waiting moves it on. Ends with host_clock_resume().
void host_clock_only_waits();

/// Sleeps until host_now_us() reaches `time`, exact to a few microseconds: the host is
/// woken early and the rest is spent yielding.
void host_sleep_until_us(uint64_t time);

} // namespace anypsp
