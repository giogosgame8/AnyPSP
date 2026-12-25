#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <vector>

namespace anypsp::prx {
namespace {

bool g_mpeg_initialized = false;
int32_t g_next_atrac_id = 0;

void sceMpegInit(CpuContext* ctx) { g_mpeg_initialized = true; ctx->r[2] = 0; }
void sceMpegFinish(CpuContext* ctx) { g_mpeg_initialized = false; ctx->r[2] = 0; }
void sceMpegCreate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegCreateRingbuffer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecode(CpuContext* ctx) {
    if (ctx->mem && ctx->r[7] != 0) {
        ctx->mem->write_u32(ctx->r[7], 0); // frames decoded = 0
    }
    ctx->r[2] = 0;
}
void sceMpegQueryStreamOffset(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0);
    ctx->r[2] = 0;
}
void sceMpegQueryStreamSize(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceMpegQueryMemSize(CpuContext* ctx) { ctx->r[2] = 0x10000u; }
void sceMpegDelete(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRegistStream(CpuContext* ctx) { ctx->r[2] = 1; }
void sceMpegUnRegistStream(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegMallocAvcEsBuf(CpuContext* ctx) { ctx->r[2] = 1; }
void sceMpegFreeAvcEsBuf(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegQueryAtracEsSize(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegInitAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegGetAvcAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegGetAtracAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegFlushAllStream(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecodeMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecodeStop(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAtracDecode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferQueryMemSize(CpuContext* ctx) { ctx->r[2] = 0x10000u; }
void sceMpegRingbufferConstruct(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferDestruct(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferPut(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferAvailableSize(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegGetAvcNalAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecodeDetail2(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscAvc(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscAvcRange(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscVme(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBasePESpacketCopy(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseYCrCbCopy(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseYCrCbCopyVme(CpuContext* ctx) { ctx->r[2] = 0; }

void sceAtracSetDataAndGetID(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_atrac_id++); }
void sceAtracReleaseAtracID(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAtracDecodeData(CpuContext* ctx) {
    // Write 1024 stereo int16 silence samples if output buffer provided
    constexpr uint32_t kSamples = 1024u;
    if (ctx->mem && ctx->r[5] != 0) {
        std::vector<uint8_t> silence(kSamples * 4u, 0);
        ctx->mem->write_block(ctx->r[5], silence.data(), silence.size());
    }
    if (ctx->mem && ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], kSamples);
    if (ctx->mem && ctx->r[7] != 0) ctx->mem->write_u32(ctx->r[7], 1u); // end flag
    ctx->r[2] = 0;
}
void sceAtracGetSoundInfo(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 2u); // stereo
    ctx->r[2] = 0;
}
void sceAtracSetHalfwayBufferAndGetID(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_atrac_id++); }
void sceAtracGetMaxSample(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 2048u);
    ctx->r[2] = 0;
}
void sceAtracGetStreamDataInfo(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], 0);
        if (ctx->r[6]) ctx->mem->write_u32(ctx->r[6], 0);
        if (ctx->r[7]) ctx->mem->write_u32(ctx->r[7], 0);
    }
    ctx->r[2] = 0;
}
void sceAtracAddStreamData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAtracResetPlayPosition(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAtracGetBufferInfoForReseting(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAtracGetRemainFrame(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceAtracGetNextDecodePosition(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceAtracGetChannel(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 2u);
    ctx->r[2] = 0;
}
void sceAtracGetSamplingRate(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 44100u);
    ctx->r[2] = 0;
}
void sceAtracGetBitrate(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 128u);
    ctx->r[2] = 0;
}
void sceAtracSetLoopNum(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAtracSetSecondBuffer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAtracGetSecondBufferInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAtracGetSoundSample(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelVolatileMemTryLock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelVolatileMemLock(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0x08400000u);
        if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0x00400000u);
    }
    ctx->r[2] = 0;
}
void sceKernelVolatileMemUnlock(CpuContext* ctx) { ctx->r[2] = 0; }

void sceAudiocodecInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecDecode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecCheckNeedMem(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecGetEDRAM(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecReleaseEDRAM(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecGetInfo(CpuContext* ctx) { ctx->r[2] = 0; }

uint32_t g_backlight_off_time = 0;
uint32_t g_umd_popup = 1;
void sceImposeGetBacklightOffTime(CpuContext* ctx) { ctx->r[2] = g_backlight_off_time; }
void sceImposeSetBacklightOffTime(CpuContext* ctx) { g_backlight_off_time = ctx->r[4]; ctx->r[2] = 0; }
void sceImposeGetUMDPopup(CpuContext* ctx) { ctx->r[2] = g_umd_popup; }
void sceImposeSetUMDPopup(CpuContext* ctx) { g_umd_popup = ctx->r[4]; ctx->r[2] = 0; }
void sceImposeHomeButton(CpuContext* ctx) { ctx->r[2] = 0; }

void sceJpegInitMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegCreateMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegCsc(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpegSuccessively(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpegYCbCr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpegYCbCrSuccessively(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecompressAllImage(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegGetOutputInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegMJpegCsc(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegMJpegCscWithColorOption(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDeleteMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegFinishMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }

void sceSuspendPowerLock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerUnlock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerTick(CpuContext* ctx) { ctx->r[2] = 0; }

int32_t g_impose_lang = 1; // English
int32_t g_impose_btn = 1;  // Cross confirm
int32_t g_impose_home = 1;
void sceImposeGetHomePopup(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_impose_home); }
void sceImposeSetHomePopup(CpuContext* ctx) { g_impose_home = static_cast<int32_t>(ctx->r[4]); ctx->r[2] = 0; }
void sceImposeGetLanguageMode(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(g_impose_lang));
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(g_impose_btn));
    }
    ctx->r[2] = 0;
}
void sceImposeSetLanguageMode(CpuContext* ctx) {
    g_impose_lang = static_cast<int32_t>(ctx->r[4]);
    g_impose_btn = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}
void sceImposeGetBatteryIconStatus(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], 0); // not charging
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], 3); // full bars
    }
    ctx->r[2] = 0;
}
void sceImposeGetParam(CpuContext* ctx) { ctx->r[2] = 0; }
void sceImposeSetParam(CpuContext* ctx) { ctx->r[2] = 0; }

void sceNetAdhocInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocTerm(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_media(nid::NidRegistry& reg) {
    // Video / MPEG
    reg.register_by_name("sceMpeg", "sceMpegInit", &sceMpegInit, true);
    reg.register_by_name("sceMpeg", "sceMpegFinish", &sceMpegFinish, true);
    reg.register_by_name("sceMpeg", "sceMpegCreate", &sceMpegCreate, true);
    reg.register_by_name("sceMpeg", "sceMpegCreateRingbuffer", &sceMpegCreateRingbuffer, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecode", &sceMpegAvcDecode, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryStreamOffset", &sceMpegQueryStreamOffset, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryStreamSize", &sceMpegQueryStreamSize, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryMemSize", &sceMpegQueryMemSize, true);
    reg.register_by_name("sceMpeg", "sceMpegDelete", &sceMpegDelete, true);
    reg.register_by_name("sceMpeg", "sceMpegRegistStream", &sceMpegRegistStream, true);
    reg.register_by_name("sceMpeg", "sceMpegUnRegistStream", &sceMpegUnRegistStream, true);
    reg.register_by_name("sceMpeg", "sceMpegMallocAvcEsBuf", &sceMpegMallocAvcEsBuf, true);
    reg.register_by_name("sceMpeg", "sceMpegFreeAvcEsBuf", &sceMpegFreeAvcEsBuf, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryAtracEsSize", &sceMpegQueryAtracEsSize, true);
    reg.register_by_name("sceMpeg", "sceMpegInitAu", &sceMpegInitAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcAu", &sceMpegGetAvcAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAtracAu", &sceMpegGetAtracAu, true);
    reg.register_by_name("sceMpeg", "sceMpegFlushAllStream", &sceMpegFlushAllStream, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeMode", &sceMpegAvcDecodeMode, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeStop", &sceMpegAvcDecodeStop, true);
    reg.register_by_name("sceMpeg", "sceMpegAtracDecode", &sceMpegAtracDecode, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferQueryMemSize", &sceMpegRingbufferQueryMemSize, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferConstruct", &sceMpegRingbufferConstruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferDestruct", &sceMpegRingbufferDestruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferPut", &sceMpegRingbufferPut, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferAvailableSize", &sceMpegRingbufferAvailableSize, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcNalAu", &sceMpegGetAvcNalAu, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeDetail2", &sceMpegAvcDecodeDetail2, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscAvc", &sceMpegBaseCscAvc, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscAvcRange", &sceMpegBaseCscAvcRange, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscInit", &sceMpegBaseCscInit, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscVme", &sceMpegBaseCscVme, true);
    reg.register_by_name("sceMpegbase", "sceMpegBasePESpacketCopy", &sceMpegBasePESpacketCopy, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseYCrCbCopy", &sceMpegBaseYCrCbCopy, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseYCrCbCopyVme", &sceMpegBaseYCrCbCopyVme, true);

    // ATRAC3plus
    reg.register_by_name("sceAtrac3plus", "sceAtracSetDataAndGetID", &sceAtracSetDataAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetHalfwayBufferAndGetID", &sceAtracSetHalfwayBufferAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracReleaseAtracID", &sceAtracReleaseAtracID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracDecodeData", &sceAtracDecodeData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSoundInfo", &sceAtracGetSoundInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetMaxSample", &sceAtracGetMaxSample, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetStreamDataInfo", &sceAtracGetStreamDataInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracAddStreamData", &sceAtracAddStreamData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracResetPlayPosition", &sceAtracResetPlayPosition, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetBufferInfoForReseting", &sceAtracGetBufferInfoForReseting, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetRemainFrame", &sceAtracGetRemainFrame, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetNextDecodePosition", &sceAtracGetNextDecodePosition, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetChannel", &sceAtracGetChannel, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSamplingRate", &sceAtracGetSamplingRate, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetBitrate", &sceAtracGetBitrate, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetLoopNum", &sceAtracSetLoopNum, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetSecondBuffer", &sceAtracSetSecondBuffer, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSecondBufferInfo", &sceAtracGetSecondBufferInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSoundSample", &sceAtracGetSoundSample, true);

    // Audio codecs
    reg.register_by_name("sceAudiocodec", "sceAudiocodecInit", &sceAudiocodecInit, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecDecode", &sceAudiocodecDecode, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecCheckNeedMem", &sceAudiocodecCheckNeedMem, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecGetEDRAM", &sceAudiocodecGetEDRAM, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecReleaseEDRAM", &sceAudiocodecReleaseEDRAM, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecGetInfo", &sceAudiocodecGetInfo, true);

    // JPEG
    reg.register_by_name("sceJpeg", "sceJpegInitMJpeg", &sceJpegInitMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegCreateMJpeg", &sceJpegCreateMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpeg", &sceJpegDecodeMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDeleteMJpeg", &sceJpegDeleteMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegFinishMJpeg", &sceJpegFinishMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegCsc", &sceJpegCsc, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegSuccessively", &sceJpegDecodeMJpegSuccessively, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegYCbCr", &sceJpegDecodeMJpegYCbCr, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegYCbCrSuccessively", &sceJpegDecodeMJpegYCbCrSuccessively, true);
    reg.register_by_name("sceJpeg", "sceJpegDecompressAllImage", &sceJpegDecompressAllImage, true);
    reg.register_by_name("sceJpeg", "sceJpegGetOutputInfo", &sceJpegGetOutputInfo, true);
    reg.register_by_name("sceJpeg", "sceJpegMJpegCsc", &sceJpegMJpegCsc, true);
    reg.register_by_name("sceJpeg", "sceJpegMJpegCscWithColorOption", &sceJpegMJpegCscWithColorOption, true);

    // Suspend / Impose
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerLock", &sceSuspendPowerLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerUnlock", &sceSuspendPowerUnlock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerTick", &sceSuspendPowerTick, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemTryLock", &sceKernelVolatileMemTryLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemLock", &sceKernelVolatileMemLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemUnlock", &sceKernelVolatileMemUnlock, true);
    reg.register_by_name("sceImpose", "sceImposeGetHomePopup", &sceImposeGetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetHomePopup", &sceImposeSetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeGetLanguageMode", &sceImposeGetLanguageMode, true);
    reg.register_by_name("sceImpose", "sceImposeSetLanguageMode", &sceImposeSetLanguageMode, true);
    reg.register_by_name("sceImpose", "sceImposeGetBatteryIconStatus", &sceImposeGetBatteryIconStatus, true);
    reg.register_by_name("sceImpose", "sceImposeGetParam", &sceImposeGetParam, true);
    reg.register_by_name("sceImpose", "sceImposeSetParam", &sceImposeSetParam, true);
    reg.register_by_name("sceImpose", "sceImposeGetBacklightOffTime", &sceImposeGetBacklightOffTime, true);
    reg.register_by_name("sceImpose", "sceImposeSetBacklightOffTime", &sceImposeSetBacklightOffTime, true);
    reg.register_by_name("sceImpose", "sceImposeGetUMDPopup", &sceImposeGetUMDPopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetUMDPopup", &sceImposeSetUMDPopup, true);
    reg.register_by_name("sceImpose", "sceImposeHomeButton", &sceImposeHomeButton, true);

    // Higher-level networking (clean offline HLE; sceHttp/sceSsl live in sce_http.cpp)
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocInit", &sceNetAdhocInit, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocTerm", &sceNetAdhocTerm, true);
}

} // namespace anypsp::prx
