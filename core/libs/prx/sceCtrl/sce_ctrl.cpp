#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

namespace anypsp::prx {
namespace {

void sceCtrlSetSamplingCycle(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCtrlSetSamplingMode(CpuContext* ctx) { ctx->r[2] = 0; }

void sceCtrlReadBufferPositive(CpuContext* ctx) {
    if (ctx->mem != nullptr && ctx->r[4] != 0) {
        // SceCtrlData: 16 bytes (timestamp, buttons, lx, ly, reserved)
        ctx->mem->write_u32(ctx->r[4] + 0, 0);
        ctx->mem->write_u32(ctx->r[4] + 4, 0);
        ctx->mem->write_u8(ctx->r[4] + 8, 128);
        ctx->mem->write_u8(ctx->r[4] + 9, 128);
    }
    ctx->r[2] = 1;
}

} // namespace

void register_sce_ctrl(nid::NidRegistry& reg) {
    reg.register_by_name("sceCtrl", "sceCtrlSetSamplingCycle", &sceCtrlSetSamplingCycle, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetSamplingMode", &sceCtrlSetSamplingMode, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferPositive", &sceCtrlReadBufferPositive, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferPositive", &sceCtrlReadBufferPositive, true);
}

} // namespace anypsp::prx
