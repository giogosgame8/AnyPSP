#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

void sceMpegInitStub(CpuContext* ctx) { ctx->report_missing_nid("sceMpeg", 0x682A619Bu, "sceMpegInit"); }
void sceAtracGetAtracIDStub(CpuContext* ctx) { ctx->report_missing_nid("sceAtrac3plus", 0x7A20E7AFu, "sceAtracSetDataAndGetID"); }
void sceAudiocodecInitStub(CpuContext* ctx) { ctx->report_missing_nid("sceAudiocodec", 0x5B37EB1Du, "sceAudiocodecInit"); }

} // namespace

void register_sce_media(nid::NidRegistry& reg) {
    reg.register_by_name("sceMpeg", "sceMpegInit", &sceMpegInitStub, false);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetDataAndGetID", &sceAtracGetAtracIDStub, false);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecInit", &sceAudiocodecInitStub, false);
}

} // namespace anypsp::prx
