#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <chrono>

namespace anypsp::prx {
namespace {

uint32_t g_buttons = 0;
uint8_t g_lx = 128;
uint8_t g_ly = 128;
uint32_t g_sampling_cycle = 0;
uint32_t g_sampling_mode = 0;
uint32_t g_idle_cancel_unpress = 0;
uint32_t g_idle_cancel_press = 0;

void write_ctrl_sample(CpuContext* ctx, uint32_t buttons) {
    if (ctx->mem != nullptr && ctx->r[4] != 0) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        const uint32_t ts = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now).count());
        ctx->mem->write_u32(ctx->r[4] + 0, ts);
        ctx->mem->write_u32(ctx->r[4] + 4, buttons);
        ctx->mem->write_u8(ctx->r[4] + 8, g_lx);
        ctx->mem->write_u8(ctx->r[4] + 9, g_ly);
    }
    ctx->r[2] = 1;
}

void sceCtrlSetSamplingCycle(CpuContext* ctx) {
    const uint32_t prev = g_sampling_cycle;
    g_sampling_cycle = ctx->r[4];
    ctx->r[2] = prev;
}
void sceCtrlGetSamplingCycle(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4]) ctx->mem->write_u32(ctx->r[4], g_sampling_cycle);
    ctx->r[2] = 0;
}
void sceCtrlSetSamplingMode(CpuContext* ctx) {
    const uint32_t prev = g_sampling_mode;
    g_sampling_mode = ctx->r[4];
    ctx->r[2] = prev;
}
void sceCtrlGetSamplingMode(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4]) ctx->mem->write_u32(ctx->r[4], g_sampling_mode);
    ctx->r[2] = 0;
}
void sceCtrlReadBufferPositive(CpuContext* ctx) {
    write_ctrl_sample(ctx, g_buttons);
    on_ctrl_poll_tick(ctx);
}
void sceCtrlReadBufferNegative(CpuContext* ctx) { write_ctrl_sample(ctx, ~g_buttons); }
void sceCtrlSetIdleCancelThreshold(CpuContext* ctx) {
    g_idle_cancel_unpress = ctx->r[4];
    g_idle_cancel_press = ctx->r[5];
    ctx->r[2] = 0;
}
void sceCtrlGetIdleCancelThreshold(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], g_idle_cancel_unpress);
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], g_idle_cancel_press);
    }
    ctx->r[2] = 0;
}
void sceCtrlReadLatch(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        // SceCtrlLatch: uiMake, uiBreak, uiPress, uiRelease
        ctx->mem->write_u32(ctx->r[4] + 0, 0);
        ctx->mem->write_u32(ctx->r[4] + 4, 0);
        ctx->mem->write_u32(ctx->r[4] + 8, g_buttons);
        ctx->mem->write_u32(ctx->r[4] + 12, 0);
    }
    ctx->r[2] = 1;
}

int32_t g_extra_samples = 0;
uint32_t g_button_intercept = 0;

void sceCtrlInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCtrlPeekLatch(CpuContext* ctx) { sceCtrlReadLatch(ctx); }
void sceCtrlReadBufferPositive2(CpuContext* ctx) { write_ctrl_sample(ctx, g_buttons); }
void sceCtrlPeekBufferPositive2(CpuContext* ctx) { write_ctrl_sample(ctx, g_buttons); }
void sceCtrlReadBufferNegative2(CpuContext* ctx) { write_ctrl_sample(ctx, ~g_buttons); }
void sceCtrlPeekBufferNegative2(CpuContext* ctx) { write_ctrl_sample(ctx, ~g_buttons); }
void sceCtrlClearRapidFire(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCtrlSetRapidFire(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCtrlGetSuspendingExtraSamples(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_extra_samples);
}
void sceCtrlSetSuspendingExtraSamples(CpuContext* ctx) {
    g_extra_samples = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceCtrlSetButtonIntercept(CpuContext* ctx) {
    const uint32_t prev = g_button_intercept;
    g_button_intercept = ctx->r[4];
    ctx->r[2] = prev;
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
    reg.register_by_name("sceCtrl", "sceCtrlGetSamplingCycle", &sceCtrlGetSamplingCycle, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetSamplingMode", &sceCtrlSetSamplingMode, true);
    reg.register_by_name("sceCtrl", "sceCtrlGetSamplingMode", &sceCtrlGetSamplingMode, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferPositive", &sceCtrlReadBufferPositive, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferPositive", &sceCtrlReadBufferPositive, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferNegative", &sceCtrlReadBufferNegative, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferNegative", &sceCtrlReadBufferNegative, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetIdleCancelThreshold", &sceCtrlSetIdleCancelThreshold, true);
    reg.register_by_name("sceCtrl", "sceCtrlGetIdleCancelThreshold", &sceCtrlGetIdleCancelThreshold, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadLatch", &sceCtrlReadLatch, true);
    reg.register_by_name("sceCtrl", "sceCtrlInit", &sceCtrlInit, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekLatch", &sceCtrlPeekLatch, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferPositive2", &sceCtrlReadBufferPositive2, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferPositive2", &sceCtrlPeekBufferPositive2, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferNegative2", &sceCtrlReadBufferNegative2, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferNegative2", &sceCtrlPeekBufferNegative2, true);
    reg.register_by_name("sceCtrl", "sceCtrlClearRapidFire", &sceCtrlClearRapidFire, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetRapidFire", &sceCtrlSetRapidFire, true);
    reg.register_by_name("sceCtrl", "sceCtrlGetSuspendingExtraSamples", &sceCtrlGetSuspendingExtraSamples, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetSuspendingExtraSamples", &sceCtrlSetSuspendingExtraSamples, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetButtonIntercept", &sceCtrlSetButtonIntercept, true);
}

} // namespace anypsp::prx
