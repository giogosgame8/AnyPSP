#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

void sceAudioChReserve(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioChRelease(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudioOutputBlocking(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_audio(nid::NidRegistry& reg) {
    reg.register_by_name("sceAudio", "sceAudioChReserve", &sceAudioChReserve);
    reg.register_by_name("sceAudio", "sceAudioChRelease", &sceAudioChRelease);
    reg.register_by_name("sceAudio", "sceAudioOutputBlocking", &sceAudioOutputBlocking);
}

} // namespace anypsp::prx
