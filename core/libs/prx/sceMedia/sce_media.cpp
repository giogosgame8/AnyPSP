#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

bool g_mpeg_initialized = false;
int32_t g_next_atrac_id = 0;

void sceMpegInit(CpuContext* ctx) { g_mpeg_initialized = true; ctx->r[2] = 0; }
void sceMpegFinish(CpuContext* ctx) { g_mpeg_initialized = false; ctx->r[2] = 0; }
void sceAtracSetDataAndGetID(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_atrac_id++); }
void sceAtracReleaseAtracID(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecInit(CpuContext* ctx) { ctx->r[2] = 0; }

void sceSuspendPowerLock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerUnlock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerTick(CpuContext* ctx) { ctx->r[2] = 0; }

void sceImposeGetHomePopup(CpuContext* ctx) { ctx->r[2] = 1; }
void sceImposeSetHomePopup(CpuContext* ctx) { ctx->r[2] = 0; }

void sceStubUnimplemented(CpuContext* ctx) {
    ctx->report_missing_nid("sceMedia", 0u, "unimplemented");
}

} // namespace

void register_sce_media(nid::NidRegistry& reg) {
    // Video / MPEG
    reg.register_by_name("sceMpeg", "sceMpegInit", &sceMpegInit, true);
    reg.register_by_name("sceMpeg", "sceMpegFinish", &sceMpegFinish, true);
    reg.register_by_name("sceMpeg", "sceMpegCreate", &sceStubUnimplemented, false);
    reg.register_by_name("sceMpeg", "sceMpegCreateRingbuffer", &sceStubUnimplemented, false);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecode", &sceStubUnimplemented, false);

    // ATRAC3plus
    reg.register_by_name("sceAtrac3plus", "sceAtracSetDataAndGetID", &sceAtracSetDataAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracReleaseAtracID", &sceAtracReleaseAtracID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracDecodeData", &sceStubUnimplemented, false);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSoundInfo", &sceStubUnimplemented, false);

    // Audio codecs & MP3
    reg.register_by_name("sceAudiocodec", "sceAudiocodecInit", &sceAudiocodecInit, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecDecode", &sceStubUnimplemented, false);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecCheckNeedMem", &sceStubUnimplemented, false);
    reg.register_by_name("sceMp3", "sceMp3InitResource", &sceStubUnimplemented, false);
    reg.register_by_name("sceMp3", "sceMp3ReserveMp3Handle", &sceStubUnimplemented, false);
    reg.register_by_name("sceMp3", "sceMp3Decode", &sceStubUnimplemented, false);

    // SAS software synthesizer
    reg.register_by_name("sceSasCore", "__sceSasInit", &sceStubUnimplemented, false);
    reg.register_by_name("sceSasCore", "__sceSasCore", &sceStubUnimplemented, false);
    reg.register_by_name("sceSasCore", "__sceSasSetVoice", &sceStubUnimplemented, false);

    // System fonts & JPEG
    reg.register_by_name("sceFont", "sceFontNewLib", &sceStubUnimplemented, false);
    reg.register_by_name("sceFont", "sceFontOpen", &sceStubUnimplemented, false);
    reg.register_by_name("sceFont", "sceFontGetFontInfo", &sceStubUnimplemented, false);
    reg.register_by_name("sceFont", "sceFontGetGlyphImage", &sceStubUnimplemented, false);
    reg.register_by_name("sceJpeg", "sceJpegInitMJpeg", &sceStubUnimplemented, false);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpeg", &sceStubUnimplemented, false);

    // Suspend / Impose / Registry
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerLock", &sceSuspendPowerLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerUnlock", &sceSuspendPowerUnlock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerTick", &sceSuspendPowerTick, true);
    reg.register_by_name("sceImpose", "sceImposeGetHomePopup", &sceImposeGetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetHomePopup", &sceImposeSetHomePopup, true);
    reg.register_by_name("sceReg", "sceRegOpenRegistry", &sceStubUnimplemented, false);
    reg.register_by_name("sceReg", "sceRegOpenCategory", &sceStubUnimplemented, false);
    reg.register_by_name("sceReg", "sceRegGetKeyValue", &sceStubUnimplemented, false);

    // Higher-level networking
    reg.register_by_name("sceSsl", "sceSslInit", &sceStubUnimplemented, false);
    reg.register_by_name("sceSsl", "sceSslEnd", &sceStubUnimplemented, false);
    reg.register_by_name("sceHttp", "sceHttpInit", &sceStubUnimplemented, false);
    reg.register_by_name("sceHttp", "sceHttpEnd", &sceStubUnimplemented, false);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocInit", &sceStubUnimplemented, false);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocTerm", &sceStubUnimplemented, false);
}

} // namespace anypsp::prx
