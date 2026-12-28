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


    // sceDEFLATE_Library (12 NIDs)

}

} // namespace anypsp::prx
