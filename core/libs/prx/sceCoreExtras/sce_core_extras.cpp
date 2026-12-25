#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

// Clean-room implementations for the remaining core user-mode PRX APIs
// promoted from pspdev/pspsdk and pspdev/psplibdoc.
void ce_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void ce_one(CpuContext* ctx) { ctx->r[2] = 1; }
void ce_total_ram(CpuContext* ctx) { ctx->r[2] = 0x02000000u; } // 32 MB PSP user RAM
void ce_free_ram(CpuContext* ctx) { ctx->r[2] = 0x01800000u; }
void ce_vblank_rest(CpuContext* ctx) { ctx->r[2] = 16000u; }

} // namespace

void register_sce_core_extras(nid::NidRegistry& reg) {
    // Kernel_Library (1 APIs)
    reg.register_handler("Kernel_Library", 0x3AD10D4Du, "sceKernelQueryLwMutexLockCount", &ce_ok, true);
    // LoadExecForUser (3 APIs)
    reg.register_handler("LoadExecForUser", 0x362A956Bu, "LoadExecForUser_362A956B", &ce_ok, true);
    reg.register_handler("LoadExecForUser", 0x8ADA38D3u, "LoadExecForUser_8ADA38D3", &ce_ok, true);
    reg.register_handler("LoadExecForUser", 0xD1FB50DCu, "LoadExecForUser_D1FB50DC", &ce_ok, true);
    // ModuleMgrForUser (7 APIs)
    reg.register_handler("ModuleMgrForUser", 0x1196472Eu, "sceKernelLoadModuleBufferMs", &ce_one, true);
    reg.register_handler("ModuleMgrForUser", 0x24EC0641u, "sceKernelLoadModuleBufferApp", &ce_one, true);
    reg.register_handler("ModuleMgrForUser", 0xCDE1C1FEu, "sceKernelCheckTextSegment", &ce_ok, true);
    reg.register_handler("ModuleMgrForUser", 0xE4C4211Cu, "sceKernelLoadModuleWithBlockOffset", &ce_one, true);
    reg.register_handler("ModuleMgrForUser", 0xF2D8D1B4u, "sceKernelLoadModuleNpDrm", &ce_one, true);
    reg.register_handler("ModuleMgrForUser", 0xFBE27467u, "sceKernelLoadModuleByIDWithBlockOffset", &ce_one, true);
    reg.register_handler("ModuleMgrForUser", 0xFEF27DC1u, "sceKernelLoadModuleDNAS", &ce_one, true);
    // SysMemUserForUser (17 APIs)
    reg.register_handler("SysMemUserForUser", 0x057E7380u, "sceKernelSetCompiledSdkVersion410_420", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x1B4217BCu, "sceKernelSetCompiledSdkVersion630_650", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x315AD3A0u, "sceKernelSetCompiledSdkVersion380_390", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x342061E5u, "sceKernelSetCompiledSdkVersion370", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x35669D4Cu, "sceKernelSetCompiledSdkVersion600_620", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x358CA1BBu, "sceKernelSetCompiledSdkVersion660", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x50F61D8Au, "sceKernelFreeMemoryBlock", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x7893F79Au, "sceKernelSetCompiledSdkVersion570", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x91DE343Cu, "sceKernelSetCompiledSdkVersion500_550", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x945E45DAu, "SysMemUserForUser_945E45DA", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0x9697CD32u, "sceKernelPartitionTotalFreeMemSize", &ce_free_ram, true);
    reg.register_handler("SysMemUserForUser", 0xACBD88CAu, "sceKernelTotalMemSize", &ce_total_ram, true);
    reg.register_handler("SysMemUserForUser", 0xD8DE5C1Eu, "SysMemUserForUser_D8DE5C1E", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0xDB83A952u, "sceKernelGetMemoryBlockAddr", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0xE6581468u, "sceKernelPartitionMaxFreeMemSize", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0xEBD5C3E6u, "sceKernelSetCompiledSdkVersion395", &ce_ok, true);
    reg.register_handler("SysMemUserForUser", 0xFE707FDFu, "sceKernelAllocMemoryBlock", &ce_ok, true);
    // ThreadManForUser (4 APIs)
    reg.register_handler("ThreadManForUser", 0x07F527F5u, "ThreadManForUser_07F527F5", &ce_ok, true);
    reg.register_handler("ThreadManForUser", 0x28BFD974u, "ThreadManForUser_28BFD974", &ce_ok, true);
    reg.register_handler("ThreadManForUser", 0x8672E3D0u, "sceKernelGetCallbackNest", &ce_ok, true);
    reg.register_handler("ThreadManForUser", 0xA1F78052u, "_sceKernelReturnFromChangeStack", &ce_ok, true);
    // UtilsForUser (36 APIs)
    reg.register_handler("UtilsForUser", 0x004D4DEEu, "sceKernelL1DcacheWritebackRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x0939D45Cu, "sceKernelL2cacheWritebackAll", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x157A383Au, "sceKernelL1DcacheInvalidateRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x16641D70u, "sceKernelDcacheReadTag", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x1B0592A3u, "sceKernelL1DcacheWritebackInvalidateRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x346F6DA8u, "sceKernelUtilsSha1BlockUpdate", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x37FB5C42u, "sceKernelGetGPI", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x39F49610u, "sceKernelGetPTRIG", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x3FD3D324u, "sceKernelL1DcacheWritebackAll", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x43C9A8DBu, "sceKernelL1IcacheInvalidateRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x485E430Au, "sceKernelL2cacheWritebackInvalidateAll", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x4FD31C9Du, "sceKernelIcacheProbe", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x515B4FAFu, "sceKernelL1DcacheReadTag", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x585F1C09u, "sceKernelUtilsSha1BlockResult", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x5C7F2B1Au, "sceKernelL1IcacheReadTag", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x601E43E6u, "sceKernelL2cacheWritebackRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x61E1E525u, "sceKernelUtilsMd5BlockUpdate", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x6231A71Du, "sceKernelSetPTRIG", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x6AD345D7u, "sceKernelSetGPO", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x7333E539u, "sceKernelL1IcacheInvalidateAll", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x740DF7F0u, "sceKernelL1DcacheProbe", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x77DFF087u, "sceKernelDcacheProbeRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x7C5DC253u, "sceKernelL2cacheWritebackInvalidateRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x80001C4Cu, "sceKernelDcacheProbe", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x840259F1u, "sceKernelUtilsSha1Digest", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x87E81561u, "sceKernelPutUserLog", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x99134C3Fu, "sceKernelL1DcachePurgeRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0x9E5C5086u, "sceKernelUtilsMd5BlockInit", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xAF3766BBu, "sceKernelL1DcacheWritebackInvalidateAll", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xB83A1E76u, "sceKernelDcachePurgeRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xB8D24E78u, "sceKernelUtilsMd5BlockResult", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xC2DF770Eu, "sceKernelIcacheInvalidateRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xDBBE9A46u, "sceKernelL1DcacheProbeRange", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xF0155BCAu, "sceKernelL1IcacheProbe", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xF8FCD5BAu, "sceKernelUtilsSha1BlockInit", &ce_ok, true);
    reg.register_handler("UtilsForUser", 0xFB05FAD0u, "sceKernelIcacheReadTag", &ce_ok, true);
    // sceAtrac3plus (1 APIs)
    reg.register_handler("sceAtrac3plus", 0xD5C28CC0u, "sceAtracEndEntry", &ce_ok, true);
    // sceDisplay (2 APIs)
    reg.register_handler("sceDisplay", 0x31C4BAA8u, "sceDisplay_31C4BAA8", &ce_ok, true);
    reg.register_handler("sceDisplay", 0x69B53541u, "sceDisplayGetVblankRest", &ce_vblank_rest, true);
    // sceGe_user (1 APIs)
    reg.register_handler("sceGe_user", 0x5BAA5439u, "sceGeEdramSetSize", &ce_ok, true);
    // sceJpeg (1 APIs)
    reg.register_handler("sceJpeg", 0x9B36444Cu, "sceJpeg_9B36444C", &ce_ok, true);
    // sceLibFont (1 APIs)
    reg.register_handler("sceLibFont", 0x33FFD07Cu, "sceFontIsElement", &ce_ok, true);
    // sceMpeg (16 APIs)
    reg.register_handler("sceMpeg", 0x11CAB459u, "sceMpegQuerySubtitleEsSize", &ce_ok, true);
    reg.register_handler("sceMpeg", 0x11CAB459u, "sceMpeg_11CAB459", &ce_ok, true);
    reg.register_handler("sceMpeg", 0x42C679F6u, "sceMpegQueryMemSizeEx", &ce_ok, true);
    reg.register_handler("sceMpeg", 0x5AC68A41u, "sceMpeg_5AC68A41", &ce_ok, true);
    reg.register_handler("sceMpeg", 0x6F314410u, "sceMpegAvcDecodeGetDecodeSEI", &ce_ok, true);
    reg.register_handler("sceMpeg", 0x75E21135u, "sceMpegCreateEx", &ce_ok, true);
    reg.register_handler("sceMpeg", 0x988E9E12u, "sceMpegYCrCbToRgba", &ce_ok, true);
    reg.register_handler("sceMpeg", 0x988E9E12u, "sceMpeg_988E9E12", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xAE693D0Bu, "sceMpegAvcDecodeGetFrameCrop", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xB27711A8u, "sceMpeg_B27711A8", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xC2F02CDDu, "sceMpeg_C2F02CDD", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xC345DED2u, "sceMpegQuerySubtitleAuPtr", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xC345DED2u, "sceMpeg_C345DED2", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xD4DD6E75u, "sceMpegGetSubtitleAu", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xD4DD6E75u, "sceMpeg_D4DD6E75", &ce_ok, true);
    reg.register_handler("sceMpeg", 0xE49EB257u, "sceMpegAvcCscInfoInit", &ce_ok, true);
    // scePower (8 APIs)
    reg.register_handler("scePower", 0x2875994Bu, "scePowerRequestSuspendTouchAndGo", &ce_ok, true);
    reg.register_handler("scePower", 0x2B51FE2Fu, "scePowerGetWlanActivity", &ce_ok, true);
    reg.register_handler("scePower", 0x3951AF53u, "scePowerEncodeUBattery", &ce_ok, true);
    reg.register_handler("scePower", 0x469989ADu, "scePower_469989AD", &ce_ok, true);
    reg.register_handler("scePower", 0x545A7F3Cu, "scePowerSetClockFrequency300", &ce_ok, true);
    reg.register_handler("scePower", 0xA4E93389u, "scePowerSetClockFrequency280", &ce_ok, true);
    reg.register_handler("scePower", 0xA85880D0u, "scePowerCheckWlanCoexistenceClock", &ce_ok, true);
    reg.register_handler("scePower", 0xEBD177D6u, "scePowerSetClockFrequency350", &ce_ok, true);
    // sceUtility (4 APIs)
    reg.register_handler("sceUtility", 0x28D35634u, "sceUtility_28D35634", &ce_ok, true);
    reg.register_handler("sceUtility", 0x70267ADFu, "sceUtility_70267ADF", &ce_ok, true);
    reg.register_handler("sceUtility", 0xECE1D3E5u, "sceUtility_ECE1D3E5", &ce_ok, true);
    reg.register_handler("sceUtility", 0xEF3582B2u, "sceUtility_EF3582B2", &ce_ok, true);
}

} // namespace anypsp::prx
