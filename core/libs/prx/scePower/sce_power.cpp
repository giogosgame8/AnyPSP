#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstring>

namespace anypsp::prx {
namespace {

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
void scePowerGetBatteryLifePercent(CpuContext* ctx) { ctx->r[2] = 100; }
void scePowerGetBatteryLifeTime(CpuContext* ctx) { ctx->r[2] = 300; }
void scePowerGetBatteryRemainCapacity(CpuContext* ctx) { ctx->r[2] = 1200; }
void scePowerGetBatteryFullCapacity(CpuContext* ctx) { ctx->r[2] = 1200; }
void scePowerGetBatteryTemp(CpuContext* ctx) { ctx->r[2] = 28; }
void scePowerGetBatteryVolt(CpuContext* ctx) { ctx->r[2] = 4150; }
void scePowerGetBatteryChargingStatus(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerIsPowerOnline(CpuContext* ctx) { ctx->r[2] = 1; }
void scePowerIsBatteryExist(CpuContext* ctx) { ctx->r[2] = 1; }
void scePowerIsBatteryCharging(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerIsLowBattery(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerIsSuspendRequired(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerTick(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerRegisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerUnregisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerLock(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerUnlock(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerRequestSuspend(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerIdleTimerEnable(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerIdleTimerDisable(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerGetIdleTimer(CpuContext* ctx) { ctx->r[2] = 0; }

int32_t g_callback_mode = 0;
int32_t g_power_sw_mode = 2; // PSP_POWER_SW_MODE_NORMAL
bool g_volatile_locked = false;

void scePowerBatteryUpdateInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerCancelRequest(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerGetBacklightMaximum(CpuContext* ctx) { ctx->r[2] = 4; }
void scePowerGetBatteryChargeCycle(CpuContext* ctx) { ctx->r[2] = 10; }
void scePowerGetBatteryElec(CpuContext* ctx) { ctx->r[2] = 0; }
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
}

} // namespace anypsp::prx
