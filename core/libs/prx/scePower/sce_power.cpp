#include "libs/prx/scePower/sce_power.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

namespace anypsp::prx {
namespace {

BatteryState g_battery;

// Timers since the last sign of the user, as in uOFW's idleTimer.c: 0 puts the PSP to sleep, 1 and 2 belong to the screen.
constexpr uint32_t kIdleTimers = 8;
std::array<std::atomic<uint64_t>, kIdleTimers> g_idle_since{}; // also set when a button changes, by the window
uint32_t g_idle_enabled = (1u << kIdleTimers) - 1u;

// Codes from PSPSDK's public pspkerror.h (SCE_ERROR_*).
constexpr uint32_t kErrAlready = 0x80000020u;
constexpr uint32_t kErrOutOfMemory = 0x80000022u;
constexpr uint32_t kErrPrivRequired = 0x80000023u;
constexpr uint32_t kErrNotFound = 0x80000025u;
constexpr uint32_t kErrInvalidId = 0x80000100u;
constexpr uint32_t kErrInvalidIndex = 0x80000102u;
constexpr uint32_t kErrInvalidMode = 0x80000107u;
constexpr uint32_t kErrInvalidValue = 0x800001feu;
constexpr uint32_t kErrNoBattery = 0x802B0100u;

// Clocks in MHz. As recorded by pspautotests power/freq, the PLL has these steps in the
// range programs may use, the bus always runs at half of it, and the CPU gets the largest
// multiple of 1/511 of it that is not above the requested speed.
constexpr float kPllSteps[] = {1332.0f / 7.0f, 222.0f, 266.4f, 333.0f};
constexpr uint32_t kClockDivider = 511;
float g_pll_mhz = 222.0f;
float g_cpu_mhz = 222.0f;

void set_cpu_clock(uint32_t mhz) {
    const auto part = static_cast<uint32_t>(std::floor(static_cast<double>(mhz * kClockDivider) / g_pll_mhz));
    g_cpu_mhz = g_pll_mhz * static_cast<float>(std::min(part, kClockDivider)) / kClockDivider;
}

void return_float_in_f0(CpuContext* ctx, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    ctx->f[0] = v;
    ctx->r[2] = bits;
}

void scePowerSetClockFrequency(CpuContext* ctx) {
    const uint32_t pll = ctx->r[4], cpu = ctx->r[5], bus = ctx->r[6];
    if (pll < 19 || pll > 333 || cpu == 0 || cpu > pll || bus == 0 || bus > 166) {
        ctx->r[2] = kErrInvalidValue;
        return;
    }
    // The steps are named by their whole part, so 190 and 266 are exact matches.
    g_pll_mhz = *std::find_if(std::begin(kPllSteps), std::end(kPllSteps),
                              [pll](float step) { return pll <= static_cast<uint32_t>(step); });
    set_cpu_clock(cpu);
    ctx->r[2] = 0;
}
void scePowerSetCpuClockFrequency(CpuContext* ctx) {
    const uint32_t cpu = ctx->r[4];
    if (cpu == 0 || cpu > static_cast<uint32_t>(g_pll_mhz)) {
        ctx->r[2] = kErrInvalidValue;
        return;
    }
    set_cpu_clock(cpu);
    ctx->r[2] = 0;
}
void scePowerSetBusClockFrequency(CpuContext* ctx) {
    const uint32_t bus = ctx->r[4];
    ctx->r[2] = bus == 0 || bus > static_cast<uint32_t>(g_pll_mhz / 2.0f) ? kErrInvalidValue : 0u;
}
void scePowerGetCpuClockFrequencyInt(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_cpu_mhz); }
void scePowerGetCpuClockFrequency(CpuContext* ctx) { scePowerGetCpuClockFrequencyInt(ctx); }
void scePowerGetCpuClockFrequencyFloat(CpuContext* ctx) {
    return_float_in_f0(ctx, g_cpu_mhz);
}
void scePowerGetBusClockFrequencyInt(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_pll_mhz / 2.0f); }
void scePowerGetBusClockFrequency(CpuContext* ctx) { scePowerGetBusClockFrequencyInt(ctx); }
void scePowerGetBusClockFrequencyFloat(CpuContext* ctx) {
    return_float_in_f0(ctx, g_pll_mhz / 2.0f);
}
void scePowerGetBatteryLifePercent(CpuContext* ctx) {
    ctx->r[2] = g_battery.present ? battery_percent() : kErrNoBattery;
}
void scePowerGetBatteryLifeTime(CpuContext* ctx) {
    // With the power supply there is nothing to estimate.
    ctx->r[2] = g_battery.online ? 0u : g_battery.present ? g_battery.minutes : kErrNoBattery;
}
void scePowerGetBatteryRemainCapacity(CpuContext* ctx) {
    ctx->r[2] = g_battery.present ? g_battery.remaining_mah : kErrNoBattery;
}
void scePowerGetBatteryFullCapacity(CpuContext* ctx) {
    ctx->r[2] = g_battery.present ? g_battery.capacity_mah : kErrNoBattery;
}
void scePowerGetBatteryTemp(CpuContext* ctx) {
    ctx->r[2] = g_battery.present ? static_cast<uint32_t>(g_battery.temperature) : kErrNoBattery;
}
void scePowerGetBatteryVolt(CpuContext* ctx) {
    ctx->r[2] = g_battery.present ? g_battery.millivolts : kErrNoBattery;
}
void scePowerGetBatteryChargingStatus(CpuContext* ctx) {
    ctx->r[2] = g_battery.charging_status;
}
void scePowerIsPowerOnline(CpuContext* ctx) {
    ctx->r[2] = g_battery.online;
}
void scePowerIsBatteryExist(CpuContext* ctx) {
    ctx->r[2] = g_battery.present;
}
void scePowerIsBatteryCharging(CpuContext* ctx) {
    ctx->r[2] = battery_charging();
}
void scePowerIsLowBattery(CpuContext* ctx) {
    ctx->r[2] = g_battery.present && battery_percent() <= 12;
}
void scePowerIsSuspendRequired(CpuContext* ctx) {
    ctx->r[2] = g_battery.present && !g_battery.online && battery_percent() <= 5;
}
/// The bits name the timers that start again, 0 means all.
void scePowerTick(CpuContext* ctx) {
    const uint32_t timers = ctx->r[4] != 0 ? ctx->r[4] : UINT32_MAX;
    for (uint32_t i = 0; i < kIdleTimers; ++i)
        if ((timers >> i) & 1u) g_idle_since[i] = host_now_us();
    ctx->r[2] = 0;
}
// Virtual transitions only. No host power management calls are made.
std::array<uint32_t, 16> g_power_callbacks{};
std::array<uint32_t, 16> g_callback_modes{};
uint32_t g_power_locks = 0;
uint32_t g_resume_count = 0;
uint32_t g_pending_request = 0;
uint32_t g_refresh_mode = 0;
bool g_permit_charging = true;
bool g_usb_charging = true;

uint32_t power_flags() {
    return (g_battery.online ? 0x1000u : 0u) | (g_battery.present ? 0x80u : 0u) |
           (g_battery.present && battery_percent() <= 12 ? 0x100u : 0u) | battery_percent();
}
void send_power_event(uint32_t event) {
    for (auto& id : g_power_callbacks)
        if (id && !notify_kernel_callback(id, event | power_flags()))
            id = 0;
}
/// Programs may use the first 16 of the 32 slots. Returns 0 for one of those.
uint32_t callback_slot_error(uint32_t slot) {
    if (slot >= 32) return kErrInvalidIndex;
    return slot >= g_power_callbacks.size() ? kErrPrivRequired : 0u;
}
void scePowerRegisterCallback(CpuContext* ctx) {
    for (auto& id : g_power_callbacks)
        if (id && !kernel_callback_exists(id))
            id = 0;
    const bool automatic = ctx->r[4] == UINT32_MAX;
    auto slot = ctx->r[4];
    if (automatic) {
        slot = static_cast<uint32_t>(
            std::find(g_power_callbacks.begin(), g_power_callbacks.end(), 0u) -
            g_power_callbacks.begin());
    } else if (const uint32_t error = callback_slot_error(slot)) {
        ctx->r[2] = error;
        return;
    }
    if (!kernel_callback_exists(ctx->r[5])) {
        ctx->r[2] = kErrInvalidId;
        return;
    }
    if (slot >= g_power_callbacks.size() || g_power_callbacks[slot]) {
        ctx->r[2] = automatic ? kErrOutOfMemory : kErrAlready;
        return;
    }
    notify_kernel_callback(ctx->r[5], power_flags());
    g_power_callbacks[slot] = ctx->r[5];
    g_callback_modes[slot] = 0;
    ctx->r[2] = automatic ? slot : 0;
}
void scePowerUnregisterCallback(CpuContext* ctx) {
    const auto slot = ctx->r[4];
    ctx->r[2] = callback_slot_error(slot);
    if (ctx->r[2] != 0) return;
    if (!g_power_callbacks[slot]) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    g_power_callbacks[slot] = 0;
}
void scePowerLock(CpuContext* ctx) {
    if (g_power_locks == UINT32_MAX) {
        ctx->r[2] = 0x80000103u;
        return;
    }
    ++g_power_locks;
    ctx->r[2] = 0;
}
void scePowerUnlock(CpuContext* ctx) {
    if (!g_power_locks) {
        ctx->r[2] = 0x80000103u;
        return;
    }
    --g_power_locks;
    ctx->r[2] = 0;
}
void request_power(CpuContext* ctx, uint32_t event) {
    if (g_power_locks || g_pending_request) {
        ctx->r[2] = 0x80000021u;
        return;
    }
    g_pending_request = event;
    send_power_event(event);
    ctx->r[2] = 0;
}
void scePowerRequestSuspend(CpuContext* ctx) {
    request_power(ctx, 0x10000u);
}
void scePowerRequestStandby(CpuContext* ctx) {
    request_power(ctx, 0x80000u);
}
void scePowerWaitRequestCompletion(CpuContext* ctx) {
    if (g_pending_request) {
        g_pending_request = 0;
        ++g_resume_count;
        reset_power_idle_timer();
        send_power_event(0x40000u);
    }
    ctx->r[2] = 0;
}
void scePowerGetGeEdramRefreshMode(CpuContext* ctx) {
    ctx->r[2] = g_refresh_mode;
}
void scePowerSetGeEdramRefreshMode(CpuContext* ctx) {
    g_refresh_mode = ctx->r[4];
    ctx->r[2] = 0;
}
void scePowerBatteryPermitCharging(CpuContext* ctx) {
    g_permit_charging = true;
    ctx->r[2] = 0;
}
void scePowerBatteryForbidCharging(CpuContext* ctx) {
    g_permit_charging = false;
    ctx->r[2] = 0;
}
void scePowerBatteryEnableUsbCharging(CpuContext* ctx) {
    g_usb_charging = true;
    ctx->r[2] = 0;
}
void scePowerBatteryDisableUsbCharging(CpuContext* ctx) {
    g_usb_charging = false;
    ctx->r[2] = 0;
}
void scePowerGetUsbChargingCapable(CpuContext* ctx) {
    ctx->r[2] = g_battery.usb_capable;
}
/// Both return whether the timer was on.
void scePowerIdleTimerEnable(CpuContext* ctx) {
    const uint32_t slot = ctx->r[4];
    ctx->r[2] = slot < kIdleTimers ? (g_idle_enabled >> slot) & 1u : kErrInvalidIndex;
    if (slot < kIdleTimers) g_idle_enabled |= 1u << slot;
}
void scePowerIdleTimerDisable(CpuContext* ctx) {
    const uint32_t slot = ctx->r[4];
    ctx->r[2] = slot < kIdleTimers ? (g_idle_enabled >> slot) & 1u : kErrInvalidIndex;
    if (slot < kIdleTimers) g_idle_enabled &= ~1u << slot; // those before it go off as well
}
/// scePowerGetIdleTimer(slot, u64* idle_us, u64* due_us). Without a driver's callback the due time is 0, and the
/// second number the system time.
void scePowerGetIdleTimer(CpuContext* ctx) {
    const uint32_t slot = ctx->r[4];
    if (slot >= kIdleTimers) {
        ctx->r[2] = kErrInvalidIndex;
        return;
    }
    if ((ctx->r[5] | ctx->r[6]) >= 0x80000000u) {
        ctx->r[2] = kErrPrivRequired;
        return;
    }
    const uint64_t since = g_idle_since[slot], now = host_now_us(), idle = now - since;
    const auto put = [&](uint32_t address, uint64_t value) {
        if (address == 0) return;
        ctx->mem->write_u32(address, static_cast<uint32_t>(value));
        ctx->mem->write_u32(address + 4u, static_cast<uint32_t>(value >> 32));
    };
    put(ctx->r[5], idle);
    put(ctx->r[6], now);
    ctx->r[2] = static_cast<uint32_t>(idle);
}

uint32_t g_power_sw_mode = 2; // PSP_POWER_SW_MODE_NORMAL

void scePowerBatteryUpdateInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerCancelRequest(CpuContext* ctx) {
    g_pending_request = 0;
    ctx->r[2] = 0;
}
void scePowerGetBacklightMaximum(CpuContext* ctx) { ctx->r[2] = 4; }
void scePowerGetBatteryChargeCycle(CpuContext* ctx) {
    ctx->r[2] = g_battery.present ? g_battery.cycles : kErrNoBattery;
}
/// scePowerGetBatteryElec(s32* milliamps)
void scePowerGetBatteryElec(CpuContext* ctx) {
    ctx->r[2] = g_battery.present ? 0u : kErrNoBattery;
    if (!g_battery.present) return;
    try { ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(g_battery.milliamps)); }
    catch (const MemoryAccessError&) { ctx->r[2] = kErrPrivRequired; }
}
/// Returns 0 when the slot has a callback.
uint32_t used_slot_error(uint32_t slot) {
    if (const uint32_t error = callback_slot_error(slot)) return error;
    return g_power_callbacks[slot] ? 0u : kErrNotFound;
}
/// scePowerGetCallbackMode(slot, s32* mode)
void scePowerGetCallbackMode(CpuContext* ctx) {
    const uint32_t slot = ctx->r[4];
    ctx->r[2] = ctx->r[5] >= 0x80000000u ? kErrPrivRequired : used_slot_error(slot);
    if (ctx->r[2] == 0 && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], g_callback_modes[slot]);
}
/// scePowerSetCallbackMode(slot, mode)
void scePowerSetCallbackMode(CpuContext* ctx) {
    const uint32_t slot = ctx->r[4];
    ctx->r[2] = used_slot_error(slot);
    if (ctx->r[2] == 0) g_callback_modes[slot] = ctx->r[5];
}
// Values as documented by uOFW (power.c, battery.c). The limits are in mAh, 4% and 12% of the
// standard battery of 1800 mAh.
void scePowerGetForceSuspendCapacity(CpuContext* ctx) { ctx->r[2] = 72; }
void scePowerGetLowBatteryCapacity(CpuContext* ctx) { ctx->r[2] = 216; }
/// The PSP gave its temperature up to firmware 1.50. Later ones only return this error.
void scePowerGetInnerTemp(CpuContext* ctx) { ctx->r[2] = 0x802B0010u; }
/// 1: 333 MHz are allowed while Wi-Fi is on, as on every model after the first. This is a PSP-2000.
void scePowerCheckWlanCoexistenceClock(CpuContext* ctx) { ctx->r[2] = 1; }
void scePowerGetPllClockFrequencyInt(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_pll_mhz); }
void scePowerGetPllClockFrequencyFloat(CpuContext* ctx) {
    return_float_in_f0(ctx, g_pll_mhz);
}
void scePowerGetPowerSwMode(CpuContext* ctx) { ctx->r[2] = g_power_sw_mode; }
void scePowerSetPowerSwMode(CpuContext* ctx) {
    g_power_sw_mode = ctx->r[4] & 3u;
    ctx->r[2] = 0;
}
void scePowerGetResumeCount(CpuContext* ctx) {
    ctx->r[2] = g_resume_count;
}
void scePowerIsRequest(CpuContext* ctx) {
    ctx->r[2] = g_pending_request != 0;
}
/// Programs may only ask for the plain restart.
void scePowerRequestColdReset(CpuContext* ctx) {
    if (ctx->r[4] != 0) {
        ctx->r[2] = kErrInvalidMode;
        return;
    }
    restart_console(ctx);
}
// The 4 MB below user memory, lent to one program at a time. scePower and sceSuspend
// share the lock.
bool g_volatile_locked = false;

void write_volatile_block(CpuContext* ctx) {
    if (!ctx->mem) return;
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0x08400000u);
    if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0x00400000u);
}
void lock_volatile_try(CpuContext* ctx) {
    if (g_volatile_locked && guest_runtime_active()) {
        ctx->r[2] = kGuestWouldBlock;
        return;
    }
    g_volatile_locked = true;
    write_volatile_block(ctx);
    ctx->r[2] = 0;
}
void scePowerVolatileMemLock(CpuContext* ctx) {
    if (ctx->r[4] != 0) {
        ctx->r[2] = kErrInvalidMode;
        return;
    }
    if (const uint32_t error = guest_wait_error()) {
        write_volatile_block(ctx); // the hardware reports the block even so
        ctx->r[2] = error;
        return;
    }
    guest_wait_for(ctx, &lock_volatile_try);
}
void scePowerVolatileMemTryLock(CpuContext* ctx) {
    if (ctx->r[4] != 0) {
        ctx->r[2] = kErrInvalidMode;
    } else if (g_volatile_locked) {
        ctx->r[2] = 0x802B0200u; // already locked
    } else {
        lock_volatile_try(ctx);
    }
}
void scePowerVolatileMemUnlock(CpuContext* ctx) {
    if (ctx->r[4] != 0) {
        ctx->r[2] = kErrInvalidMode;
        return;
    }
    if (!g_volatile_locked) {
        ctx->r[2] = 0x800201AEu; // semaphore overflow: it was not locked
        return;
    }
    g_volatile_locked = false;
    ctx->r[2] = 0;
    guest_reschedule();
}

// sceSuspend: the user and kernel names of the same services.
void sceKernelPowerLock(CpuContext* ctx) {
    if (ctx->r[4] != 0) {
        ctx->r[2] = kErrInvalidMode;
        return;
    }
    scePowerLock(ctx);
}
void sceKernelPowerUnlock(CpuContext* ctx) {
    if (ctx->r[4] != 0) {
        ctx->r[2] = kErrInvalidMode;
        return;
    }
    if (g_power_locks) --g_power_locks; // one unlock too many is not an error here
    ctx->r[2] = 0;
}

} // namespace

float pll_clock_mhz() { return g_pll_mhz; }

void reset_power_idle_timer() {
    for (auto& since : g_idle_since) since = host_now_us();
}

void restart_console(CpuContext* ctx) {
    ctx->r[2] = 0;
    tm_exit_game(ctx);
}

void set_battery_state(BatteryState state) {
    state.remaining_mah = std::min(state.remaining_mah, state.capacity_mah);
    if (!state.present) {
        state.capacity_mah = state.remaining_mah = state.minutes = state.millivolts = 0;
        state.milliamps = state.temperature = 0;
        state.cycles = state.charging_status = 0;
    }
    const auto old_flags = power_flags();
    g_battery = state;
    if (power_flags() != old_flags)
        send_power_event(0);
}

uint32_t battery_percent() {
    if (!g_battery.capacity_mah)
        return 0;
    return static_cast<uint32_t>(100ull * g_battery.remaining_mah / g_battery.capacity_mah);
}

bool battery_charging() {
    return g_permit_charging && g_battery.present && g_battery.online && g_battery.charging &&
           (!g_battery.usb_source || (g_usb_charging && g_battery.usb_capable));
}

void register_sce_power(nid::NidRegistry& reg) {
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerLock", &sceKernelPowerLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerUnlock", &sceKernelPowerUnlock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerTick", &scePowerTick, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemLock", &scePowerVolatileMemLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemTryLock", &scePowerVolatileMemTryLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemUnlock", &scePowerVolatileMemUnlock, true);
    reg.register_by_name("sceSuspendForKernel", "sceKernelPowerLock", &sceKernelPowerLock, true);
    reg.register_by_name("sceSuspendForKernel", "sceKernelPowerUnlock", &sceKernelPowerUnlock, true);
    reg.register_handler("sceSuspendForKernel", 0xB53B2147u, "sceKernelPowerLockForUser", &sceKernelPowerLock, true);
    reg.register_handler("sceSuspendForKernel", 0xC7C928C7u, "sceKernelPowerUnlockForUser", &sceKernelPowerUnlock, true);
    reg.register_by_name("sceSuspendForKernel", "sceKernelPowerTick", &scePowerTick, true);
    reg.register_by_name("sceSuspendForKernel", "sceKernelVolatileMemLock", &scePowerVolatileMemLock, true);
    reg.register_by_name("sceSuspendForKernel", "sceKernelVolatileMemTryLock", &scePowerVolatileMemTryLock, true);
    reg.register_by_name("sceSuspendForKernel", "sceKernelVolatileMemUnlock", &scePowerVolatileMemUnlock, true);
    reg.register_handler("scePower_driver", 0x3300D85Au, "scePowerWaitRequestCompletion",
                         &scePowerWaitRequestCompletion, true);
    reg.register_by_name("scePower", "scePowerSetClockFrequency", &scePowerSetClockFrequency, true);
    // Later SDKs link the same function under other names.
    reg.register_handler("scePower", 0xA4E93389u, "scePowerSetClockFrequency280", &scePowerSetClockFrequency, true);
    reg.register_handler("scePower", 0x545A7F3Cu, "scePowerSetClockFrequency300", &scePowerSetClockFrequency, true);
    reg.register_handler("scePower", 0xEBD177D6u, "scePowerSetClockFrequency350", &scePowerSetClockFrequency, true);
    reg.register_handler("scePower", 0xA85880D0u, "scePowerCheckWlanCoexistenceClock",
                         &scePowerCheckWlanCoexistenceClock, true);
    reg.register_by_name("scePower", "scePowerSetCpuClockFrequency", &scePowerSetCpuClockFrequency, true);
    reg.register_by_name("scePower", "scePowerSetBusClockFrequency", &scePowerSetBusClockFrequency, true);
    reg.register_by_name("scePower", "scePowerGetCpuClockFrequency", &scePowerGetCpuClockFrequency, true);
    reg.register_by_name("scePower", "scePowerGetCpuClockFrequencyInt", &scePowerGetCpuClockFrequencyInt, true);
    reg.register_by_name("scePower", "scePowerGetCpuClockFrequencyFloat", &scePowerGetCpuClockFrequencyFloat, true);
    reg.register_by_name("scePower", "scePowerGetBusClockFrequency", &scePowerGetBusClockFrequency, true);
    reg.register_by_name("scePower", "scePowerGetBusClockFrequencyInt", &scePowerGetBusClockFrequencyInt, true);
    reg.register_by_name("scePower", "scePowerGetBusClockFrequencyFloat", &scePowerGetBusClockFrequencyFloat, true);
    reg.register_by_name("scePower", "scePowerGetBatteryLifePercent", &scePowerGetBatteryLifePercent, true);
    reg.register_by_name("scePower", "scePowerGetBatteryLifeTime", &scePowerGetBatteryLifeTime, true);
    reg.register_by_name("scePower", "scePowerGetBatteryRemainCapacity", &scePowerGetBatteryRemainCapacity, true);
    reg.register_by_name("scePower", "scePowerGetBatteryFullCapacity", &scePowerGetBatteryFullCapacity, true);
    reg.register_by_name("scePower", "scePowerGetBatteryTemp", &scePowerGetBatteryTemp, true);
    reg.register_by_name("scePower", "scePowerGetBatteryVolt", &scePowerGetBatteryVolt, true);
    reg.register_by_name("scePower", "scePowerGetBatteryChargingStatus", &scePowerGetBatteryChargingStatus, true);
    reg.register_by_name("scePower", "scePowerIsPowerOnline", &scePowerIsPowerOnline, true);
    reg.register_by_name("scePower", "scePowerIsBatteryExist", &scePowerIsBatteryExist, true);
    reg.register_by_name("scePower", "scePowerIsBatteryCharging", &scePowerIsBatteryCharging, true);
    reg.register_by_name("scePower", "scePowerIsLowBattery", &scePowerIsLowBattery, true);
    reg.register_by_name("scePower", "scePowerIsSuspendRequired", &scePowerIsSuspendRequired, true);
    reg.register_by_name("scePower", "scePowerTick", &scePowerTick, true);
    reg.register_by_name("scePower", "scePowerRegisterCallback", &scePowerRegisterCallback, true);
    reg.register_by_name("scePower", "scePowerUnregisterCallback", &scePowerUnregisterCallback, true);
    reg.register_by_name("scePower", "scePowerLock", &scePowerLock, true);
    reg.register_by_name("scePower", "scePowerUnlock", &scePowerUnlock, true);
    reg.register_by_name("scePower", "scePowerRequestSuspend", &scePowerRequestSuspend, true);
    reg.register_by_name("scePower", "scePowerIdleTimerEnable", &scePowerIdleTimerEnable, true);
    reg.register_by_name("scePower", "scePowerIdleTimerDisable", &scePowerIdleTimerDisable, true);
    reg.register_by_name("scePower", "scePowerGetIdleTimer", &scePowerGetIdleTimer, true);
    reg.register_by_name("scePower", "scePowerBatteryUpdateInfo", &scePowerBatteryUpdateInfo, true);
    reg.register_by_name("scePower", "scePowerCancelRequest", &scePowerCancelRequest, true);
    reg.register_by_name("scePower", "scePowerGetBacklightMaximum", &scePowerGetBacklightMaximum, true);
    reg.register_by_name("scePower", "scePowerGetBatteryChargeCycle", &scePowerGetBatteryChargeCycle, true);
    reg.register_by_name("scePower", "scePowerGetBatteryElec", &scePowerGetBatteryElec, true);
    reg.register_by_name("scePower", "scePowerGetCallbackMode", &scePowerGetCallbackMode, true);
    reg.register_by_name("scePower", "scePowerGetForceSuspendCapacity", &scePowerGetForceSuspendCapacity, true);
    reg.register_by_name("scePower", "scePowerGetInnerTemp", &scePowerGetInnerTemp, true);
    reg.register_by_name("scePower", "scePowerGetLowBatteryCapacity", &scePowerGetLowBatteryCapacity, true);
    reg.register_by_name("scePower", "scePowerGetPllClockFrequencyFloat", &scePowerGetPllClockFrequencyFloat, true);
    reg.register_by_name("scePower", "scePowerGetPllClockFrequencyInt", &scePowerGetPllClockFrequencyInt, true);
    reg.register_by_name("scePower", "scePowerGetPowerSwMode", &scePowerGetPowerSwMode, true);
    reg.register_by_name("scePower", "scePowerGetResumeCount", &scePowerGetResumeCount, true);
    reg.register_by_name("scePower", "scePowerIsRequest", &scePowerIsRequest, true);
    reg.register_by_name("scePower", "scePowerRequestColdReset", &scePowerRequestColdReset, true);
    reg.register_by_name("scePower", "scePowerRequestStandby", &scePowerRequestStandby, true);
    reg.register_by_name("scePower", "scePowerSetCallbackMode", &scePowerSetCallbackMode, true);
    reg.register_by_name("scePower", "scePowerSetPowerSwMode", &scePowerSetPowerSwMode, true);
    reg.register_by_name("scePower", "scePowerUnregitserCallback", &scePowerUnregisterCallback, true);
    reg.register_by_name("scePower", "scePowerVolatileMemLock", &scePowerVolatileMemLock, true);
    reg.register_by_name("scePower", "scePowerVolatileMemTryLock", &scePowerVolatileMemTryLock, true);
    reg.register_by_name("scePower", "scePowerVolatileMemUnlock", &scePowerVolatileMemUnlock, true);
    reg.register_by_name("scePower", "scePowerWaitRequestCompletion", &scePowerWaitRequestCompletion, true);
    // scePower_driver (53 exact matches wired to real scePower implementation)
    reg.register_by_name("scePower_driver", "scePowerGetResumeCount", &scePowerGetResumeCount, true);
    reg.register_by_name("scePower_driver", "scePowerRegisterCallback", &scePowerRegisterCallback, true);
    reg.register_by_name("scePower_driver", "scePowerIsBatteryExist", &scePowerIsBatteryExist, true);
    reg.register_by_name("scePower_driver", "scePowerIsBatteryCharging", &scePowerIsBatteryCharging, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryLifePercent", &scePowerGetBatteryLifePercent, true);
    reg.register_by_name("scePower_driver", "scePowerVolatileMemLock", &scePowerVolatileMemLock, true);
    reg.register_by_name("scePower_driver", "scePowerBatteryUpdateInfo", &scePowerBatteryUpdateInfo, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryTemp", &scePowerGetBatteryTemp, true);
    reg.register_by_name("scePower_driver", "scePowerRequestStandby", &scePowerRequestStandby, true);
    reg.register_by_name("scePower_driver", "scePowerGetBusClockFrequency", &scePowerGetBusClockFrequency, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryVolt", &scePowerGetBatteryVolt, true);
    reg.register_by_name("scePower_driver", "scePowerSetClockFrequency", &scePowerSetClockFrequency, true);
    reg.register_by_name("scePower_driver", "scePowerIdleTimerEnable", &scePowerIdleTimerEnable, true);
    reg.register_by_name("scePower_driver", "scePowerIsRequest", &scePowerIsRequest, true);
    reg.register_by_name("scePower_driver", "scePowerSetCpuClockFrequency", &scePowerSetCpuClockFrequency, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryElec", &scePowerGetBatteryElec, true);
    reg.register_by_name("scePower_driver", "scePowerIsPowerOnline", &scePowerIsPowerOnline, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryLifeTime", &scePowerGetBatteryLifeTime, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryRemainCapacity", &scePowerGetBatteryRemainCapacity, true);
    reg.register_by_name("scePower_driver", "scePowerIdleTimerDisable", &scePowerIdleTimerDisable, true);
    reg.register_by_name("scePower_driver", "scePowerGetBusClockFrequencyFloat", &scePowerGetBusClockFrequencyFloat, true);
    reg.register_by_name("scePower_driver", "scePowerRequestSuspend", &scePowerRequestSuspend, true);
    reg.register_by_name("scePower_driver", "scePowerGetCpuClockFrequencyFloat", &scePowerGetCpuClockFrequencyFloat, true);
    reg.register_by_name("scePower_driver", "scePowerVolatileMemUnlock", &scePowerVolatileMemUnlock, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryChargingStatus", &scePowerGetBatteryChargingStatus, true);
    reg.register_by_name("scePower_driver", "scePowerSetBusClockFrequency", &scePowerSetBusClockFrequency, true);
    reg.register_by_name("scePower_driver", "scePowerGetLowBatteryCapacity", &scePowerGetLowBatteryCapacity, true);
    reg.register_by_name("scePower_driver", "scePowerGetBusClockFrequencyInt", &scePowerGetBusClockFrequencyInt, true);
    reg.register_by_name("scePower_driver", "scePowerUnlock", &scePowerUnlock, true);
    reg.register_by_name("scePower_driver", "scePowerIsLowBattery", &scePowerIsLowBattery, true);
    reg.register_by_name("scePower_driver", "scePowerLock", &scePowerLock, true);
    reg.register_by_name("scePower_driver", "scePowerCancelRequest", &scePowerCancelRequest, true);
    reg.register_by_name("scePower_driver", "scePowerUnregitserCallback", &scePowerUnregisterCallback, true);
    reg.register_by_name("scePower_driver", "scePowerUnregisterCallback", &scePowerUnregisterCallback, true);
    reg.register_by_name("scePower_driver", "scePowerGetIdleTimer", &scePowerGetIdleTimer, true);
    reg.register_by_name("scePower_driver", "scePowerTick", &scePowerTick, true);
    reg.register_by_name("scePower_driver", "scePowerVolatileMemTryLock", &scePowerVolatileMemTryLock, true);
    reg.register_by_name("scePower_driver", "scePowerGetCpuClockFrequencyInt", &scePowerGetCpuClockFrequencyInt, true);
    reg.register_by_name("scePower_driver", "scePowerGetCpuClockFrequency", &scePowerGetCpuClockFrequency, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryFullCapacity", &scePowerGetBatteryFullCapacity, true);
    reg.register_by_name("scePower_driver", "scePowerGetCallbackMode", &scePowerGetCallbackMode, true);
    reg.register_by_name("scePower_driver", "scePowerGetBacklightMaximum", &scePowerGetBacklightMaximum, true);
    reg.register_by_name("scePower_driver", "scePowerSetCallbackMode", &scePowerSetCallbackMode, true);
    reg.register_by_name("scePower_driver", "scePowerWaitRequestCompletion", &scePowerWaitRequestCompletion, true);
    reg.register_by_name("scePower_driver", "scePowerGetPllClockFrequencyInt", &scePowerGetPllClockFrequencyInt, true);
    reg.register_by_name("scePower_driver", "scePowerSetPowerSwMode", &scePowerSetPowerSwMode, true);
    reg.register_by_name("scePower_driver", "scePowerGetBatteryChargeCycle", &scePowerGetBatteryChargeCycle, true);
    reg.register_by_name("scePower_driver", "scePowerIsSuspendRequired", &scePowerIsSuspendRequired, true);
    reg.register_by_name("scePower_driver", "scePowerRequestColdReset", &scePowerRequestColdReset, true);
    reg.register_by_name("scePower_driver", "scePowerGetForceSuspendCapacity", &scePowerGetForceSuspendCapacity, true);
    reg.register_by_name("scePower_driver", "scePowerGetPllClockFrequencyFloat", &scePowerGetPllClockFrequencyFloat, true);
    reg.register_by_name("scePower_driver", "scePowerGetInnerTemp", &scePowerGetInnerTemp, true);
    reg.register_by_name("scePower_driver", "scePowerGetPowerSwMode", &scePowerGetPowerSwMode, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("scePower_driver", 0x37DB24B5u, "scePowerGetBacklightMaximum",
                         &scePowerGetBacklightMaximum, true);
    reg.register_handler("scePower_driver", 0x4084E678u, "scePowerGetBacklightMaximum",
                         &scePowerGetBacklightMaximum, true);
    reg.register_handler("scePower_driver", 0x57F6311Du, "scePowerGetBacklightMaximum",
                         &scePowerGetBacklightMaximum, true);
    reg.register_handler("scePower_driver", 0x78B3BB42u, "scePowerGetBatteryChargeCycle",
                         &scePowerGetBatteryChargeCycle, true);
    reg.register_handler("scePower_driver", 0x9327F8BAu, "scePowerGetBatteryChargeCycle",
                         &scePowerGetBatteryChargeCycle, true);
    reg.register_handler("scePower_driver", 0xA73D777Du, "scePowerGetBatteryChargeCycle",
                         &scePowerGetBatteryChargeCycle, true);
    reg.register_handler("scePower_driver", 0x481F5556u, "scePowerGetBatteryChargingStatus",
                         &scePowerGetBatteryChargingStatus, true);
    reg.register_handler("scePower_driver", 0x5D9E954Fu, "scePowerGetBatteryChargingStatus",
                         &scePowerGetBatteryChargingStatus, true);
    reg.register_handler("scePower_driver", 0xD2B3ACADu, "scePowerGetBatteryChargingStatus",
                         &scePowerGetBatteryChargingStatus, true);
    reg.register_handler("scePower_driver", 0x7658EE77u, "scePowerGetBatteryElec",
                         &scePowerGetBatteryElec, true);
    reg.register_handler("scePower_driver", 0xC3EC1F7Du, "scePowerGetBatteryElec",
                         &scePowerGetBatteryElec, true);
    reg.register_handler("scePower_driver", 0xDC73B503u, "scePowerGetBatteryElec",
                         &scePowerGetBatteryElec, true);
    reg.register_handler("scePower_driver", 0x266A2BFCu, "scePowerGetBatteryFullCapacity",
                         &scePowerGetBatteryFullCapacity, true);
    reg.register_handler("scePower_driver", 0x6E7E0056u, "scePowerGetBatteryFullCapacity",
                         &scePowerGetBatteryFullCapacity, true);
    reg.register_handler("scePower_driver", 0x9E29D658u, "scePowerGetBatteryFullCapacity",
                         &scePowerGetBatteryFullCapacity, true);
    reg.register_handler("scePower_driver", 0x2CBFA597u, "scePowerGetBatteryLifePercent",
                         &scePowerGetBatteryLifePercent, true);
    reg.register_handler("scePower_driver", 0x9D6E86BCu, "scePowerGetBatteryLifePercent",
                         &scePowerGetBatteryLifePercent, true);
    reg.register_handler("scePower_driver", 0xE5F8596Eu, "scePowerGetBatteryLifePercent",
                         &scePowerGetBatteryLifePercent, true);
    reg.register_handler("scePower_driver", 0xB3C30947u, "scePowerGetBatteryLifeTime",
                         &scePowerGetBatteryLifeTime, true);
    reg.register_handler("scePower_driver", 0xBAE3FAFEu, "scePowerGetBatteryLifeTime",
                         &scePowerGetBatteryLifeTime, true);
    reg.register_handler("scePower_driver", 0xC8749D1Au, "scePowerGetBatteryLifeTime",
                         &scePowerGetBatteryLifeTime, true);
    reg.register_handler("scePower_driver", 0x08EC482Cu, "scePowerGetBatteryRemainCapacity",
                         &scePowerGetBatteryRemainCapacity, true);
    reg.register_handler("scePower_driver", 0xB6782EAEu, "scePowerGetBatteryRemainCapacity",
                         &scePowerGetBatteryRemainCapacity, true);
    reg.register_handler("scePower_driver", 0xEE26AD30u, "scePowerGetBatteryRemainCapacity",
                         &scePowerGetBatteryRemainCapacity, true);
    reg.register_handler("scePower_driver", 0x29D27698u, "scePowerGetBatteryTemp",
                         &scePowerGetBatteryTemp, true);
    reg.register_handler("scePower_driver", 0xC8324682u, "scePowerGetBatteryTemp",
                         &scePowerGetBatteryTemp, true);
    reg.register_handler("scePower_driver", 0xE66978D7u, "scePowerGetBatteryTemp",
                         &scePowerGetBatteryTemp, true);
    reg.register_handler("scePower_driver", 0x3C7B0B84u, "scePowerGetBatteryVolt",
                         &scePowerGetBatteryVolt, true);
    reg.register_handler("scePower_driver", 0x4A1118E1u, "scePowerGetBatteryVolt",
                         &scePowerGetBatteryVolt, true);
    reg.register_handler("scePower_driver", 0x8BF3F16Cu, "scePowerGetBatteryVolt",
                         &scePowerGetBatteryVolt, true);
    reg.register_handler("scePower_driver", 0x279FD567u, "scePowerGetBusClockFrequencyFloat",
                         &scePowerGetBusClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0xCC998F67u, "scePowerGetBusClockFrequencyFloat",
                         &scePowerGetBusClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0xF70847A4u, "scePowerGetBusClockFrequencyFloat",
                         &scePowerGetBusClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0x5DCA9C95u, "scePowerGetBusClockFrequencyInt",
                         &scePowerGetBusClockFrequencyInt, true);
    reg.register_handler("scePower_driver", 0x9F53A71Fu, "scePowerGetBusClockFrequencyInt",
                         &scePowerGetBusClockFrequencyInt, true);
    reg.register_handler("scePower_driver", 0xBF5BA7FCu, "scePowerGetBusClockFrequencyInt",
                         &scePowerGetBusClockFrequencyInt, true);
    reg.register_handler("scePower_driver", 0x75E2A155u, "scePowerGetCallbackMode",
                         &scePowerGetCallbackMode, true);
    reg.register_handler("scePower_driver", 0x86A42EB0u, "scePowerGetCallbackMode",
                         &scePowerGetCallbackMode, true);
    reg.register_handler("scePower_driver", 0x89CE8C73u, "scePowerGetCallbackMode",
                         &scePowerGetCallbackMode, true);
    reg.register_handler("scePower_driver", 0x4CAE06EFu, "scePowerGetCpuClockFrequencyFloat",
                         &scePowerGetCpuClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0xAA3E3459u, "scePowerGetCpuClockFrequencyFloat",
                         &scePowerGetCpuClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0xB7C54B9Au, "scePowerGetCpuClockFrequencyFloat",
                         &scePowerGetCpuClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0x9E77DDBAu, "scePowerGetForceSuspendCapacity",
                         &scePowerGetForceSuspendCapacity, true);
    reg.register_handler("scePower_driver", 0xB0448543u, "scePowerGetForceSuspendCapacity",
                         &scePowerGetForceSuspendCapacity, true);
    reg.register_handler("scePower_driver", 0xBE3AEA7Fu, "scePowerGetForceSuspendCapacity",
                         &scePowerGetForceSuspendCapacity, true);
    reg.register_handler("scePower_driver", 0x3C0B1828u, "scePowerGetIdleTimer",
                         &scePowerGetIdleTimer, true);
    reg.register_handler("scePower_driver", 0x775EBCF8u, "scePowerGetIdleTimer",
                         &scePowerGetIdleTimer, true);
    reg.register_handler("scePower_driver", 0xB361215Au, "scePowerGetIdleTimer",
                         &scePowerGetIdleTimer, true);
    reg.register_handler("scePower_driver", 0x4AA479BEu, "scePowerGetInnerTemp",
                         &scePowerGetInnerTemp, true);
    reg.register_handler("scePower_driver", 0x552DA46Du, "scePowerGetInnerTemp",
                         &scePowerGetInnerTemp, true);
    reg.register_handler("scePower_driver", 0xD53D1FB6u, "scePowerGetInnerTemp",
                         &scePowerGetInnerTemp, true);
    reg.register_handler("scePower_driver", 0x00B50FFAu, "scePowerGetLowBatteryCapacity",
                         &scePowerGetLowBatteryCapacity, true);
    reg.register_handler("scePower_driver", 0x55D75FF5u, "scePowerGetLowBatteryCapacity",
                         &scePowerGetLowBatteryCapacity, true);
    reg.register_handler("scePower_driver", 0x8BDEC501u, "scePowerGetLowBatteryCapacity",
                         &scePowerGetLowBatteryCapacity, true);
    reg.register_handler("scePower_driver", 0x666E6BE3u, "scePowerGetPllClockFrequencyFloat",
                         &scePowerGetPllClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0x735DFD94u, "scePowerGetPllClockFrequencyFloat",
                         &scePowerGetPllClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0xDA5445B6u, "scePowerGetPllClockFrequencyFloat",
                         &scePowerGetPllClockFrequencyFloat, true);
    reg.register_handler("scePower_driver", 0xBA93F79Bu, "scePowerGetPllClockFrequencyInt",
                         &scePowerGetPllClockFrequencyInt, true);
    reg.register_handler("scePower_driver", 0xDCC6E49Bu, "scePowerGetPllClockFrequencyInt",
                         &scePowerGetPllClockFrequencyInt, true);
    reg.register_handler("scePower_driver", 0xEF866AF8u, "scePowerGetPllClockFrequencyInt",
                         &scePowerGetPllClockFrequencyInt, true);
    reg.register_handler("scePower_driver", 0x92030113u, "scePowerGetPowerSwMode",
                         &scePowerGetPowerSwMode, true);
    reg.register_handler("scePower_driver", 0xF39FA6C9u, "scePowerGetPowerSwMode",
                         &scePowerGetPowerSwMode, true);
    reg.register_handler("scePower_driver", 0xF8C90C8Bu, "scePowerGetPowerSwMode",
                         &scePowerGetPowerSwMode, true);
    reg.register_handler("scePower_driver", 0x21361196u, "scePowerIdleTimerDisable",
                         &scePowerIdleTimerDisable, true);
    reg.register_handler("scePower_driver", 0x3646A163u, "scePowerIdleTimerDisable",
                         &scePowerIdleTimerDisable, true);
    reg.register_handler("scePower_driver", 0x6751719Cu, "scePowerIdleTimerDisable",
                         &scePowerIdleTimerDisable, true);
    reg.register_handler("scePower_driver", 0x25C15BDDu, "scePowerIdleTimerEnable",
                         &scePowerIdleTimerEnable, true);
    reg.register_handler("scePower_driver", 0x69513373u, "scePowerIdleTimerEnable",
                         &scePowerIdleTimerEnable, true);
    reg.register_handler("scePower_driver", 0x8D6399ABu, "scePowerIdleTimerEnable",
                         &scePowerIdleTimerEnable, true);
    reg.register_handler("scePower_driver", 0x27B07A6Bu, "scePowerIsBatteryCharging",
                         &scePowerIsBatteryCharging, true);
    reg.register_handler("scePower_driver", 0x5202A826u, "scePowerIsBatteryCharging",
                         &scePowerIsBatteryCharging, true);
    reg.register_handler("scePower_driver", 0xAB842949u, "scePowerIsBatteryCharging",
                         &scePowerIsBatteryCharging, true);
    reg.register_handler("scePower_driver", 0x81DCA5A5u, "scePowerIsBatteryExist",
                         &scePowerIsBatteryExist, true);
    reg.register_handler("scePower_driver", 0xAAD174A8u, "scePowerIsBatteryExist",
                         &scePowerIsBatteryExist, true);
    reg.register_handler("scePower_driver", 0xBC8823E8u, "scePowerIsBatteryExist",
                         &scePowerIsBatteryExist, true);
    reg.register_handler("scePower_driver", 0x279492B3u, "scePowerIsLowBattery",
                         &scePowerIsLowBattery, true);
    reg.register_handler("scePower_driver", 0xDE18E7C0u, "scePowerIsLowBattery",
                         &scePowerIsLowBattery, true);
    reg.register_handler("scePower_driver", 0xF5E65968u, "scePowerIsLowBattery",
                         &scePowerIsLowBattery, true);
    reg.register_handler("scePower_driver", 0x7F480684u, "scePowerIsPowerOnline",
                         &scePowerIsPowerOnline, true);
    reg.register_handler("scePower_driver", 0xC6508E38u, "scePowerIsPowerOnline",
                         &scePowerIsPowerOnline, true);
    reg.register_handler("scePower_driver", 0xF8C9FAF5u, "scePowerIsPowerOnline",
                         &scePowerIsPowerOnline, true);
    reg.register_handler("scePower_driver", 0x48CF237Cu, "scePowerIsSuspendRequired",
                         &scePowerIsSuspendRequired, true);
    reg.register_handler("scePower_driver", 0x9E09D19Bu, "scePowerIsSuspendRequired",
                         &scePowerIsSuspendRequired, true);
    reg.register_handler("scePower_driver", 0xF36E1F37u, "scePowerIsSuspendRequired",
                         &scePowerIsSuspendRequired, true);
    reg.register_handler("scePower_driver", 0xBEA1E507u, "scePowerSetBusClockFrequency",
                         &scePowerSetBusClockFrequency, true);
    reg.register_handler("scePower_driver", 0xC5371DADu, "scePowerSetBusClockFrequency",
                         &scePowerSetBusClockFrequency, true);
    reg.register_handler("scePower_driver", 0xFE5950D2u, "scePowerSetBusClockFrequency",
                         &scePowerSetBusClockFrequency, true);
    reg.register_handler("scePower_driver", 0x224153D1u, "scePowerSetCallbackMode",
                         &scePowerSetCallbackMode, true);
    reg.register_handler("scePower_driver", 0xDB086E2Bu, "scePowerSetCallbackMode",
                         &scePowerSetCallbackMode, true);
    reg.register_handler("scePower_driver", 0xF1D325EBu, "scePowerSetCallbackMode",
                         &scePowerSetCallbackMode, true);
    reg.register_handler("scePower_driver", 0x37DCC2DAu, "scePowerSetCpuClockFrequency",
                         &scePowerSetCpuClockFrequency, true);
    reg.register_handler("scePower_driver", 0x473DE4F3u, "scePowerSetCpuClockFrequency",
                         &scePowerSetCpuClockFrequency, true);
    reg.register_handler("scePower_driver", 0x8BDCB4CBu, "scePowerSetCpuClockFrequency",
                         &scePowerSetCpuClockFrequency, true);
    reg.register_handler("scePower_driver", 0x5D5E3BF3u, "scePowerSetPowerSwMode",
                         &scePowerSetPowerSwMode, true);
    reg.register_handler("scePower_driver", 0x8B7A117Bu, "scePowerSetPowerSwMode",
                         &scePowerSetPowerSwMode, true);
    reg.register_handler("scePower_driver", 0x9E08030Bu, "scePowerSetPowerSwMode",
                         &scePowerSetPowerSwMode, true);
    reg.register_handler("scePower_driver", 0x6C4F9920u, "scePowerTick", &scePowerTick, true);
    reg.register_handler("scePower_driver", 0x938995C8u, "scePowerTick", &scePowerTick, true);
    reg.register_handler("scePower_driver", 0xE59EF335u, "scePowerTick", &scePowerTick, true);
    reg.register_handler("scePower_driver", 0x12FFFD34u, "scePowerVolatileMemLock",
                         &scePowerVolatileMemLock, true);
    reg.register_handler("scePower_driver", 0x503F08C9u, "scePowerVolatileMemLock",
                         &scePowerVolatileMemLock, true);
    reg.register_handler("scePower_driver", 0x6A80F769u, "scePowerVolatileMemLock",
                         &scePowerVolatileMemLock, true);
    reg.register_handler("scePower_driver", 0x37DB9C37u, "scePowerVolatileMemTryLock",
                         &scePowerVolatileMemTryLock, true);
    reg.register_handler("scePower_driver", 0x62FC6634u, "scePowerVolatileMemTryLock",
                         &scePowerVolatileMemTryLock, true);
    reg.register_handler("scePower_driver", 0x74035D33u, "scePowerVolatileMemTryLock",
                         &scePowerVolatileMemTryLock, true);
    reg.register_handler("scePower_driver", 0x189269CEu, "scePowerVolatileMemUnlock",
                         &scePowerVolatileMemUnlock, true);
    reg.register_handler("scePower_driver", 0x88D4244Du, "scePowerVolatileMemUnlock",
                         &scePowerVolatileMemUnlock, true);
    reg.register_handler("scePower_driver", 0x8E71E273u, "scePowerVolatileMemUnlock",
                         &scePowerVolatileMemUnlock, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("scePower_driver", "scePowerBatteryDisableUsbCharging",
                          &scePowerBatteryDisableUsbCharging,
                          {0x159D7457u, 0x191A3848u, 0x2C5AA94Bu, 0x3642B63Cu, 0x63E53896u,
                           0x69958B65u, 0x7EAA4247u, 0xC2B7CD0Cu, 0xF3A08560u});
    reg.register_variants("scePower_driver", "scePowerBatteryEnableUsbCharging",
                          &scePowerBatteryEnableUsbCharging,
                          {0x0B32107Fu, 0x14F25B1Du, 0x3C9391CCu, 0x72D1B53Au, 0x84680F4Bu,
                           0x854D34FBu, 0xA09FC577u, 0xE11A1999u, 0xF52F66EBu});
    reg.register_variants("scePower_driver", "scePowerBatteryForbidCharging",
                          &scePowerBatteryForbidCharging,
                          {0x10CE273Fu, 0x166922ECu, 0x7F801B31u, 0x9FEFCBF6u, 0xA247240Bu,
                           0xA73C6382u, 0xADC51F12u, 0xDF294946u, 0xEA5B1CDAu, 0xF1A2AD7Au});
    reg.register_variants("scePower_driver", "scePowerBatteryPermitCharging",
                          &scePowerBatteryPermitCharging,
                          {0x131103DDu, 0x537E89B0u, 0x6AA3C36Du, 0x6F81E302u, 0xC5D44BFDu,
                           0xCA1B6E91u, 0xDD3D4DACu, 0xE1E33BE9u, 0xE75602F2u, 0xEF751B4Au});
    reg.register_variants("scePower_driver", "scePowerGetBatteryChargingStatus",
                          &scePowerGetBatteryChargingStatus,
                          {0x2DA84F14u, 0x56040BF5u, 0x6ECBC5FFu, 0x8045DB6Fu, 0x93B17094u});
    reg.register_variants("scePower_driver", "scePowerGetBatteryFullCapacity",
                          &scePowerGetBatteryFullCapacity,
                          {0x6AF597FCu, 0x7AE2C127u, 0xDC596BD6u, 0xDFDEAE09u, 0xFF6450C3u});
    reg.register_variants("scePower_driver", "scePowerGetBatteryLifePercent",
                          &scePowerGetBatteryLifePercent,
                          {0x501255B6u, 0x9C98446Eu, 0xAC664491u, 0xE2552927u, 0xE8F681DBu});
    reg.register_variants("scePower_driver", "scePowerGetBatteryLifeTime",
                          &scePowerGetBatteryLifeTime,
                          {0x39C5677Eu, 0x9470D652u, 0x9E58B343u, 0xDBCCC13Du, 0xEAB997D5u});
    reg.register_variants("scePower_driver", "scePowerGetBatteryRemainCapacity",
                          &scePowerGetBatteryRemainCapacity,
                          {0x0384FCBCu, 0x1FBCF6E7u, 0x7B765CB1u, 0xE51256C7u, 0xF3B7966Au});
    reg.register_variants("scePower_driver", "scePowerGetBatteryTemp", &scePowerGetBatteryTemp,
                          {0x29D73076u, 0x4685386Bu, 0x6BD1323Au, 0xA6A56861u, 0xFD607FCAu});
    reg.register_variants("scePower_driver", "scePowerGetBatteryVolt", &scePowerGetBatteryVolt,
                          {0x122EDE17u, 0x2E91F188u, 0x6D72E83Eu, 0x6EF40205u, 0xF393BD85u});
    reg.register_variants("scePower_driver", "scePowerGetBusClockFrequencyFloat",
                          &scePowerGetBusClockFrequencyFloat,
                          {0x073462C1u, 0x2AA395A0u, 0x3A821D92u, 0x80EC83ADu, 0xACE3DA65u});
    reg.register_variants("scePower_driver", "scePowerGetBusClockFrequencyInt",
                          &scePowerGetBusClockFrequencyInt,
                          {0x1688935Cu, 0x2A12371Bu, 0x78834264u, 0x94C3991Eu, 0xD54FEC9Eu});
    reg.register_variants("scePower_driver", "scePowerGetCpuClockFrequencyFloat",
                          &scePowerGetCpuClockFrequencyFloat,
                          {0x026C506Cu, 0x17CB450Bu, 0x717662CEu, 0x7BC03040u, 0xAE51C2CEu});
    reg.register_variants("scePower_driver", "scePowerGetGeEdramRefreshMode",
                          &scePowerGetGeEdramRefreshMode,
                          {0x50073719u, 0x8B27BCE9u, 0x99C60EB9u, 0xA4ABE2C5u, 0xA73B9EC5u,
                           0xA7854EB5u, 0xADC9200Cu, 0xC23AC778u, 0xC520F5DCu, 0xD37699CEu});
    reg.register_variants("scePower_driver", "scePowerGetIdleTimer", &scePowerGetIdleTimer,
                          {0x152C1C97u, 0xA587FEC1u, 0xCA3F6145u, 0xDD702664u, 0xE2E766C2u});
    reg.register_variants("scePower_driver", "scePowerGetResumeCount", &scePowerGetResumeCount,
                          {0x0633D9DCu, 0x11715D2Au, 0x5B8EBCD9u, 0x656512A9u, 0x81768A60u,
                           0x9ED86510u, 0xA63FA26Du, 0xBAF044D8u});
    reg.register_variants("scePower_driver", "scePowerGetUsbChargingCapable",
                          &scePowerGetUsbChargingCapable,
                          {0x284A0F59u, 0x3234844Au, 0x3BB8B460u, 0x59802E62u, 0x680860E3u,
                           0x8C306FBCu, 0x8D5046AFu, 0x95204444u, 0xE6552A65u});
    reg.register_variants("scePower_driver", "scePowerIdleTimerDisable", &scePowerIdleTimerDisable,
                          {0x0DFC24A9u, 0x30A2475Bu, 0x9E5115BAu, 0xA7DBAEB6u, 0xB9DABCC1u});
    reg.register_variants("scePower_driver", "scePowerIdleTimerEnable", &scePowerIdleTimerEnable,
                          {0x5E5CA9CAu, 0xA100053Du, 0xCF7E405Au, 0xD58A119Au, 0xE660E488u});
    reg.register_variants("scePower_driver", "scePowerIsBatteryCharging",
                          &scePowerIsBatteryCharging,
                          {0x0AFD8E3Au, 0x0C4922CFu, 0x3C5E45D8u, 0x9E3BE55Cu, 0xD61C63BDu});
    reg.register_variants("scePower_driver", "scePowerIsBatteryExist", &scePowerIsBatteryExist,
                          {0x1A4EC14Du, 0x54A35829u, 0x9FC87DE9u, 0xF0C2427Du, 0xFBFD57EBu});
    reg.register_variants("scePower_driver", "scePowerIsLowBattery", &scePowerIsLowBattery,
                          {0x0D4E4569u, 0x2400D1FEu, 0x30D2EE6Du, 0x45BB59FEu, 0xE7A7ACE1u});
    reg.register_variants("scePower_driver", "scePowerIsPowerOnline", &scePowerIsPowerOnline,
                          {0x86795186u, 0xAC3E6CCFu, 0xC6D21BB6u, 0xD59CD29Du, 0xF06C32FCu});
    reg.register_variants("scePower_driver", "scePowerIsRequest", &scePowerIsRequest,
                          {0x4D3FA315u, 0x5B459B92u, 0x6B5FD1CEu, 0x9C0C0375u, 0xCB25ECDEu,
                           0xE5C40F85u, 0xF4B0257Du, 0xF55083D8u});
    reg.register_variants("scePower_driver", "scePowerIsSuspendRequired",
                          &scePowerIsSuspendRequired,
                          {0x0146A026u, 0x28764591u, 0x56083981u, 0x78EC8DC9u, 0xA468C844u});
    reg.register_variants("scePower_driver", "scePowerLock", &scePowerLock,
                          {0x20A56D51u, 0x339FE4CFu, 0x534D471Fu, 0x715A56FBu, 0xA4FA407Bu,
                           0xB6CBB82Bu, 0xBF483F05u, 0xBFC88E63u});
    reg.register_variants("scePower_driver", "scePowerRegisterCallback", &scePowerRegisterCallback,
                          {0x19387EF4u, 0x1A41E0EDu, 0x355FABF7u, 0x8BA12BAFu, 0x94BC4918u,
                           0xAF23EFA6u, 0xCA24FA05u, 0xD6E50D7Bu});
    reg.register_variants("scePower_driver", "scePowerRequestStandby", &scePowerRequestStandby,
                          {0x053D6197u, 0x334539BAu, 0x47CDDC1Au, 0x47F4E1A8u, 0x82CD5D7Bu,
                           0x9B1A9C5Fu, 0xD55A517Cu, 0xD90994B9u});
    reg.register_variants("scePower_driver", "scePowerRequestSuspend", &scePowerRequestSuspend,
                          {0x062CFDDCu, 0x0832C709u, 0xA8D09A9Au, 0xC9885394u, 0xCF0F53E5u,
                           0xE1837FC2u, 0xE252DAD5u, 0xED6605C6u});
    reg.register_variants("scePower_driver", "scePowerSetBusClockFrequency",
                          &scePowerSetBusClockFrequency,
                          {0x00646020u, 0x0EE576B9u, 0x9FE11E62u, 0xAF70529Au, 0xFFFD6435u});
    reg.register_variants("scePower_driver", "scePowerSetCpuClockFrequency",
                          &scePowerSetCpuClockFrequency,
                          {0x24085F5Cu, 0x4219F46Eu, 0xACE5B0F3u, 0xBD02C252u, 0xD8F765CEu});
    reg.register_variants("scePower_driver", "scePowerSetGeEdramRefreshMode",
                          &scePowerSetGeEdramRefreshMode,
                          {0x00C45EEFu, 0x08354E58u, 0x0977E494u, 0x0A9449CAu, 0x0BEC2080u,
                           0x100A77A1u, 0x24D85686u, 0x8337817Eu, 0xE0B7A95Du, 0xE789E979u});
    reg.register_variants("scePower_driver", "scePowerTick", &scePowerTick,
                          {0x9C40E184u, 0xA40EC0F7u, 0xB9F4D185u, 0xE3D0F738u, 0xFC61028Cu});
    reg.register_variants("scePower_driver", "scePowerUnlock", &scePowerUnlock,
                          {0x0AF80B18u, 0x3F976B98u, 0x4274C154u, 0x6A985D34u, 0x89435864u,
                           0x9816FD74u, 0xD80E403Bu, 0xF3765475u});
    reg.register_variants("scePower_driver", "scePowerUnregisterCallback",
                          &scePowerUnregisterCallback,
                          {0x3D635CACu, 0x4289FA47u, 0x5EE66C30u, 0x809F7127u, 0x8C896E9Cu,
                           0xCE5D389Bu, 0xDBBC8820u, 0xE51B6170u});
    reg.register_variants("scePower_driver", "scePowerVolatileMemLock", &scePowerVolatileMemLock,
                          {0x3051F343u, 0x486982EFu, 0x5EBAD646u, 0xCE239543u, 0xE2AFADF3u});
    reg.register_variants("scePower_driver", "scePowerVolatileMemTryLock",
                          &scePowerVolatileMemTryLock,
                          {0x015DEF2Bu, 0x1E4418ABu, 0x41594CBAu, 0x4272CD0Cu, 0x66335AEBu});
    reg.register_variants("scePower_driver", "scePowerVolatileMemUnlock",
                          &scePowerVolatileMemUnlock,
                          {0x268731BEu, 0x3208DD65u, 0x3B969585u, 0x521FF26Au, 0x7CAB0E2Eu});
    reg.register_variants("scePower_driver", "scePowerWaitRequestCompletion",
                          &scePowerWaitRequestCompletion,
                          {0x171B798Eu, 0x20EC212Du, 0x2150BDC8u, 0x261DFCB3u, 0x35ADACC7u,
                           0x39274F61u, 0x7F64910Eu, 0xAE17B5E4u});
}

} // namespace anypsp::prx
