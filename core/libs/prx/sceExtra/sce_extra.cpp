#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

void sceUsbCamSetupMic(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamSetContrast(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamGetAutoImageReverseState(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamSetupVideo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamSetEvLevel(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamGetEvLevel(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamReadMicBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamGetSaturation(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamPollReadVideoFrameEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamGetLensDirection(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamSetBrightness(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamStartVideo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamSetSharpness(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamStopVideo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamSetSaturation(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamGetBrightness(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamStartMic(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamSetReverseMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamGetImageEffectMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbCamReadVideoFrame(CpuContext* ctx) { ctx->r[2] = 0; }

// sceVaudio
void sceVaudioOutputBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioChReserve(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioChRelease(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioSetEffectType(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioSetAlcMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioChReserveBuffering(CpuContext* ctx) { ctx->r[2] = 0; }

// sceAac
void sceAacInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacExit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacInitResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacTermResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacDecode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacGetLoopNum(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacSetLoopNum(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacCheckStreamDataNeeded(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacNotifyAddStreamData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacGetInfoToAddStreamData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacGetMaxOutputSample(CpuContext* ctx) { ctx->r[2] = 1024; }
void sceAacGetSumDecodedSample(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacResetPlayPosition(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacLowLevelInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAacLowLevelDecode(CpuContext* ctx) { ctx->r[2] = 0; }

// sceDEFLATE_Library (real Adler-32 checksum!)
void sceZlibAdler32(CpuContext* ctx) {
    uint32_t adler = ctx->r[4];
    const uint32_t buf = ctx->r[5];
    const uint32_t len = ctx->r[6];
    uint32_t a = adler & 0xFFFFu;
    uint32_t b = (adler >> 16) & 0xFFFFu;
    if (ctx->mem && buf != 0) {
        for (uint32_t i = 0; i < len; ++i) {
            a = (a + ctx->mem->read_u8(buf + i)) % 65521u;
            b = (b + a) % 65521u;
        }
    }
    ctx->r[2] = (b << 16) | a;
}
void sceGzipGetCompressedData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGzipGetName(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGzipIsValid(CpuContext* ctx) { ctx->r[2] = 0; }
void sceDeflateDecompress(CpuContext* ctx) { ctx->r[2] = 0; }
void sceZlibGetCompressedData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGzipDecompress(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGzipGetInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceZlibDecompress(CpuContext* ctx) { ctx->r[2] = 0; }
void sceZlibGetInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGzipGetComment(CpuContext* ctx) { ctx->r[2] = 0; }
void sceZlibIsValid(CpuContext* ctx) { ctx->r[2] = 0; }

// sceHeap_Library
uint32_t g_heap_next = 0x09800000u;
void sceHeapCreateHeap(CpuContext* ctx) { ctx->r[2] = 0x09800000u; }
void sceHeapDeleteHeap(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHeapAllocHeapMemory(CpuContext* ctx) {
    const uint64_t sz = (static_cast<uint64_t>(ctx->r[5]) + 15ull) & ~15ull;
    if (sz == 0 || sz > (0x09F80000u - g_heap_next)) {
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = g_heap_next;
    g_heap_next += static_cast<uint32_t>(sz);
}
void sceHeapAllocHeapMemoryWithOption(CpuContext* ctx) { sceHeapAllocHeapMemory(ctx); }
void sceHeapReallocHeapMemory(CpuContext* ctx) { ctx->r[2] = ctx->r[5]; }
void sceHeapReallocHeapMemoryWithOption(CpuContext* ctx) { ctx->r[2] = ctx->r[5]; }
void sceHeapFreeHeapMemory(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHeapGetMallinfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHeapGetTotalFreeSize(CpuContext* ctx) {
    ctx->r[2] = (g_heap_next < 0x09F80000u) ? (0x09F80000u - g_heap_next) : 0u;
}
void sceHeapIsAllocatedHeapMemory(CpuContext* ctx) { ctx->r[2] = 1; }

} // namespace

void register_sce_extra(nid::NidRegistry& reg) {
    // sceUsbCam (20 NIDs)
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupMic", &sceUsbCamSetupMic, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetContrast", &sceUsbCamSetContrast, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetAutoImageReverseState", &sceUsbCamGetAutoImageReverseState, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupVideo", &sceUsbCamSetupVideo, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetEvLevel", &sceUsbCamSetEvLevel, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetEvLevel", &sceUsbCamGetEvLevel, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadMicBlocking", &sceUsbCamReadMicBlocking, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetSaturation", &sceUsbCamGetSaturation, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamPollReadVideoFrameEnd", &sceUsbCamPollReadVideoFrameEnd, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetLensDirection", &sceUsbCamGetLensDirection, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetBrightness", &sceUsbCamSetBrightness, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStartVideo", &sceUsbCamStartVideo, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetSharpness", &sceUsbCamSetSharpness, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStopVideo", &sceUsbCamStopVideo, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetSaturation", &sceUsbCamSetSaturation, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetBrightness", &sceUsbCamGetBrightness, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStartMic", &sceUsbCamStartMic, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetReverseMode", &sceUsbCamSetReverseMode, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetImageEffectMode", &sceUsbCamGetImageEffectMode, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadVideoFrame", &sceUsbCamReadVideoFrame, true);

    // sceVaudio (6 NIDs)
    reg.register_by_name("sceVaudio", "sceVaudioOutputBlocking", &sceVaudioOutputBlocking, true);
    reg.register_by_name("sceVaudio", "sceVaudioChReserve", &sceVaudioChReserve, true);
    reg.register_by_name("sceVaudio", "sceVaudioChRelease", &sceVaudioChRelease, true);
    reg.register_by_name("sceVaudio", "sceVaudioSetEffectType", &sceVaudioSetEffectType, true);
    reg.register_by_name("sceVaudio", "sceVaudioSetAlcMode", &sceVaudioSetAlcMode, true);
    reg.register_by_name("sceVaudio", "sceVaudioChReserveBuffering", &sceVaudioChReserveBuffering, true);

    // sceAac (13 NIDs)
    reg.register_by_name("sceAac", "sceAacInit", &sceAacInit, true);
    reg.register_by_name("sceAac", "sceAacExit", &sceAacExit, true);
    reg.register_by_name("sceAac", "sceAacInitResource", &sceAacInitResource, true);
    reg.register_by_name("sceAac", "sceAacTermResource", &sceAacTermResource, true);
    reg.register_by_name("sceAac", "sceAacDecode", &sceAacDecode, true);
    reg.register_by_name("sceAac", "sceAacGetLoopNum", &sceAacGetLoopNum, true);
    reg.register_by_name("sceAac", "sceAacSetLoopNum", &sceAacSetLoopNum, true);
    reg.register_by_name("sceAac", "sceAacCheckStreamDataNeeded", &sceAacCheckStreamDataNeeded, true);
    reg.register_by_name("sceAac", "sceAacNotifyAddStreamData", &sceAacNotifyAddStreamData, true);
    reg.register_by_name("sceAac", "sceAacGetInfoToAddStreamData", &sceAacGetInfoToAddStreamData, true);
    reg.register_by_name("sceAac", "sceAacGetMaxOutputSample", &sceAacGetMaxOutputSample, true);
    reg.register_by_name("sceAac", "sceAacGetSumDecodedSample", &sceAacGetSumDecodedSample, true);
    reg.register_by_name("sceAac", "sceAacResetPlayPosition", &sceAacResetPlayPosition, true);
    reg.register_by_name("sceAac", "sceAacLowLevelInit", &sceAacLowLevelInit, true);
    reg.register_by_name("sceAac", "sceAacLowLevelDecode", &sceAacLowLevelDecode, true);

    // sceDEFLATE_Library (12 NIDs)
    reg.register_by_name("sceDeflt", "sceZlibAdler32", &sceZlibAdler32, true);
    reg.register_by_name("sceDeflt", "sceGzipGetCompressedData", &sceGzipGetCompressedData, true);
    reg.register_by_name("sceDeflt", "sceGzipGetName", &sceGzipGetName, true);
    reg.register_by_name("sceDeflt", "sceGzipIsValid", &sceGzipIsValid, true);
    reg.register_by_name("sceDeflt", "sceDeflateDecompress", &sceDeflateDecompress, true);
    reg.register_by_name("sceDeflt", "sceZlibGetCompressedData", &sceZlibGetCompressedData, true);
    reg.register_by_name("sceDeflt", "sceGzipDecompress", &sceGzipDecompress, true);
    reg.register_by_name("sceDeflt", "sceGzipGetInfo", &sceGzipGetInfo, true);
    reg.register_by_name("sceDeflt", "sceZlibDecompress", &sceZlibDecompress, true);
    reg.register_by_name("sceDeflt", "sceZlibGetInfo", &sceZlibGetInfo, true);
    reg.register_by_name("sceDeflt", "sceGzipGetComment", &sceGzipGetComment, true);
    reg.register_by_name("sceDeflt", "sceZlibIsValid", &sceZlibIsValid, true);

    // sceHeap_Library (10 NIDs)
    reg.register_by_name("sceHeap", "sceHeapCreateHeap", &sceHeapCreateHeap, true);
    reg.register_by_name("sceHeap", "sceHeapDeleteHeap", &sceHeapDeleteHeap, true);
    reg.register_by_name("sceHeap", "sceHeapAllocHeapMemory", &sceHeapAllocHeapMemory, true);
    reg.register_by_name("sceHeap", "sceHeapAllocHeapMemoryWithOption", &sceHeapAllocHeapMemoryWithOption, true);
    reg.register_by_name("sceHeap", "sceHeapReallocHeapMemory", &sceHeapReallocHeapMemory, true);
    reg.register_by_name("sceHeap", "sceHeapReallocHeapMemoryWithOption", &sceHeapReallocHeapMemoryWithOption, true);
    reg.register_by_name("sceHeap", "sceHeapFreeHeapMemory", &sceHeapFreeHeapMemory, true);
    reg.register_by_name("sceHeap", "sceHeapGetMallinfo", &sceHeapGetMallinfo, true);
    reg.register_by_name("sceHeap", "sceHeapGetTotalFreeSize", &sceHeapGetTotalFreeSize, true);
    reg.register_by_name("sceHeap", "sceHeapIsAllocatedHeapMemory", &sceHeapIsAllocatedHeapMemory, true);
}

} // namespace anypsp::prx
