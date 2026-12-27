#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <chrono>
#include <algorithm>
#include <deque>
#include <mutex>

namespace anypsp::prx {
namespace {

uint32_t g_buttons = 0;
uint8_t g_lx = 128;
uint8_t g_ly = 128;
uint32_t g_sampling_cycle = 0;
uint32_t g_sampling_mode = 0;
uint32_t g_idle_cancel_unpress = 0;
uint32_t g_idle_cancel_press = 0;
struct CtrlSample {
    uint32_t timestamp;
    uint32_t buttons;
    uint8_t lx;
    uint8_t ly;
};
std::mutex g_ctrl_mutex;
std::deque<CtrlSample> g_samples;
size_t g_unread = 0;
uint32_t g_latch_make = 0, g_latch_break = 0, g_latch_press = 0, g_latch_release = 0;
uint32_t g_latch_count = 0;

uint32_t ctrl_timestamp() {
    static const auto start = std::chrono::steady_clock::now();
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count());
}

// Host input changes are sampled immediately. Idle polls also produce a sample so
// a single-threaded guest can make progress without a separate input timer.
void sample_controller(uint32_t timestamp) {
    const uint32_t previous = g_samples.empty() ? 0 : g_samples.back().buttons;
    g_latch_make |= g_buttons & ~previous;
    g_latch_break |= previous & ~g_buttons;
    g_latch_press |= g_buttons;
    g_latch_release |= ~g_buttons;
    ++g_latch_count;
    g_samples.push_back({timestamp, g_buttons, static_cast<uint8_t>((g_sampling_mode & 1u) ? g_lx : 128),
                         static_cast<uint8_t>((g_sampling_mode & 1u) ? g_ly : 128)});
    if (g_samples.size() > 64) g_samples.pop_front();
    g_unread = std::min(g_unread + 1, g_samples.size());
}

void read_ctrl_samples(CpuContext* ctx, bool negative, bool peek) {
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (!ctx->mem || !ctx->r[4] || count < 0 || count > 64) {
        ctx->r[2] = 0x80000103u;
        return;
    }
    if (count == 0) { ctx->r[2] = 0; return; }
    try { (void)ctx->mem->host_ptr(ctx->r[4], static_cast<size_t>(count) * 16); }
    catch (const MemoryAccessError&) { ctx->r[2] = 0x80000103u; return; }
    std::lock_guard<std::mutex> lock(g_ctrl_mutex);
    const uint32_t now = ctrl_timestamp();
    const uint32_t period = g_sampling_cycle ? g_sampling_cycle : 16667u;
    if (g_samples.empty() || (!peek && !g_unread) || now - g_samples.back().timestamp >= period)
        sample_controller(now);
    const size_t n = std::min(static_cast<size_t>(count), peek ? g_samples.size() : g_unread);
    const size_t first = peek ? g_samples.size() - n : g_samples.size() - g_unread;
    for (size_t i = 0; i < n; ++i) {
        const auto& sample = g_samples[first + i];
        const uint32_t addr = ctx->r[4] + static_cast<uint32_t>(i * 16);
        const uint32_t zero[4]{};
        ctx->mem->write_block(addr, zero, sizeof(zero));
        ctx->mem->write_u32(addr, sample.timestamp);
        ctx->mem->write_u32(addr + 4, negative ? ~sample.buttons : sample.buttons);
        ctx->mem->write_u8(addr + 8, sample.lx);
        ctx->mem->write_u8(addr + 9, sample.ly);
    }
    if (!peek) g_unread -= n;
    ctx->r[2] = static_cast<uint32_t>(n);
}

void sceCtrlSetSamplingCycle(CpuContext* ctx) {
    std::lock_guard<std::mutex> lock(g_ctrl_mutex);
    if (ctx->r[4] != 0 && (ctx->r[4] < 5555 || ctx->r[4] > 20000)) {
        ctx->r[2] = 0x80000103u;
        return;
    }
    const uint32_t prev = g_sampling_cycle;
    g_sampling_cycle = ctx->r[4];
    ctx->r[2] = prev;
}
void sceCtrlGetSamplingCycle(CpuContext* ctx) {
    std::lock_guard<std::mutex> lock(g_ctrl_mutex);
    if (ctx->mem && ctx->r[4]) ctx->mem->write_u32(ctx->r[4], g_sampling_cycle);
    ctx->r[2] = 0;
}
void sceCtrlSetSamplingMode(CpuContext* ctx) {
    std::lock_guard<std::mutex> lock(g_ctrl_mutex);
    if (ctx->r[4] > 1) { ctx->r[2] = 0x80000103u; return; }
    const uint32_t prev = g_sampling_mode;
    g_sampling_mode = ctx->r[4];
    if (prev != g_sampling_mode) {
        sample_controller(ctrl_timestamp());
        g_unread = 0;
    }
    ctx->r[2] = prev;
}
void sceCtrlGetSamplingMode(CpuContext* ctx) {
    std::lock_guard<std::mutex> lock(g_ctrl_mutex);
    if (ctx->mem && ctx->r[4]) ctx->mem->write_u32(ctx->r[4], g_sampling_mode);
    ctx->r[2] = 0;
}
void sceCtrlReadBufferPositive(CpuContext* ctx) {
    read_ctrl_samples(ctx, false, false);
    on_ctrl_poll_tick(ctx);
}
void sceCtrlPeekBufferPositive(CpuContext* ctx) { read_ctrl_samples(ctx, false, true); }
void sceCtrlReadBufferNegative(CpuContext* ctx) { read_ctrl_samples(ctx, true, false); }
void sceCtrlPeekBufferNegative(CpuContext* ctx) { read_ctrl_samples(ctx, true, true); }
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
void read_ctrl_latch(CpuContext* ctx, bool peek) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0x80000103u; return; }
    try { (void)ctx->mem->host_ptr(ctx->r[4], 16); }
    catch (const MemoryAccessError&) { ctx->r[2] = 0x80000103u; return; }
    std::lock_guard<std::mutex> lock(g_ctrl_mutex);
    if (g_samples.empty()) sample_controller(ctrl_timestamp());
    ctx->mem->write_u32(ctx->r[4], g_latch_make);
    ctx->mem->write_u32(ctx->r[4] + 4, g_latch_break);
    ctx->mem->write_u32(ctx->r[4] + 8, g_latch_press);
    ctx->mem->write_u32(ctx->r[4] + 12, g_latch_release);
    ctx->r[2] = g_latch_count;
    if (!peek) g_latch_make = g_latch_break = g_latch_press = g_latch_release = g_latch_count = 0;
}
void sceCtrlReadLatch(CpuContext* ctx) { read_ctrl_latch(ctx, false); }

int32_t g_extra_samples = 0;
uint32_t g_button_intercept = 0;

void sceCtrlInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceCtrlPeekLatch(CpuContext* ctx) { read_ctrl_latch(ctx, true); }
void sceCtrlReadBufferPositive2(CpuContext* ctx) { read_ctrl_samples(ctx, false, false); }
void sceCtrlPeekBufferPositive2(CpuContext* ctx) { read_ctrl_samples(ctx, false, true); }
void sceCtrlReadBufferNegative2(CpuContext* ctx) { read_ctrl_samples(ctx, true, false); }
void sceCtrlPeekBufferNegative2(CpuContext* ctx) { read_ctrl_samples(ctx, true, true); }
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
void sceCtrlGetButtonIntercept(CpuContext* ctx) { ctx->r[2] = g_button_intercept; }

} // namespace

void set_ctrl_state(uint32_t buttons, uint8_t lx, uint8_t ly) {
    std::lock_guard<std::mutex> lock(g_ctrl_mutex);
    const bool changed = buttons != g_buttons || lx != g_lx || ly != g_ly;
    g_buttons = buttons;
    g_lx = lx;
    g_ly = ly;
    if (changed) sample_controller(ctrl_timestamp());
}

uint32_t get_ctrl_buttons() { std::lock_guard<std::mutex> lock(g_ctrl_mutex); return g_buttons; }

void register_sce_ctrl(nid::NidRegistry& reg) {
    reg.register_by_name("sceCtrl", "sceCtrlSetSamplingCycle", &sceCtrlSetSamplingCycle, true);
    reg.register_by_name("sceCtrl", "sceCtrlGetSamplingCycle", &sceCtrlGetSamplingCycle, true);
    reg.register_by_name("sceCtrl", "sceCtrlSetSamplingMode", &sceCtrlSetSamplingMode, true);
    reg.register_by_name("sceCtrl", "sceCtrlGetSamplingMode", &sceCtrlGetSamplingMode, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferPositive", &sceCtrlReadBufferPositive, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferPositive", &sceCtrlPeekBufferPositive, true);
    reg.register_by_name("sceCtrl", "sceCtrlReadBufferNegative", &sceCtrlReadBufferNegative, true);
    reg.register_by_name("sceCtrl", "sceCtrlPeekBufferNegative", &sceCtrlPeekBufferNegative, true);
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

void register_sce_ctrl_driver_exports(nid::NidRegistry& reg) {
    // PSPSDK src/ctrl/sceCtrl_driver.S exports. Register after the generic catalogs.
    struct DriverExport { uint32_t nid; const char* name; nid::NidHandler handler; };
    const DriverExport exports[] = {
        {0x3E65A0EAu, "sceCtrlInit", &sceCtrlInit},
        {0x6A2774F3u, "sceCtrlSetSamplingCycle", &sceCtrlSetSamplingCycle},
        {0x02BAAD91u, "sceCtrlGetSamplingCycle", &sceCtrlGetSamplingCycle},
        {0x1F4011E6u, "sceCtrlSetSamplingMode", &sceCtrlSetSamplingMode},
        {0xDA6B76A1u, "sceCtrlGetSamplingMode", &sceCtrlGetSamplingMode},
        {0x3A622550u, "sceCtrlPeekBufferPositive", &sceCtrlPeekBufferPositive},
        {0xC152080Au, "sceCtrlPeekBufferNegative", &sceCtrlPeekBufferNegative},
        {0x1F803938u, "sceCtrlReadBufferPositive", &sceCtrlReadBufferPositive},
        {0x60B81F86u, "sceCtrlReadBufferNegative", &sceCtrlReadBufferNegative},
        {0xB1D0E5CDu, "sceCtrlPeekLatch", &sceCtrlPeekLatch},
        {0x0B588501u, "sceCtrlReadLatch", &sceCtrlReadLatch},
        {0x348D99D4u, "sceCtrlSetSuspendingExtraSamples", &sceCtrlSetSuspendingExtraSamples},
        {0xAF5960F3u, "sceCtrlGetSuspendingExtraSamples", &sceCtrlGetSuspendingExtraSamples},
        {0x7CA723DCu, "sceCtrlSetButtonIntercept", &sceCtrlSetButtonIntercept},
        {0x5E77BC8Au, "sceCtrlGetButtonIntercept", &sceCtrlGetButtonIntercept},
        {0xA7144800u, "sceCtrlSetIdleCancelThreshold", &sceCtrlSetIdleCancelThreshold},
        {0x687660FAu, "sceCtrlGetIdleCancelThreshold", &sceCtrlGetIdleCancelThreshold},
    };
    for (const auto& entry : exports)
        reg.register_handler("sceCtrl_driver", entry.nid, entry.name, entry.handler, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceCtrl_driver", 0x4DE537E9u, "sceCtrlPeekBufferNegative2",
                         &sceCtrlPeekBufferNegative2, true);
    reg.register_handler("sceCtrl_driver", 0x52404C02u, "sceCtrlPeekBufferNegative2",
                         &sceCtrlPeekBufferNegative2, true);
    reg.register_handler("sceCtrl_driver", 0x6E552572u, "sceCtrlPeekBufferNegative2",
                         &sceCtrlPeekBufferNegative2, true);
    reg.register_handler("sceCtrl_driver", 0x18654FC0u, "sceCtrlPeekBufferPositive",
                         &sceCtrlPeekBufferPositive, true);
    reg.register_handler("sceCtrl_driver", 0x3CA6922Bu, "sceCtrlPeekBufferPositive",
                         &sceCtrlPeekBufferPositive, true);
    reg.register_handler("sceCtrl_driver", 0x10BBEABDu, "sceCtrlReadBufferNegative2",
                         &sceCtrlReadBufferNegative2, true);
    reg.register_handler("sceCtrl_driver", 0x4870C6AFu, "sceCtrlReadBufferNegative2",
                         &sceCtrlReadBufferNegative2, true);
    reg.register_handler("sceCtrl_driver", 0xF8508E92u, "sceCtrlReadBufferNegative2",
                         &sceCtrlReadBufferNegative2, true);
    reg.register_handler("sceCtrl_driver", 0x9F3038ACu, "sceCtrlReadBufferPositive",
                         &sceCtrlReadBufferPositive, true);
    reg.register_handler("sceCtrl_driver", 0xD073ECA4u, "sceCtrlReadBufferPositive",
                         &sceCtrlReadBufferPositive, true);
}

} // namespace anypsp::prx
