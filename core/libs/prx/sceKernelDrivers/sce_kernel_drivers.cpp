#include "libs/nid/sha1.hpp"
#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

namespace anypsp::prx {
namespace {

// Clean-room kernel & driver PRX HLE handlers.
// Provides safe non-privileged return semantics for kernel/driver imports
// encountered in system utilities, plugins, and VSH-style homebrew.
void kd_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void kd_id(CpuContext* ctx) { ctx->r[2] = 1; }
void kd_model(CpuContext* ctx) { ctx->r[2] = 1; } // PSP-2000, as kuKernelGetModel says

// sceChkregGetPsCode(ScePsCode*): which console this is. Members and values as in uOFW's chkreg.h
// and openpsid_kernel.h: a PSP-2000 sold in Europe. The factory is not documented, so none is named.
void kd_ps_code(CpuContext* ctx) {
    constexpr uint16_t kCompany = 1, kEurope = 5, kBoardOfPsp2000 = 3, kFactory = 0;
    const uint32_t out = ctx->r[4];
    ctx->mem->write_u16(out, kCompany);
    ctx->mem->write_u16(out + 2u, kEurope);
    ctx->mem->write_u16(out + 4u, kBoardOfPsp2000);
    ctx->mem->write_u16(out + 6u, kFactory);
    ctx->r[2] = 0;
}
void kd_series(CpuContext* ctx) { ctx->r[2] = 2; } // sceChkregGetPspModel: the PSP-2000 series
void kd_ps_flags(CpuContext* ctx) { ctx->r[2] = 0x800001FEu; } // only consoles for development have them

// sceChkregCheckRegion(kind of disc, region): whether discs of a region run on this console.
// Games run everywhere, films and music only in their own region.
void kd_check_region(CpuContext* ctx) {
    constexpr uint32_t kGame = 0x00, kEurope = 2;
    ctx->r[2] = ctx->r[4] == kGame || ctx->r[5] == kEurope ? 1u : 0u;
}
void kd_vram_addr(CpuContext* ctx) { ctx->r[2] = 0x04000000u; }
void kd_vram_size(CpuContext* ctx) { ctx->r[2] = 0x00200000u; }

} // namespace

void register_sce_kernel_drivers(nid::NidRegistry& reg) {
    // ExceptionManagerForKernel (1 APIs)
    reg.register_by_name("ExceptionManagerForKernel", "sceKernelRegisterDefaultExceptionHandler", &kd_ok, true);
    // InitForKernel (3 APIs)
    reg.register_by_name("InitForKernel", "sceKernelApplicationType", &kd_ok, true);
    reg.register_by_name("InitForKernel", "sceKernelBootFrom", &kd_ok, true);
    reg.register_by_name("InitForKernel", "sceKernelGetChunk", &kd_ok, true);
    // InterruptManagerForKernel (23 APIs): shares the Kernel_Library /
    // InterruptManager handlers so every library alias sees the same state.
    reg_interrupt_kernel_aliases(reg);
    // IoFileMgrForKernel (32 APIs): 25 exports share the real IoFileMgrForUser
    // handlers/VFS; 7 kernel-only exports remain documented safe stubs.
    reg_io_kernel_aliases(reg);
    // LoadExecForKernel (5 APIs)
    reg.register_by_name("LoadExecForKernel", "sceKernelExitGame", &tm_exit_game, true);
    reg.register_by_name("LoadExecForKernel", "sceKernelExitVSHKernel", &kd_ok, true);
    reg.register_by_name("LoadExecForKernel", "sceKernelExitVSHVSH", &kd_ok, true);
    reg.register_by_name("LoadExecForKernel", "sceKernelLoadExecVSHMs2", &kd_ok, true);
    reg.register_by_name("LoadExecForKernel", "sceKernelRegisterExitCallback", &tm_register_exit_callback, true);
    // ModuleMgrForKernel: the others are in module_manager.cpp
    reg.register_by_name("ModuleMgrForKernel", "sceKernelLoadModuleForLoadExecVSHDisc", &load_module_stand_in, true);
    // StdioForKernel (8 APIs)
    reg.register_by_name("StdioForKernel", "fdprintf", &kd_ok, true);
    reg.register_by_name("StdioForKernel", "printf", &kd_ok, true);
    reg.register_by_name("StdioForKernel", "puts", &kd_ok, true);
    reg.register_by_name("StdioForKernel", "sceKernelStderr", &kd_ok, true);
    reg.register_by_name("StdioForKernel", "sceKernelStderrReopen", &kd_ok, true);
    reg.register_by_name("StdioForKernel", "sceKernelStdin", &kd_ok, true);
    reg.register_by_name("StdioForKernel", "sceKernelStdout", &kd_ok, true);
    reg.register_by_name("StdioForKernel", "sceKernelStdoutReopen", &kd_ok, true);
    // SysMemForKernel (12 APIs)
    reg.register_by_name("SysMemForKernel", "sceKernelAllocHeapMemory", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelAllocHeapMemoryWithOption", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelCreateHeap", &kd_id, true);
    reg.register_by_name("SysMemForKernel", "sceKernelDeleteHeap", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelDevkitVersion", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelFreeHeapMemory", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelFreePartitionMemory", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelGetModel", &kd_model, true);
    reg.register_by_name("SysMemForKernel", "sceKernelGetUidmanCB", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelPartitionMaxFreeMemSize", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelPartitionTotalFreeMemSize", &kd_ok, true);
    reg.register_by_name("SysMemForKernel", "sceKernelSetParamSfo", &kd_ok, true);
    // ThreadManForKernel (68 APIs): 65 exports share the ThreadManForUser handlers
    // and state; 2 kernel-only exports remain safe stubs.
    reg_threadman_kernel_aliases(reg);
    reg.register_by_name("ThreadManForKernel", "sceKernelExtendKernelStack", &kd_ok, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetUserLevel", &sceKernelGetUserLevel, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelIsUserModeThread", &kd_ok, true);
    // UtilsForKernel (18 APIs)
    reg.register_by_name("UtilsForKernel", "sceKernelDcacheInvalidateRange", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelDcacheWritebackAll", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelDcacheWritebackInvalidateAll", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelDcacheWritebackInvalidateRange", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelDcacheWritebackRange", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelDeflateDecompress", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelGzipDecompress", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelIcacheInvalidateAll", &sceKernelIcacheInvalidateAll, true);
    reg.register_by_name("UtilsForKernel", "sceKernelIcacheInvalidateRange", &sceKernelIcacheInvalidateRange, true);
    reg.register_by_name("UtilsForKernel", "sceKernelLibcClock", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelLibcTime", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelUtilsMd5BlockInit", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelUtilsMd5BlockResult", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelUtilsMd5BlockUpdate", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelUtilsMd5Digest", &kd_ok, true);
    reg.register_by_name("UtilsForKernel", "sceKernelUtilsSha1Digest", &kd_ok, true);
    // sceAmctrl_driver (7 APIs)
    reg.register_by_name("sceAmctrl_driver", "sceDrmBBCipherFinal", &kd_ok, true);
    reg.register_by_name("sceAmctrl_driver", "sceDrmBBCipherInit", &kd_ok, true);
    reg.register_by_name("sceAmctrl_driver", "sceDrmBBCipherUpdate", &kd_ok, true);
    reg.register_by_name("sceAmctrl_driver", "sceDrmBBMacFinal", &kd_ok, true);
    reg.register_by_name("sceAmctrl_driver", "sceDrmBBMacFinal2", &kd_ok, true);
    reg.register_by_name("sceAmctrl_driver", "sceDrmBBMacInit", &kd_ok, true);
    reg.register_by_name("sceAmctrl_driver", "sceDrmBBMacUpdate", &kd_ok, true);
    // sceChkreg_driver (4 APIs)
    reg.register_by_name("sceChkreg_driver", "sceChkregCheckRegion", &kd_check_region, true);
    reg.register_by_name("sceChkreg_driver", "sceChkregGetPsCode", &kd_ps_code, true);
    reg.register_by_name("sceChkreg_driver", "sceChkregGetPsFlags", &kd_ps_flags, true);
    reg.register_by_name("sceChkreg_driver", "sceChkregGetPspModel", &kd_series, true);
    // sceCtrl_driver (22 APIs)
    reg.register_by_name("sceCtrl_driver", "sceCtrlClearRapidFire", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlGetIdleCancelThreshold", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlGetSamplingCycle", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlGetSamplingMode", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlGetSuspendingExtraSamples", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlInit", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlPeekBufferNegative", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlPeekBufferNegative2", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlPeekBufferPositive", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlPeekBufferPositive2", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlPeekLatch", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlReadBufferNegative", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlReadBufferNegative2", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlReadBufferPositive", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlReadBufferPositive2", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlReadLatch", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlSetButtonIntercept", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlSetIdleCancelThreshold", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlSetRapidFire", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlSetSamplingCycle", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlSetSamplingMode", &kd_ok, true);
    reg.register_by_name("sceCtrl_driver", "sceCtrlSetSuspendingExtraSamples", &kd_ok, true);
    // sceDisplay_driver (23 APIs)
    reg.register_by_name("sceDisplay_driver", "sceDisplayAdjustAccumulatedHcount", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetAccumulatedHcount", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetBrightness", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetCurrentHcount", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetFrameBuf", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetFramePerSec", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetMode", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetResumeMode", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayGetVcount", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayIsForeground", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayIsVblank", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayIsVsync", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplaySetBrightness", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplaySetFrameBuf", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplaySetHoldMode", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplaySetMode", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplaySetResumeMode", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayWaitVblank", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayWaitVblankCB", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayWaitVblankStart", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayWaitVblankStartCB", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayWaitVblankStartMulti", &kd_ok, true);
    reg.register_by_name("sceDisplay_driver", "sceDisplayWaitVblankStartMultiCB", &kd_ok, true);
    // sceGe_driver (18 APIs)
    reg.register_by_name("sceGe_driver", "sceGeBreak", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeContinue", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeDrawSync", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeEdramGetAddr", &kd_vram_addr, true);
    reg.register_by_name("sceGe_driver", "sceGeEdramGetSize", &kd_vram_size, true);
    reg.register_by_name("sceGe_driver", "sceGeEdramSetAddrTranslation", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeGetCmd", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeGetMtx", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeGetStack", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeListDeQueue", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeListEnQueue", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeListEnQueueHead", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeListSync", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeListUpdateStallAddr", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeRestoreContext", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeSaveContext", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeSetCallback", &kd_ok, true);
    reg.register_by_name("sceGe_driver", "sceGeUnsetCallback", &kd_ok, true);
    // sceHprm_driver (1 APIs)
    reg.register_by_name("sceHprm_driver", "sceHprmReadLatch", &kd_ok, true);
    // sceIdStorage_driver (1 APIs)
    // sceImpose_driver (2 APIs)
    reg.register_by_name("sceImpose_driver", "sceImposeChanges", &kd_ok, true);
    reg.register_by_name("sceImpose_driver", "sceImposeGetParam", &kd_ok, true);
    // sceMePower_driver (1 APIs)
    reg.register_by_name("sceMePower_driver", "sceMePowerControlAvcPower", &kd_ok, true);
    // sceOpenPSID_driver (2 APIs)
    reg.register_by_name("sceOpenPSID_driver", "sceOpenPSIDGetOpenPSID", &kd_ok, true);
    reg.register_by_name("sceOpenPSID_driver", "sceOpenPSIDGetPSID", &kd_ok, true);
    // sceRtc_driver (1 APIs)
    reg.register_by_name("sceRtc_driver", "sceRtcSetAlarmTick", &kd_ok, true);
    // sceSysEventForKernel (2 APIs)
    reg.register_by_name("sceSysEventForKernel", "sceKernelRegisterSysEventHandler", &kd_ok, true);
    reg.register_by_name("sceSysEventForKernel", "sceKernelUnregisterSysEventHandler", &kd_ok, true);
    // sceSysreg_driver (8 APIs)
    reg.register_by_name("sceSysreg_driver", "sceSysregAvcResetDisable", &kd_ok, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregAvcResetEnable", &kd_ok, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregMeBusClockDisable", &kd_ok, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregMeBusClockEnable", &kd_ok, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregMeResetDisable", &kd_ok, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregMeResetEnable", &kd_ok, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregVmeResetDisable", &kd_ok, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregVmeResetEnable", &kd_ok, true);
    // sceVaudio_driver (6 APIs)
    reg.register_by_name("sceVaudio_driver", "sceVaudioChRelease", &kd_ok, true);
    reg.register_by_name("sceVaudio_driver", "sceVaudioChReserve", &kd_ok, true);
    reg.register_by_name("sceVaudio_driver", "sceVaudioChReserveBuffering", &kd_ok, true);
    reg.register_by_name("sceVaudio_driver", "sceVaudioOutputBlocking", &kd_ok, true);
    reg.register_by_name("sceVaudio_driver", "sceVaudioSetAlcMode", &kd_ok, true);
    reg.register_by_name("sceVaudio_driver", "sceVaudioSetEffectType", &kd_ok, true);
}

} // namespace anypsp::prx
