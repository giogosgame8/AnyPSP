#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/win32_window.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace anypsp::prx {
namespace {

DisplayState g_display;
NativeWindow* g_window = nullptr;
std::vector<uint32_t> g_present_buf;
std::string g_dump_ppm_path;
uint32_t g_dump_after_vblanks = 0;
uint32_t g_max_vblanks = 0;
bool g_dumped_frame = false;

uint32_t decode_fb_pixel(GuestMemory& mem, uint32_t byte_addr, int32_t fmt) {
    switch (fmt) {
    case 0: { // GU_PSM_5650
        const uint16_t p = mem.read_u16(byte_addr);
        const uint32_t r = ((p & 0x1Fu) * 255u) / 31u;
        const uint32_t g = (((p >> 5) & 0x3Fu) * 255u) / 63u;
        const uint32_t b = (((p >> 11) & 0x1Fu) * 255u) / 31u;
        return 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    case 1: { // GU_PSM_5551
        const uint16_t p = mem.read_u16(byte_addr);
        const uint32_t r = ((p & 0x1Fu) * 255u) / 31u;
        const uint32_t g = (((p >> 5) & 0x1Fu) * 255u) / 31u;
        const uint32_t b = (((p >> 10) & 0x1Fu) * 255u) / 31u;
        return 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    case 2: { // GU_PSM_4444
        const uint16_t p = mem.read_u16(byte_addr);
        const uint32_t r = (p & 0xFu) * 17u;
        const uint32_t g = ((p >> 4) & 0xFu) * 17u;
        const uint32_t b = ((p >> 8) & 0xFu) * 17u;
        return 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    default: // GU_PSM_8888
        return mem.read_u32(byte_addr) | 0xFF000000u;
    }
}

void present_current_frame(CpuContext* ctx) {
    if (!g_window || !g_window->is_open() || !ctx || !ctx->mem) return;
    const uint32_t w = static_cast<uint32_t>(std::max(1, g_display.width));
    const uint32_t h = static_cast<uint32_t>(std::max(1, g_display.height));
    const uint32_t stride = static_cast<uint32_t>(std::max(g_display.buffer_width, g_display.width));
    const uint32_t bpp = (g_display.pixel_format == 3) ? 4u : 2u;
    g_present_buf.resize(static_cast<size_t>(w) * h);
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t row_addr = g_display.fb_addr + y * stride * bpp;
        for (uint32_t x = 0; x < w; ++x) {
            g_present_buf[static_cast<size_t>(y) * w + x] =
                decode_fb_pixel(*ctx->mem, row_addr + x * bpp, g_display.pixel_format);
        }
    }
    g_window->present_rgba(g_present_buf.data(), w, h);
    if (!g_window->pump_events()) {
        ctx->halted = true;
    } else {
        set_ctrl_state(g_window->psp_buttons());
    }
}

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
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX] sceDisplaySetFrameBuf(fb=0x%08X, bufW=%d, fmt=%d, sync=%d)\n",
                     g_display.fb_addr, g_display.buffer_width, g_display.pixel_format, g_display.sync);
    }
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

void dump_frame_to_ppm(CpuContext* ctx) {
    if (g_dump_ppm_path.empty() || g_dumped_frame || !ctx || !ctx->mem) return;
    const uint32_t w = static_cast<uint32_t>(std::max(1, g_display.width));
    const uint32_t h = static_cast<uint32_t>(std::max(1, g_display.height));
    const uint32_t stride = static_cast<uint32_t>(std::max(g_display.buffer_width, g_display.width));
    const uint32_t bpp = (g_display.pixel_format == 3) ? 4u : 2u;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3u);
    uint64_t nonzero = 0;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t row_addr = g_display.fb_addr + y * stride * bpp;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t p = decode_fb_pixel(*ctx->mem, row_addr + x * bpp, g_display.pixel_format);
            const uint8_t b = static_cast<uint8_t>((p >> 16) & 0xFFu);
            const uint8_t g = static_cast<uint8_t>((p >> 8) & 0xFFu);
            const uint8_t r = static_cast<uint8_t>(p & 0xFFu);
            if ((r | g | b) != 0) ++nonzero;
            const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
            rgb[idx + 0] = r;
            rgb[idx + 1] = g;
            rgb[idx + 2] = b;
        }
    }
    if (FILE* f = std::fopen(g_dump_ppm_path.c_str(), "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", w, h);
        std::fwrite(rgb.data(), 1, rgb.size(), f);
        std::fclose(f);
        std::fprintf(stderr, "[AnyPSP] Dumped frame %ux%u (fmt=%d fb=0x%08X nonzero=%llu) -> %s\n",
                     w, h, g_display.pixel_format, g_display.fb_addr,
                     static_cast<unsigned long long>(nonzero), g_dump_ppm_path.c_str());
    }
    g_dumped_frame = true;
}

void sceDisplayWaitVblankStart(CpuContext* ctx) {
    ++g_display.vblank_count;
    present_current_frame(ctx);
    if (!g_dump_ppm_path.empty() && !g_dumped_frame && g_display.vblank_count >= g_dump_after_vblanks) {
        dump_frame_to_ppm(ctx);
    }
    if (g_max_vblanks > 0 && g_display.vblank_count >= g_max_vblanks) {
        ctx->halted = true;
        std::fflush(nullptr);
        std::exit(0);
    }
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
    set_display_brightness(static_cast<int32_t>(ctx->r[4]));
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
int32_t get_display_brightness() { return g_brightness_level; }
void set_display_brightness(int32_t percent) { g_brightness_level = std::clamp(percent, 0, 100); }
void set_display_window(NativeWindow* window) { g_window = window; }
void set_display_dump_config(const char* ppm_path, uint32_t after_vblanks, uint32_t max_vblanks) {
    g_dump_ppm_path = ppm_path ? ppm_path : "";
    g_dump_after_vblanks = after_vblanks;
    g_max_vblanks = max_vblanks;
    g_dumped_frame = false;
}

void on_ctrl_poll_tick(CpuContext* ctx) {
    if (g_dump_ppm_path.empty() && g_max_vblanks == 0) return;
    if (g_display.vblank_count > 0) return; // app uses real vblanks
    static uint32_t g_ctrl_polls = 0;
    ++g_ctrl_polls;
    const uint32_t target = (g_max_vblanks > 0) ? g_max_vblanks : g_dump_after_vblanks;
    if (g_ctrl_polls >= std::max<uint32_t>(16u, target)) {
        present_current_frame(ctx);
        if (!g_dump_ppm_path.empty() && !g_dumped_frame) {
            dump_frame_to_ppm(ctx);
        }
        if (g_max_vblanks > 0) {
            ctx->halted = true;
            std::fflush(nullptr);
            std::exit(0);
        }
    }
}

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
