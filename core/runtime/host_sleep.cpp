#include "runtime/host_sleep.hpp"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

namespace anypsp {
namespace {

#ifdef _WIN32
// std::this_thread::sleep_for rounds up to the system timer tick, up to 15.6 ms. A
// high-resolution timer (Windows 10 1803 and later) oversleeps by about 0.5 ms.
constexpr uint64_t kMargin = 800;

void host_sleep_us(uint64_t usec) {
    struct Timer {
        HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_ALL_ACCESS);
        ~Timer() {
            if (handle) CloseHandle(handle);
        }
    };
    thread_local const Timer timer;
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(usec * 10u); // relative, in 100 ns units
    if (timer.handle && SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer.handle, INFINITE);
    } else if (usec > 16000u) {
        std::this_thread::sleep_for(std::chrono::microseconds(usec - 16000u));
    } else {
        std::this_thread::yield();
    }
}
#else
constexpr uint64_t kMargin = 120;

void host_sleep_us(uint64_t usec) { std::this_thread::sleep_for(std::chrono::microseconds(usec)); }
#endif

} // namespace

namespace {

std::atomic<uint64_t> g_stopped_at{0}; // 0 while the clock runs
std::atomic<uint64_t> g_time_lost{0};
std::atomic<bool> g_only_waits{false}; // a stopped clock that waiting moves on
std::atomic<uint32_t> g_speed{100};

uint64_t running_clock() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count()) * g_speed.load() / 100u;
}

/// By how much changed speeds have moved the clock ahead of the real one.
struct Ahead {
    std::mutex mutex;
    int64_t before = 0;      // from the speeds until `since`
    uint64_t since = 0;      // host_now_us() when the speed changed last
    int64_t at(uint64_t now) const {
        const auto passed = static_cast<int64_t>(now - since);
        return before + passed - passed * 100 / static_cast<int64_t>(g_speed.load());
    }
};
constinit Ahead g_ahead;

} // namespace

uint64_t host_now_us() {
    for (;;) {
        const uint64_t lost = g_time_lost.load();
        if (const uint64_t stopped = g_stopped_at.load()) return stopped;
        const uint64_t now = running_clock() - lost;
        // Another thread may have stopped and resumed the clock in between, perhaps with another speed.
        if (g_stopped_at.load() == 0 && g_time_lost.load() == lost) return now;
    }
}

void host_clock_stop() {
    if (g_stopped_at.load() == 0) g_stopped_at.store(host_now_us());
}

void host_clock_resume() {
    const uint64_t stopped = g_stopped_at.load();
    if (stopped == 0) return;
    g_only_waits.store(false);
    g_time_lost.store(running_clock() - stopped);
    g_stopped_at.store(0);
}

void host_clock_set_speed(uint32_t percent) {
    const std::lock_guard lock(g_ahead.mutex);
    const bool was_stopped = g_stopped_at.load() != 0;
    host_clock_stop();
    const uint64_t now = host_now_us();
    g_ahead.before = g_ahead.at(now);
    g_ahead.since = now;
    g_speed.store(std::clamp(percent, 1u, 1000u));
    if (!was_stopped) host_clock_resume();
}

static std::atomic<int64_t> g_date_shift{0};

uint32_t host_clock_speed() { return g_speed.load(); }

int64_t host_clock_ahead_us() {
    const std::lock_guard lock(g_ahead.mutex);
    return g_ahead.at(host_now_us());
}

uint64_t host_date_us() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count() + host_clock_ahead_us() + g_date_shift.load());
}

void host_date_set_shift(int64_t microseconds) { g_date_shift.store(microseconds); }

int64_t host_date_shift() { return g_date_shift.load(); }

void host_clock_only_waits() {
    host_clock_stop();
    g_only_waits.store(true);
}

namespace {

/// ANYPSP_SKIP_WAITS=1: nobody waits, the clock jumps ahead instead. A run then takes as long as
/// the computer needs for it, which is good for measuring and for tests.
bool skips_waits() {
    static const bool skips = std::getenv("ANYPSP_SKIP_WAITS") != nullptr;
    return skips;
}

} // namespace

void host_sleep_until_us(uint64_t time) {
    if (g_only_waits.load()) {
        uint64_t now = g_stopped_at.load();
        while (now != 0 && now < time && !g_stopped_at.compare_exchange_weak(now, time)) {}
        if (now != 0) return;
    }
    if (skips_waits()) {
        const uint64_t now = host_now_us();
        if (now < time) g_time_lost.fetch_sub(time - now); // may wrap around, which does no harm
        return;
    }
    for (uint64_t now = host_now_us(); now < time; now = host_now_us()) {
        const uint64_t real = (time - now) * 100u / g_speed.load();
        if (g_stopped_at.load() != 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } else if (real > kMargin) {
            host_sleep_us(real - kMargin);
        } else {
            std::this_thread::yield();
        }
    }
}

} // namespace anypsp
