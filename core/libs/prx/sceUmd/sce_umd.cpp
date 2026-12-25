#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

constexpr uint32_t PSP_UMD_PRESENT = 0x02u;
constexpr uint32_t PSP_UMD_READABLE = 0x20u;
constexpr uint32_t PSP_UMD_READY = 0x10u;

bool g_umd_activated = false;

void sceUmdCheckMedium(CpuContext* ctx) { ctx->r[2] = 1; }
void sceUmdActivate(CpuContext* ctx) { g_umd_activated = true; ctx->r[2] = 0; }
void sceUmdDeactivate(CpuContext* ctx) { g_umd_activated = false; ctx->r[2] = 0; }
void sceUmdWaitDriveStat(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdWaitDriveStatCB(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdWaitDriveStatWithTimer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdGetDriveStat(CpuContext* ctx) {
    ctx->r[2] = PSP_UMD_PRESENT | (g_umd_activated ? (PSP_UMD_READY | PSP_UMD_READABLE) : 0u);
}
void sceUmdRegisterUMDCallBack(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUnRegisterUMDCallBack(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_umd(nid::NidRegistry& reg) {
    reg.register_by_name("sceUmdUser", "sceUmdCheckMedium", &sceUmdCheckMedium, true);
    reg.register_by_name("sceUmdUser", "sceUmdActivate", &sceUmdActivate, true);
    reg.register_by_name("sceUmdUser", "sceUmdDeactivate", &sceUmdDeactivate, true);
    reg.register_by_name("sceUmdUser", "sceUmdWaitDriveStat", &sceUmdWaitDriveStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdWaitDriveStatCB", &sceUmdWaitDriveStatCB, true);
    reg.register_by_name("sceUmdUser", "sceUmdWaitDriveStatWithTimer", &sceUmdWaitDriveStatWithTimer, true);
    reg.register_by_name("sceUmdUser", "sceUmdGetDriveStat", &sceUmdGetDriveStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdRegisterUMDCallBack", &sceUmdRegisterUMDCallBack, true);
    reg.register_by_name("sceUmdUser", "sceUmdUnRegisterUMDCallBack", &sceUmdUnRegisterUMDCallBack, true);
}

} // namespace anypsp::prx
