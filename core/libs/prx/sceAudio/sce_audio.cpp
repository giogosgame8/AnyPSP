#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

void sceAudioChReserve(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioChRelease(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutputBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutput(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutputPanned(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutputPannedBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioChangeChannelVolume(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioChangeChannelConfig(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioGetChannelRestLen(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioGetChannelRestLength(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSetChannelDataLen(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCChReserve(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCChRelease(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCOutputBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioInputInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioInput(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioGetInputLength(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutput2GetRestSample(CpuContext* ctx) { ctx->r[2] = 0; }

uint32_t g_audio_freq = 44100;
int32_t g_audio_vol_offset = 0;
int32_t g_audio_routing_mode = 0;
int32_t g_audio_routing_vol_mode = 0;
uint32_t g_audio2_sample_count = 0;
bool g_audio2_reserved = false;

void sceAudioInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioInputBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioInputInitEx(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioLoopbackTest(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOneshotOutput(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutput2Reserve(CpuContext* ctx) {
    if (g_audio2_reserved) {
        ctx->r[2] = 0x80260002u; // already reserved
        return;
    }
    g_audio2_sample_count = ctx->r[4];
    g_audio2_reserved = true;
    ctx->r[2] = 0;
}
void sceAudioOutput2Release(CpuContext* ctx) {
    g_audio2_reserved = false;
    g_audio2_sample_count = 0;
    ctx->r[2] = 0;
}
void sceAudioOutput2ChangeLength(CpuContext* ctx) {
    g_audio2_sample_count = ctx->r[4];
    ctx->r[2] = 0;
}
void sceAudioOutput2OutputBlocking(CpuContext* ctx) {
    ctx->r[2] = 0;
}
void sceAudioPollInputEnd(CpuContext* ctx) { ctx->r[2] = 1; }
void sceAudioWaitInputEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioRoutingGetMode(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_audio_routing_mode);
}
void sceAudioRoutingSetMode(CpuContext* ctx) {
    const int32_t prev = g_audio_routing_mode;
    g_audio_routing_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = static_cast<uint32_t>(prev);
}
void sceAudioRoutingGetVolumeMode(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_audio_routing_vol_mode);
}
void sceAudioRoutingSetVolumeMode(CpuContext* ctx) {
    const int32_t prev = g_audio_routing_vol_mode;
    g_audio_routing_vol_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = static_cast<uint32_t>(prev);
}
void sceAudioSetFrequency(CpuContext* ctx) {
    const uint32_t freq = ctx->r[4];
    if (freq == 44100u || freq == 48000u) {
        g_audio_freq = freq;
        ctx->r[2] = 0;
    } else {
        ctx->r[2] = 0x80260004u;
    }
}
void sceAudioSetVolumeOffset(CpuContext* ctx) {
    g_audio_vol_offset = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

} // namespace

void register_sce_audio(nid::NidRegistry& reg) {
    reg.register_by_name("sceAudio", "sceAudioChReserve", &sceAudioChReserve, true);
    reg.register_by_name("sceAudio", "sceAudioChRelease", &sceAudioChRelease, true);
    reg.register_by_name("sceAudio", "sceAudioOutputBlocking", &sceAudioOutputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioOutput", &sceAudioOutput, true);
    reg.register_by_name("sceAudio", "sceAudioOutputPanned", &sceAudioOutputPanned, true);
    reg.register_by_name("sceAudio", "sceAudioOutputPannedBlocking", &sceAudioOutputPannedBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioChangeChannelVolume", &sceAudioChangeChannelVolume, true);
    reg.register_by_name("sceAudio", "sceAudioChangeChannelConfig", &sceAudioChangeChannelConfig, true);
    reg.register_by_name("sceAudio", "sceAudioGetChannelRestLen", &sceAudioGetChannelRestLen, true);
    reg.register_by_name("sceAudio", "sceAudioGetChannelRestLength", &sceAudioGetChannelRestLength, true);
    reg.register_by_name("sceAudio", "sceAudioSetChannelDataLen", &sceAudioSetChannelDataLen, true);
    reg.register_by_name("sceAudio", "sceAudioSRCChReserve", &sceAudioSRCChReserve, true);
    reg.register_by_name("sceAudio", "sceAudioSRCChRelease", &sceAudioSRCChRelease, true);
    reg.register_by_name("sceAudio", "sceAudioSRCOutputBlocking", &sceAudioSRCOutputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioSRCInit", &sceAudioSRCInit, true);
    reg.register_by_name("sceAudio", "sceAudioSRCTerm", &sceAudioSRCTerm, true);
    reg.register_by_name("sceAudio", "sceAudioInputInit", &sceAudioInputInit, true);
    reg.register_by_name("sceAudio", "sceAudioInput", &sceAudioInput, true);
    reg.register_by_name("sceAudio", "sceAudioGetInputLength", &sceAudioGetInputLength, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2GetRestSample", &sceAudioOutput2GetRestSample, true);
    reg.register_by_name("sceAudio", "sceAudioInit", &sceAudioInit, true);
    reg.register_by_name("sceAudio", "sceAudioEnd", &sceAudioEnd, true);
    reg.register_by_name("sceAudio", "sceAudioInputBlocking", &sceAudioInputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioInputInitEx", &sceAudioInputInitEx, true);
    reg.register_by_name("sceAudio", "sceAudioLoopbackTest", &sceAudioLoopbackTest, true);
    reg.register_by_name("sceAudio", "sceAudioOneshotOutput", &sceAudioOneshotOutput, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2ChangeLength", &sceAudioOutput2ChangeLength, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2OutputBlocking", &sceAudioOutput2OutputBlocking, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2Release", &sceAudioOutput2Release, true);
    reg.register_by_name("sceAudio", "sceAudioOutput2Reserve", &sceAudioOutput2Reserve, true);
    reg.register_by_name("sceAudio", "sceAudioPollInputEnd", &sceAudioPollInputEnd, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingGetMode", &sceAudioRoutingGetMode, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingGetVolumeMode", &sceAudioRoutingGetVolumeMode, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingSetMode", &sceAudioRoutingSetMode, true);
    reg.register_by_name("sceAudio", "sceAudioRoutingSetVolumeMode", &sceAudioRoutingSetVolumeMode, true);
    reg.register_by_name("sceAudio", "sceAudioSetFrequency", &sceAudioSetFrequency, true);
    reg.register_by_name("sceAudio", "sceAudioSetVolumeOffset", &sceAudioSetVolumeOffset, true);
    reg.register_by_name("sceAudio", "sceAudioWaitInputEnd", &sceAudioWaitInputEnd, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingGetMode", &sceAudioRoutingGetMode, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingGetVolumeMode", &sceAudioRoutingGetVolumeMode, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingSetMode", &sceAudioRoutingSetMode, true);
    reg.register_by_name("sceAudioRouting", "sceAudioRoutingSetVolumeMode", &sceAudioRoutingSetVolumeMode, true);
}

} // namespace anypsp::prx
