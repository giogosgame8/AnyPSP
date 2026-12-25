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

void sceAudiocodecInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecDecode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecCheckNeedMem(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecGetEDRAM(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecReleaseEDRAM(CpuContext* ctx) { ctx->r[2] = 0; }

void sceJpegInitMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }

void sceSuspendPowerLock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerUnlock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerTick(CpuContext* ctx) { ctx->r[2] = 0; }

void sceImposeGetHomePopup(CpuContext* ctx) { ctx->r[2] = 1; }
void sceImposeSetHomePopup(CpuContext* ctx) { ctx->r[2] = 0; }

void sceSslInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnd(CpuContext* ctx) { ctx->r[2] = 0; }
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

    // ATRAC3plus
    reg.register_by_name("sceAtrac3plus", "sceAtracSetDataAndGetID", &sceAtracSetDataAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracReleaseAtracID", &sceAtracReleaseAtracID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracDecodeData", &sceAtracDecodeData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSoundInfo", &sceAtracGetSoundInfo, true);

    // Audio codecs
    reg.register_by_name("sceAudiocodec", "sceAudiocodecInit", &sceAudiocodecInit, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecDecode", &sceAudiocodecDecode, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecCheckNeedMem", &sceAudiocodecCheckNeedMem, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecGetEDRAM", &sceAudiocodecGetEDRAM, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecReleaseEDRAM", &sceAudiocodecReleaseEDRAM, true);

    // JPEG
    reg.register_by_name("sceJpeg", "sceJpegInitMJpeg", &sceJpegInitMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpeg", &sceJpegDecodeMJpeg, true);

    // Suspend / Impose
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerLock", &sceSuspendPowerLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerUnlock", &sceSuspendPowerUnlock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerTick", &sceSuspendPowerTick, true);
    reg.register_by_name("sceImpose", "sceImposeGetHomePopup", &sceImposeGetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetHomePopup", &sceImposeSetHomePopup, true);

    // Higher-level networking (clean offline HLE)
    reg.register_by_name("sceSsl", "sceSslInit", &sceSslInit, true);
    reg.register_by_name("sceSsl", "sceSslEnd", &sceSslEnd, true);
    reg.register_by_name("sceHttp", "sceHttpInit", &sceHttpInit, true);
    reg.register_by_name("sceHttp", "sceHttpEnd", &sceHttpEnd, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocInit", &sceNetAdhocInit, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocTerm", &sceNetAdhocTerm, true);
}

} // namespace anypsp::prx
