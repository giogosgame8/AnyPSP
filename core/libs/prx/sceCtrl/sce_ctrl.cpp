#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <chrono>

namespace anypsp::prx {
namespace {

uint32_t g_buttons = 0;
uint8_t g_lx = 128;
uint8_t g_ly = 128;

void sceCtrlSetSamplingCycle(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCtrlSetSamplingMode(CpuContext* ctx) { ctx->r[2] = 0; }

void sceCtrlReadBufferPositive(CpuContext* ctx) {
    if (ctx->mem != nullptr && ctx->r[4] != 0) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        const uint32_t ts = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now).count());
        ctx->mem->write_u32(ctx->r[4] + 0, ts);
        ctx->mem->write_u32(ctx->r[4] + 4, g_buttons);
        ctx->mem->write_u8(ctx->r[4] + 8, g_lx);
        ctx->mem->write_u8(ctx->r[4] + 9, g_ly);
    }
    ctx->r[2] = 1;
}

} // namespace

void set_ctrl_state(uint32_t buttons, uint8_t lx, uint8_t ly) {
    g_buttons = buttons;
    g_lx = lx;
    g_ly = ly;
}

uint32_t get_ctrl_buttons() { return g_buttons; }

void register_sce_ctrl(nid::NidRegistry& reg) {
    reg.register_by_name("sceCtrl", "sceCtrlSetSamplingCycle", &sceCtrlSetSamplingCycle, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetSamplingMode", &sceCtrlSetSamplingMode, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferPositive", &sceCtrlReadBufferPositive, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferPositive", &sceCtrlReadBufferPositive, true);
}

} // namespace anypsp::prx
