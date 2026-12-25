#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

uint32_t g_vblank_count = 0;

void sceDisplaySetMode(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceDisplaySetFrameBuf(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceDisplayWaitVblankStart(CpuContext* ctx) {
    ++g_vblank_count;
    ctx->r[2] = 0;
}

void sceDisplayGetCurrentHcount(CpuContext* ctx) {
    ctx->r[2] = g_vblank_count * 286u;
}

} // namespace

void register_sce_display(nid::NidRegistry& reg) {
    reg.register_by_name("sceDisplay", "sceDisplaySetMode", &sceDisplaySetMode, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetFrameBuf", &sceDisplaySetFrameBuf, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStart", &sceDisplayWaitVblankStart, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetCurrentHcount", &sceDisplayGetCurrentHcount, true);
}

} // namespace anypsp::prx
