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
void sceAudioSRCChReserve(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioSRCChRelease(CpuContext* ctx) { ctx->r[2] = 0; }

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
    reg.register_by_name("sceAudio", "sceAudioSRCChReserve", &sceAudioSRCChReserve, true);
    reg.register_by_name("sceAudio", "sceAudioSRCChRelease", &sceAudioSRCChRelease, true);
}

} // namespace anypsp::prx
