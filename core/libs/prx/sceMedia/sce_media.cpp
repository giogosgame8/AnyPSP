#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

bool g_mpeg_initialized = false;
int32_t g_next_atrac_id = 0;

void sceMpegInit(CpuContext* ctx) {
    g_mpeg_initialized = true;
    ctx->r[2] = 0;
}

void sceAtracSetDataAndGetID(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_next_atrac_id++);
}

void sceAudiocodecInit(CpuContext* ctx) {
    ctx->r[2] = 0;
}

} // namespace

void register_sce_media(nid::NidRegistry& reg) {
    reg.register_by_name("sceMpeg", "sceMpegInit", &sceMpegInit, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetDataAndGetID", &sceAtracSetDataAndGetID, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecInit", &sceAudiocodecInit, true);
}

} // namespace anypsp::prx
