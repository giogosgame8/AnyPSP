#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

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
void sceUmdCancelWaitDriveStat(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdGetDiscInfo(CpuContext* ctx) {
    // SceUmdDiscInfo: size=8, mediaType=0x10 (PSP_UMD_TYPE_GAME)
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4] + 0, 8u);
        ctx->mem->write_u32(ctx->r[4] + 4, 0x10u);
    }
    ctx->r[2] = 0;
}
void sceUmdGetErrorStat(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdReplacePermit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdReplaceProhibit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUseUMDDetectIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUnuseUMDDetectIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUseUMDInMsUsbWlan(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUnuseUMDInMsUsbWlan(CpuContext* ctx) { ctx->r[2] = 0; }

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
    reg.register_by_name("sceUmdUser", "sceUmdCancelWaitDriveStat", &sceUmdCancelWaitDriveStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdGetDiscInfo", &sceUmdGetDiscInfo, true);
    reg.register_by_name("sceUmdUser", "sceUmdGetErrorStat", &sceUmdGetErrorStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdReplacePermit", &sceUmdReplacePermit, true);
    reg.register_by_name("sceUmdUser", "sceUmdReplaceProhibit", &sceUmdReplaceProhibit, true);
    reg.register_by_name("sceUmdUser", "sceUmdUnuseUMDDetectIntr", &sceUmdUnuseUMDDetectIntr, true);
    reg.register_by_name("sceUmdUser", "sceUmdUnuseUMDInMsUsbWlan", &sceUmdUnuseUMDInMsUsbWlan, true);
    reg.register_by_name("sceUmdUser", "sceUmdUseUMDDetectIntr", &sceUmdUseUMDDetectIntr, true);
    reg.register_by_name("sceUmdUser", "sceUmdUseUMDInMsUsbWlan", &sceUmdUseUMDInMsUsbWlan, true);
}

} // namespace anypsp::prx
