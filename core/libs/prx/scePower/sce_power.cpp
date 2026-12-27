#include "libs/prx/scePower/sce_power.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace anypsp::prx {
namespace {

BatteryState g_battery;
using IdleClock = std::chrono::steady_clock;
auto g_last_tick = IdleClock::now();
bool g_idle_enabled = true;

uint32_t g_cpu_mhz = 333;
uint32_t g_bus_mhz = 166;

void return_float_in_f0(CpuContext* ctx, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    ctx->f[0] = v;
    ctx->r[2] = bits;
}

void scePowerSetClockFrequency(CpuContext* ctx) {
    g_cpu_mhz = ctx->r[5] ? ctx->r[5] : 222u;
    g_bus_mhz = ctx->r[6] ? ctx->r[6] : 111u;
    ctx->r[2] = 0;
}
void scePowerSetCpuClockFrequency(CpuContext* ctx) {
    g_cpu_mhz = ctx->r[4] ? ctx->r[4] : 222u;
    ctx->r[2] = 0;
}
void scePowerSetBusClockFrequency(CpuContext* ctx) {
    g_bus_mhz = ctx->r[4] ? ctx->r[4] : 111u;
    ctx->r[2] = 0;
}
void scePowerGetCpuClockFrequency(CpuContext* ctx) { ctx->r[2] = g_cpu_mhz; }
void scePowerGetCpuClockFrequencyInt(CpuContext* ctx) { ctx->r[2] = g_cpu_mhz; }
void scePowerGetCpuClockFrequencyFloat(CpuContext* ctx) {
    return_float_in_f0(ctx, static_cast<float>(g_cpu_mhz));
}
void scePowerGetBusClockFrequency(CpuContext* ctx) { ctx->r[2] = g_bus_mhz; }
void scePowerGetBusClockFrequencyInt(CpuContext* ctx) { ctx->r[2] = g_bus_mhz; }
void scePowerGetBusClockFrequencyFloat(CpuContext* ctx) {
    return_float_in_f0(ctx, static_cast<float>(g_bus_mhz));
}
void scePowerGetBatteryLifePercent(CpuContext* ctx) {
    ctx->r[2] = battery_percent();
}
void scePowerGetBatteryLifeTime(CpuContext* ctx) {
    ctx->r[2] = g_battery.minutes;
}
void scePowerGetBatteryRemainCapacity(CpuContext* ctx) {
    ctx->r[2] = g_battery.remaining_mah;
}
void scePowerGetBatteryFullCapacity(CpuContext* ctx) {
    ctx->r[2] = g_battery.capacity_mah;
}
void scePowerGetBatteryTemp(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_battery.temperature);
}
void scePowerGetBatteryVolt(CpuContext* ctx) {
    ctx->r[2] = g_battery.millivolts;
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
void scePowerTick(CpuContext* ctx) {
    reset_power_idle_timer();
    ctx->r[2] = 0;
}
void scePowerRegisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerUnregisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerLock(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerUnlock(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerRequestSuspend(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerIdleTimerEnable(CpuContext* ctx) {
    if (!g_idle_enabled)
        g_last_tick = IdleClock::now();
    g_idle_enabled = true;
    ctx->r[2] = 0;
}
void scePowerIdleTimerDisable(CpuContext* ctx) {
    g_idle_enabled = false;
    ctx->r[2] = 0;
}
void scePowerGetIdleTimer(CpuContext* ctx) {
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::seconds>(IdleClock::now() - g_last_tick);
    ctx->r[2] = g_idle_enabled ? static_cast<uint32_t>(elapsed.count()) : 0;
}

int32_t g_callback_mode = 0;
int32_t g_power_sw_mode = 2; // PSP_POWER_SW_MODE_NORMAL
bool g_volatile_locked = false;

void scePowerBatteryUpdateInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerCancelRequest(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerGetBacklightMaximum(CpuContext* ctx) { ctx->r[2] = 4; }
void scePowerGetBatteryChargeCycle(CpuContext* ctx) {
    ctx->r[2] = g_battery.cycles;
}
void scePowerGetBatteryElec(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_battery.milliamps);
}
void scePowerGetCallbackMode(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_callback_mode); }
void scePowerSetCallbackMode(CpuContext* ctx) {
    g_callback_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void scePowerGetForceSuspendCapacity(CpuContext* ctx) { ctx->r[2] = 5; }
void scePowerGetInnerTemp(CpuContext* ctx) { ctx->r[2] = 28; }
void scePowerGetLowBatteryCapacity(CpuContext* ctx) { ctx->r[2] = 12; }
void scePowerGetPllClockFrequencyInt(CpuContext* ctx) { ctx->r[2] = g_cpu_mhz; }
void scePowerGetPllClockFrequencyFloat(CpuContext* ctx) {
    return_float_in_f0(ctx, static_cast<float>(g_cpu_mhz));
}
void scePowerGetPowerSwMode(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_power_sw_mode); }
void scePowerSetPowerSwMode(CpuContext* ctx) {
    g_power_sw_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void scePowerGetResumeCount(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerIsRequest(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerRequestColdReset(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerRequestStandby(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerWaitRequestCompletion(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerVolatileMemLock(CpuContext* ctx) {
    g_volatile_locked = true;
    if (ctx->mem) {
        if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0x08400000u);
        if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0x00400000u); // 4 MB volatile RAM
    }
    ctx->r[2] = 0;
}
void scePowerVolatileMemTryLock(CpuContext* ctx) {
    if (g_volatile_locked) {
        ctx->r[2] = 0x802B0200u; // already locked
        return;
    }
    scePowerVolatileMemLock(ctx);
}
void scePowerVolatileMemUnlock(CpuContext* ctx) {
    g_volatile_locked = false;
    ctx->r[2] = 0;
}

} // namespace

void reset_power_idle_timer() {
    g_last_tick = IdleClock::now();
}

void set_battery_state(BatteryState state) {
    state.remaining_mah = std::min(state.remaining_mah, state.capacity_mah);
    if (!state.present) {
        state.capacity_mah = state.remaining_mah = state.minutes = state.millivolts = 0;
        state.milliamps = state.temperature = 0;
        state.cycles = state.charging_status = 0;
    }
    g_battery = state;
}

uint32_t battery_percent() {
    if (!g_battery.capacity_mah)
        return 0;
    return static_cast<uint32_t>(100ull * g_battery.remaining_mah / g_battery.capacity_mah);
}

bool battery_charging() {
    return g_battery.present && g_battery.online && g_battery.charging;
}

void register_sce_power(nid::NidRegistry& reg) {
    reg.register_by_name("scePower", "scePowerSetClockFrequency", &scePowerSetClockFrequency, true);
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
}

} // namespace anypsp::prx
