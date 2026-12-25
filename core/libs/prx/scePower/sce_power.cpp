#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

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
}

} // namespace anypsp::prx
