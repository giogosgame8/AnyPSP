#include "runtime/host_sleep.hpp"

#include <chrono>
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

uint64_t host_now_us() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

void host_sleep_until_us(uint64_t time) {
    for (uint64_t now = host_now_us(); now < time; now = host_now_us()) {
        if (time - now > kMargin) {
            host_sleep_us(time - now - kMargin);
        } else {
            std::this_thread::yield();
        }
    }
}

} // namespace anypsp
