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
void sceCtrlReadLatch(CpuContext* ctx) {
    on_ctrl_poll_tick(ctx);
    read_ctrl_latch(ctx, false);
}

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

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceCtrl_driver", "sceCtrlGetButtonIntercept", &sceCtrlGetButtonIntercept,
                          {0x063D8197u, 0x09236627u, 0x33AB5BDBu, 0x6136E0EEu, 0xC2D874D7u,
                           0xD119E479u, 0xDB3CD94Cu, 0xE3870772u});
    reg.register_variants("sceCtrl_driver", "sceCtrlGetIdleCancelThreshold",
                          &sceCtrlGetIdleCancelThreshold,
                          {0x390D1A49u, 0x82EA38BCu, 0x9A77FAE5u, 0xB88D61F5u, 0xD0EBBD96u,
                           0xD821DF71u, 0xE3F78BF9u, 0xF3630971u});
    reg.register_variants("sceCtrl_driver", "sceCtrlGetSamplingCycle", &sceCtrlGetSamplingCycle,
                          {0x4E972A76u, 0x74EC15B5u, 0x8FE1D531u, 0xA0390EE8u, 0xD53B2287u,
                           0xE1BDEAFEu, 0xE38FAADAu, 0xFE15E7BAu});
    reg.register_variants("sceCtrl_driver", "sceCtrlGetSamplingMode", &sceCtrlGetSamplingMode,
                          {0x27FDCC55u, 0x410833B7u, 0x4CEB8CC4u, 0x6D4BEA72u, 0x879E0B76u,
                           0xC432938Au, 0xC44ED01Bu, 0xD7F23B0Bu});
    reg.register_variants("sceCtrl_driver", "sceCtrlGetSuspendingExtraSamples",
                          &sceCtrlGetSuspendingExtraSamples,
                          {0x2159E716u, 0x46C2F764u, 0x525D27ACu, 0x6CDA528Cu, 0xBCE989DDu,
                           0xD2EC6240u, 0xEF6E93C4u, 0xFDDEF6C8u});
    reg.register_variants("sceCtrl_driver", "sceCtrlPeekBufferNegative", &sceCtrlPeekBufferNegative,
                          {0x02DD57CFu, 0x22E8F160u, 0x2468E1F3u, 0x5E774B29u, 0x6D59F7C6u,
                           0x8182D8A0u, 0xCC2D8C39u, 0xDDD34FB2u});
    reg.register_variants(
        "sceCtrl_driver", "sceCtrlPeekBufferPositive", &sceCtrlPeekBufferPositive,
        {0x4D4F6778u, 0x591B3F36u, 0x6B247CCEu, 0x73167FA0u, 0xC4AAD55Fu, 0xD65D4E9Au});
    reg.register_variants("sceCtrl_driver", "sceCtrlPeekLatch", &sceCtrlPeekLatch,
                          {0x05FEDF78u, 0x4281FFBAu, 0x655A18BEu, 0x6574DC7Cu, 0x6EABD658u,
                           0x8440BBFAu, 0xA9ECA14Eu, 0xEA6EDF43u});
    reg.register_variants("sceCtrl_driver", "sceCtrlReadBufferNegative", &sceCtrlReadBufferNegative,
                          {0x5E758582u, 0xA7A89B5Fu, 0xAEDB3C0Du, 0xC0870C3Cu, 0xD1C22195u,
                           0xEB5F1D7Au, 0xF54317C4u, 0xFF847C31u});
    reg.register_variants(
        "sceCtrl_driver", "sceCtrlReadBufferPositive", &sceCtrlReadBufferPositive,
        {0x454455ACu, 0x670447FAu, 0x8811A4C5u, 0x919215D7u, 0xAD0510F6u, 0xBA664B5Eu});
    reg.register_variants("sceCtrl_driver", "sceCtrlReadLatch", &sceCtrlReadLatch,
                          {0x336402C3u, 0x5068A531u, 0x7DF19E59u, 0x821F0F79u, 0xA2F57E56u,
                           0xB94FDBB5u, 0xD883CAF9u, 0xDE5A92FEu});
    reg.register_variants("sceCtrl_driver", "sceCtrlSetButtonIntercept", &sceCtrlSetButtonIntercept,
                          {0x23F7B668u, 0x270345D5u, 0x29A5082Cu, 0x5B15473Cu, 0xC24FF87Au,
                           0xDB6F93CBu, 0xDEB5B38Au, 0xF3132A07u});
    reg.register_variants("sceCtrl_driver", "sceCtrlSetIdleCancelThreshold",
                          &sceCtrlSetIdleCancelThreshold,
                          {0x03A81798u, 0x32999159u, 0x35B0900Du, 0x41C2182Bu, 0x50B54185u,
                           0x6F3B46FBu, 0x7E5029E2u, 0x84CEAE74u});
    reg.register_variants("sceCtrl_driver", "sceCtrlSetSamplingCycle", &sceCtrlSetSamplingCycle,
                          {0x13C3008Du, 0x1566C499u, 0x31EEA2AFu, 0x6D74BF08u, 0x855C255Du,
                           0x8AAECD34u, 0xA69EC68Fu, 0xE4758982u});
    reg.register_variants("sceCtrl_driver", "sceCtrlSetSamplingMode", &sceCtrlSetSamplingMode,
                          {0x262DD0DCu, 0x28E71A16u, 0x6CB49301u, 0x734DA399u, 0x87B0677Du,
                           0x9A0923A5u, 0xFDD3101Bu, 0xFE76947Fu});
    reg.register_variants("sceCtrl_driver", "sceCtrlSetSuspendingExtraSamples",
                          &sceCtrlSetSuspendingExtraSamples,
                          {0x189BA4F3u, 0x23A99CBFu, 0x37B6B9E9u, 0x53E67075u, 0xB7D6332Bu,
                           0xDCD38F30u, 0xDFDEC8DEu, 0xE5452A46u});
    reg.register_variants("sceVshBridge", "vshCtrlGetSamplingMode", &sceCtrlGetSamplingMode,
                          {0x0CC20004u, 0x1886B905u, 0x214D3D0Au, 0x3A4BF6B5u, 0x5D0964B0u,
                           0x6311812Eu, 0x7EB0BE48u, 0x934E0FAFu, 0xA9574AF7u, 0xCD1A2C46u});
    reg.register_variants("sceVshBridge", "vshCtrlSetSamplingMode", &sceCtrlSetSamplingMode,
                          {0x3007DFB3u, 0x3A7DAD8Cu, 0x4524A4FDu, 0x4ABE30D6u, 0x5114A823u,
                           0x7971219Cu, 0x9056DE3Au, 0xBCCA8119u, 0xCF5FBCE7u, 0xFFB0D7D7u});
}

} // namespace anypsp::prx
