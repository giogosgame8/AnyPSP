#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {


// sceVaudio
void sceVaudioOutputBlocking(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioChReserve(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioChRelease(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioSetEffectType(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioSetAlcMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceVaudioChReserveBuffering(CpuContext* ctx) { ctx->r[2] = 0; }



} // namespace

void register_sce_extra(nid::NidRegistry& reg) {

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
