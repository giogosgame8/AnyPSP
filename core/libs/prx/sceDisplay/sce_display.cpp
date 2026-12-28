#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/win32_window.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace anypsp::prx {
namespace {

DisplayState g_display;
bool g_display_enabled = true;
int32_t g_hold_mode = 0;
uint32_t g_hcount_adjust = 0;

// Interpolate within the virtual frame so polling loops can observe both phases
// even when the guest never calls WaitVblankStart. Explicit waits still drive Vcount.
using ScanClock = std::chrono::steady_clock;
auto g_blank_start = ScanClock::now();
constexpr uint32_t kLines = 286;
constexpr uint32_t kVisibleLines = 272;
uint32_t current_line() {
    using Lines = std::chrono::duration<int64_t, std::ratio<1001, 60000 * kLines>>;
    const auto lines = std::chrono::duration_cast<Lines>(ScanClock::now() - g_blank_start);
    return static_cast<uint32_t>((lines.count() + kVisibleLines) % kLines);
}

bool g_pseudo_vsync = false;
void sceDisplaySetPseudoVsync(CpuContext* ctx) {
    g_pseudo_vsync = ctx->r[4] != 0;
    ctx->r[2] = 0;
}
void sceDisplayIsPseudoField(CpuContext* ctx) {
    ctx->r[2] = g_pseudo_vsync && (g_display.vblank_count & 1u);
}
void sceDisplayGetForegroundLevel(CpuContext* ctx) {
    ctx->r[2] = g_display_enabled && !g_hold_mode;
}
void sceDisplayGetVblankRest(CpuContext* ctx) {
    const auto line = current_line();
    // Remaining microseconds in the current blanking interval.
    ctx->r[2] = line < kVisibleLines ? 0 : ((kLines - line) * 1001000u) / (60u * kLines);
}

void sceDisplayEnable(CpuContext* ctx) {
    g_display_enabled = true;
    ctx->r[2] = 0;
}
void sceDisplayDisable(CpuContext* ctx) {
    g_display_enabled = false;
    ctx->r[2] = 0;
}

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

void draw_frame(CpuContext* ctx) {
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
}

void present_current_frame(CpuContext* ctx) {
    if (!g_window || !g_window->is_open() || !ctx || !ctx->mem)
        return;
    if (g_display_enabled && !g_hold_mode)
        draw_frame(ctx);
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

void vblank_reached(CpuContext* ctx);

/// Advances the vblank counter to match elapsed time, so programs that flip or
/// poll without waiting for vblank still see it move and still get presented.
void catch_up_vblanks(CpuContext* ctx) {
    if (!guest_runtime_active()) return;
    constexpr auto kPeriod = std::chrono::microseconds(16683);
    const auto elapsed = ScanClock::now() - g_blank_start;
    if (elapsed < kPeriod) return;
    const auto missed = elapsed / kPeriod;
    g_display.vblank_count += static_cast<uint32_t>(missed - 1);
    g_blank_start = ScanClock::now(); // handlers may look at the display clock
    vblank_reached(ctx);
    g_blank_start = ScanClock::now() - (elapsed - missed * kPeriod);
}

void sceDisplaySetFrameBuf(CpuContext* ctx) {
    catch_up_vblanks(ctx);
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
    // Let other guest threads run until the next 59.94 Hz vblank. Threads that
    // wait for the same vblank share it: only the first one advances the count.
    const uint32_t waited_for = g_display.vblank_count;
    const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(
        g_blank_start + std::chrono::microseconds(16683) - ScanClock::now());
    const uint64_t delay = remaining.count() > 0 ? static_cast<uint64_t>(remaining.count()) : 0u;
    if (guest_delay_us(ctx, delay) && g_display.vblank_count != waited_for) {
        ctx->r[2] = 0;
        return;
    }
    vblank_reached(ctx);
    ctx->r[2] = 0;
}

void vblank_reached(CpuContext* ctx) {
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
    g_blank_start = ScanClock::now();
    if (guest_runtime_active()) raise_sub_interrupts(ctx, kVblankInterrupt);
}

void sceDisplayGetCurrentHcount(CpuContext* ctx) {
    ctx->r[2] = current_line();
}

void sceDisplayGetVcount(CpuContext* ctx) {
    catch_up_vblanks(ctx);
    ctx->r[2] = g_display.vblank_count;
}
void sceDisplayIsVblank(CpuContext* ctx) {
    ctx->r[2] = current_line() >= kVisibleLines;
}
void sceDisplayGetAccumulatedHcount(CpuContext* ctx) {
    ctx->r[2] = g_display.vblank_count * kLines + g_hcount_adjust;
}
void sceDisplayGetFramePerSec(CpuContext* ctx) { ctx->f[0] = 59.94f; ctx->r[2] = 0; }
void sceDisplayIsForeground(CpuContext* ctx) {
    ctx->r[2] = g_display_enabled;
}

int32_t g_brightness_level = 100;
int32_t g_resume_mode = 0;

void sceDisplayAdjustAccumulatedHcount(CpuContext* ctx) {
    g_hcount_adjust += ctx->r[4];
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
void sceDisplayIsVsync(CpuContext* ctx) {
    sceDisplayIsVblank(ctx);
}
void sceDisplayWaitVblankStartMulti(CpuContext* ctx) {
    const uint32_t count = ctx->r[4] > 0 ? ctx->r[4] : 1u;
    if (guest_runtime_active()) {
        for (uint32_t i = 0; i < count; ++i) sceDisplayWaitVblankStart(ctx);
        return;
    }
    g_display.vblank_count += count;
    g_blank_start = ScanClock::now();
    ctx->r[2] = 0;
}
void sceDisplayWaitVblankStartMultiCB(CpuContext* ctx) { sceDisplayWaitVblankStartMulti(ctx); }

} // namespace

void service_vblanks(CpuContext* ctx) { catch_up_vblanks(ctx); }
uint64_t us_until_vblank() {
    const auto left = std::chrono::duration_cast<std::chrono::microseconds>(
        g_blank_start + std::chrono::microseconds(16683) - ScanClock::now());
    return left.count() > 0 ? static_cast<uint64_t>(left.count()) : 0u;
}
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
    if (guest_runtime_active()) {
        catch_up_vblanks(ctx); // keeps input and the window alive without vsync waits
        return;
    }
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
    reg.register_handler("sceDisplay", 0x69B53541u, "sceDisplayGetVblankRest",
                         &sceDisplayGetVblankRest, true);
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

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceDisplay_driver", 0x2F4E7DF1u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x575B0CC5u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x9DCC52A9u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xAB7A86FFu, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xF7774813u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x090EA0E9u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x289E3C95u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x2A1826A2u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x33B620AFu, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x492F1836u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x681EE6A7u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xD4EF6579u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x117C3E2Cu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x26FAB0BBu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x432D133Fu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xA20A245Eu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xA70E2B3Cu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xB19B0DC2u, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xC3B837E6u, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x2F06E30Bu, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x55ABAE06u, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x7A3E7402u, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xBBC7D1BEu, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xD9E92E8Bu, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x1A1A282Fu, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x3A5621E0u, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x43BA0974u, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x8252BD8Au, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x84382BBDu, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x1C6135B2u, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0x1C93147Au, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0x7448FC95u, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0xA87F508Du, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0xD428C253u, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0x08A10838u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x64EE9BF2u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x77C32A60u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xA9ABB1F3u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xD8D2FD35u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x0D3248C1u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0x6ED9CDA2u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0x834E1E75u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0xD41F8847u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0xF698156Cu, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0x29A9BA8Eu, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xC7449A61u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xE1B2D7D3u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xFA4AE329u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xFAFF79B3u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x21F912F4u, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x34E00E94u, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x543B7FBCu, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x82DE8125u, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0xFE630CDBu, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x181BD8B4u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0x2D859B86u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0x4E57C019u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0xB550528Bu, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0xBE113A99u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0x1FE44ED4u, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0x59456A3Eu, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0xA71B480Au, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0xBB8FD5C9u, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0xC60BC112u, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0x25E5D20Cu, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x4E6526A4u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x53B15CE0u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x800E01C6u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0xA1431AE2u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x3EBB7138u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x5E55F138u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x60112E07u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x89FD2128u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0xD8C3A433u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0xFF5A5D52u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x041D4C9Eu, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x37533141u, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xA231DB56u, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xBA0BDA3Du, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xCC3F5ECBu, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x3E6CDD52u, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x73CA5F45u, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x92C26DAFu, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x9998581Au, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0xC7161CF7u, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x234D3818u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x3DABE438u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x84793E73u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xAAC50D73u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xDAB3B3ADu, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x072413AEu, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x4E279920u, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xB6C8FD75u, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xECFADEABu, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xFBDA7A1Eu, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x01BC0BC1u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x0DC95FF8u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x770DF790u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xA10EABE8u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xFE14E0D7u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x2B4FF881u, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x2C21C28Eu, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x61CEBA97u, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x63CA4B93u, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xC30D327Du, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x0F82D90Au, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x19D6669Au, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x3E4B1B28u, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xAEF4D2C8u, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xE2D3104Eu, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStart, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceDisplay_driver", "sceDisplayAdjustAccumulatedHcount",
                          &sceDisplayAdjustAccumulatedHcount,
                          {0xA86C2E86u, 0xD0AF0979u, 0xE727AFDAu});
    reg.register_variants("sceDisplay_driver", "sceDisplayDisable", &sceDisplayDisable,
                          {0x1A4E0C25u, 0x32B67781u, 0xDB98F049u});
    reg.register_variants("sceDisplay_driver", "sceDisplayEnable", &sceDisplayEnable,
                          {0x7E67BFCFu, 0x946155FDu, 0xEB6C2BA3u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetAccumulatedHcount",
                          &sceDisplayGetAccumulatedHcount, {0x34662DEAu, 0xA99B94A3u, 0xCAC9C43Du});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetBrightness", &sceDisplayGetBrightness,
                          {0x14C854AAu, 0x1CB8CB47u, 0xB0B1C399u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetCurrentHcount",
                          &sceDisplayGetCurrentHcount, {0x51CE9C76u, 0x689C0CC2u, 0xDB559C60u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetForegroundLevel",
                          &sceDisplayGetForegroundLevel,
                          {0x45FC50F8u, 0x4E7E51FCu, 0x4F57737Au, 0x5118C462u, 0x8059136Au,
                           0x968BC266u, 0xAC14F1FFu, 0xC167F967u, 0xC1BEE043u, 0xF3C6C317u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetFrameBuf", &sceDisplayGetFrameBuf,
                          {0x3749CDA0u, 0xC28EFAA7u, 0xE56B11BAu});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetFramePerSec",
                          &sceDisplayGetFramePerSec, {0x13AA96B7u, 0x1EF4432Au, 0x4D1414AFu});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetResumeMode", &sceDisplayGetResumeMode,
                          {0x17998022u, 0x4BE9B40Bu, 0xC3C340AFu});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetVblankRest", &sceDisplayGetVblankRest,
                          {0x2F701A85u, 0x3737A23Bu, 0x3F945436u, 0x4DF74B6Eu, 0x93596B96u,
                           0x93CA8A9Bu, 0xB19F6AD7u, 0xE7397E7Au, 0xEA1852F2u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetVcount", &sceDisplayGetVcount,
                          {0x34C316C4u, 0x8ECE75CDu, 0xE8466BC2u});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsForeground", &sceDisplayIsForeground,
                          {0x044FF282u, 0x2D634972u, 0x6668FCDFu});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsPseudoField", &sceDisplayIsPseudoField,
                          {0x0B2CB2A3u, 0x28B0525Eu, 0x2DFD5B55u, 0x34516323u, 0x615B3FDFu,
                           0x8003EB9Du, 0x823F72B2u, 0x92C8F8B7u, 0xEBAB853Eu, 0xEE7FEFBEu});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsVblank", &sceDisplayIsVblank,
                          {0x760DBE90u, 0x8BE19BF8u, 0xE18FD694u});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsVsync", &sceDisplayIsVsync,
                          {0x4B213264u, 0xA26AAF53u, 0xD7027B58u});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetBrightness", &sceDisplaySetBrightness,
                          {0x1380A62Eu, 0x267BF9F7u, 0x776ADFDBu});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetFrameBuf", &sceDisplaySetFrameBuf,
                          {0x3E954D17u, 0x4AB7497Fu, 0xCFB91094u});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetHoldMode", &sceDisplaySetHoldMode,
                          {0x2E6AA0ABu, 0x906281D5u, 0xB0D487B3u});
    reg.register_variants(
        "sceDisplay_driver", "sceDisplaySetPseudoVsync", &sceDisplaySetPseudoVsync,
        {0x10B1710Bu, 0x2960A167u, 0x3A0E2277u, 0xA44B9FFCu, 0xAE0E8972u, 0xCB034E7Du,
         0xE97E9718u});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetResumeMode", &sceDisplaySetResumeMode,
                          {0x9555B7DAu, 0xE1AEC441u, 0xE4AB9AB5u});
    reg.register_variants("sceVshBridge", "vshDisplayIsPseudoField", &sceDisplayIsPseudoField,
                          {0x0CC334ADu, 0x172C990Eu, 0x200330F1u, 0x420E0F9Au, 0x58262F32u,
                           0x5B323D8Bu, 0x65692F57u, 0x6DDF0045u, 0xA6F9D9A6u, 0xBA75FF3Fu});
    reg.register_variants("sceVshBridge", "vshDisplaySetHoldMode", &sceDisplaySetHoldMode,
                          {0x07BF376Fu, 0x0E10922Au, 0x2027E829u, 0x5A491347u, 0x6DBC2EB7u,
                           0x77E6E39Au, 0x7B85B850u, 0x7D1C13B5u, 0x985568E8u, 0xE8DD6140u});
    reg.register_variants("sceVshBridge", "vshDisplaySetMode", &sceDisplaySetMode,
                          {0x243B7C57u, 0x49681407u, 0x5D307BD9u, 0x6A5AD13Bu, 0x7BA977D1u,
                           0x84A4738Eu, 0xB3E8E4EBu, 0xC1B2013Du, 0xF702FC07u, 0xF7B64D82u});
    reg.register_variants("sceVshBridge", "vshDisplaySetPseudoVsync", &sceDisplaySetPseudoVsync,
                          {0x17A5DEFCu, 0x1B0EBBD9u, 0x21EAE798u, 0x223840C5u, 0x22971D45u,
                           0x29B895D2u, 0x787A8BCDu, 0xA6A8B89Bu, 0xAE743835u, 0xDFB85AB2u});
}

} // namespace anypsp::prx
