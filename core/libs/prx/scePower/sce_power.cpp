#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

void scePowerSetClockFrequency(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerGetCpuClockFrequency(CpuContext* ctx) { ctx->r[2] = 333; }
void scePowerGetBusClockFrequency(CpuContext* ctx) { ctx->r[2] = 166; }
void scePowerGetBatteryLifePercent(CpuContext* ctx) { ctx->r[2] = 100; }
void scePowerIsPowerOnline(CpuContext* ctx) { ctx->r[2] = 1; }
void scePowerIsBatteryExist(CpuContext* ctx) { ctx->r[2] = 1; }
void scePowerTick(CpuContext* ctx) { ctx->r[2] = 0; }
void scePowerRegisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_power(nid::NidRegistry& reg) {
    reg.register_by_name("scePower", "scePowerSetClockFrequency", &scePowerSetClockFrequency, true);
    reg.register_by_name("scePower", "scePowerGetCpuClockFrequency", &scePowerGetCpuClockFrequency, true);
    reg.register_by_name("scePower", "scePowerGetBusClockFrequency", &scePowerGetBusClockFrequency, true);
    reg.register_by_name("scePower", "scePowerGetBatteryLifePercent", &scePowerGetBatteryLifePercent, true);
    reg.register_by_name("scePower", "scePowerIsPowerOnline", &scePowerIsPowerOnline, true);
    reg.register_by_name("scePower", "scePowerIsBatteryExist", &scePowerIsBatteryExist, true);
    reg.register_by_name("scePower", "scePowerTick", &scePowerTick, true);
    reg.register_by_name("scePower", "scePowerRegisterCallback", &scePowerRegisterCallback, true);
}

} // namespace anypsp::prx
