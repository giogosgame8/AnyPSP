#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

namespace anypsp::prx {
namespace {

DisplayState g_display;

void sceDisplaySetMode(CpuContext* ctx) {
    g_display.mode = static_cast<int32_t>(ctx->r[4]);
    g_display.width = static_cast<int32_t>(ctx->r[5]);
    g_display.height = static_cast<int32_t>(ctx->r[6]);
    ctx->r[2] = 0;
}

void sceDisplayGetMode(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(g_display.mode));
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(g_display.width));
        if (ctx->r[6]) ctx->mem->write_u32(ctx->r[6], static_cast<uint32_t>(g_display.height));
    }
    ctx->r[2] = 0;
}

void sceDisplaySetFrameBuf(CpuContext* ctx) {
    g_display.fb_addr = ctx->r[4];
    g_display.buffer_width = static_cast<int32_t>(ctx->r[5]);
    g_display.pixel_format = static_cast<int32_t>(ctx->r[6]);
    g_display.sync = static_cast<int32_t>(ctx->r[7]);
    ctx->r[2] = 0;
}

void sceDisplayGetFrameBuf(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], g_display.fb_addr);
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(g_display.buffer_width));
        if (ctx->r[6]) ctx->mem->write_u32(ctx->r[6], static_cast<uint32_t>(g_display.pixel_format));
    }
    ctx->r[2] = 0;
}

void sceDisplayWaitVblankStart(CpuContext* ctx) {
    ++g_display.vblank_count;
    ctx->r[2] = 0;
}

void sceDisplayGetCurrentHcount(CpuContext* ctx) {
    ctx->r[2] = g_display.vblank_count * 286u;
}

void sceDisplayGetVcount(CpuContext* ctx) { ctx->r[2] = g_display.vblank_count; }
void sceDisplayIsVblank(CpuContext* ctx) { ctx->r[2] = 1; }
void sceDisplayGetAccumulatedHcount(CpuContext* ctx) {
    ctx->r[2] = g_display.vblank_count * 286u;
}
void sceDisplayGetFramePerSec(CpuContext* ctx) { ctx->f[0] = 59.94f; ctx->r[2] = 0; }
void sceDisplayIsForeground(CpuContext* ctx) { ctx->r[2] = 1; }

int32_t g_hcount_adjust = 0;
int32_t g_brightness_level = 100;
int32_t g_resume_mode = 0;
int32_t g_hold_mode = 0;

void sceDisplayAdjustAccumulatedHcount(CpuContext* ctx) {
    g_hcount_adjust = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceDisplayGetBrightness(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(g_brightness_level));
    }
    ctx->r[2] = 0;
}
void sceDisplaySetBrightness(CpuContext* ctx) {
    g_brightness_level = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceDisplayGetResumeMode(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(g_resume_mode));
    }
    ctx->r[2] = 0;
}
void sceDisplaySetResumeMode(CpuContext* ctx) {
    g_resume_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceDisplaySetHoldMode(CpuContext* ctx) {
    g_hold_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceDisplayIsVsync(CpuContext* ctx) { ctx->r[2] = 1; }
void sceDisplayWaitVblankStartMulti(CpuContext* ctx) {
    const uint32_t count = ctx->r[4] > 0 ? ctx->r[4] : 1u;
    g_display.vblank_count += count;
    ctx->r[2] = 0;
}
void sceDisplayWaitVblankStartMultiCB(CpuContext* ctx) { sceDisplayWaitVblankStartMulti(ctx); }

} // namespace

const DisplayState& get_display_state() { return g_display; }

void register_sce_display(nid::NidRegistry& reg) {
    reg.register_by_name("sceDisplay", "sceDisplaySetMode", &sceDisplaySetMode, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetMode", &sceDisplayGetMode, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetFrameBuf", &sceDisplaySetFrameBuf, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetFrameBuf", &sceDisplayGetFrameBuf, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblank", &sceDisplayWaitVblankStart, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankCB", &sceDisplayWaitVblankStart, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStart", &sceDisplayWaitVblankStart, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStartCB", &sceDisplayWaitVblankStart, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetCurrentHcount", &sceDisplayGetCurrentHcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetVcount", &sceDisplayGetVcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayIsVblank", &sceDisplayIsVblank, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetAccumulatedHcount", &sceDisplayGetAccumulatedHcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetFramePerSec", &sceDisplayGetFramePerSec, true);
    reg.register_by_name("sceDisplay", "sceDisplayIsForeground", &sceDisplayIsForeground, true);
    reg.register_by_name("sceDisplay", "sceDisplayAdjustAccumulatedHcount", &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetBrightness", &sceDisplayGetBrightness, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetBrightness", &sceDisplaySetBrightness, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetResumeMode", &sceDisplayGetResumeMode, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetResumeMode", &sceDisplaySetResumeMode, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetHoldMode", &sceDisplaySetHoldMode, true);
    reg.register_by_name("sceDisplay", "sceDisplayIsVsync", &sceDisplayIsVsync, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStartMulti", &sceDisplayWaitVblankStartMulti, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStartMultiCB", &sceDisplayWaitVblankStartMultiCB, true);
}

} // namespace anypsp::prx
