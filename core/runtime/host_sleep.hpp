#pragma once

#include <cstdint>

namespace anypsp {

/// Microseconds of the host's monotonic clock, without the time that it was stopped. All time in the guest comes from
/// here, so it runs faster and slower together with everything else.
uint64_t host_now_us();

/// How fast the clock runs, in percent of the real one.
void host_clock_set_speed(uint32_t percent);
uint32_t host_clock_speed();

/// How many microseconds the clock is ahead of a real one because of its speed, or behind (negative).
int64_t host_clock_ahead_us();

/// Microseconds since 1970 by the computer's date, and that much ahead: programs measure time with the date, too.
uint64_t host_date_us();

/// How far the date is set away from the computer's, whose own clock is never changed.
void host_date_set_shift(int64_t microseconds);
int64_t host_date_shift();

/// Stops the clock, and with it all time in the guest, while the program is paused.
void host_clock_stop();
void host_clock_resume();

/// For tests: the clock stands still, and only waiting moves it on. Ends with host_clock_resume().
void host_clock_only_waits();

/// Sleeps until host_now_us() reaches `time`, exact to a few microseconds: the host is
/// woken early and the rest is spent yielding.
void host_sleep_until_us(uint64_t time);

} // namespace anypsp
