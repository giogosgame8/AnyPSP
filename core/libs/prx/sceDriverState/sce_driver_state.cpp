// Driver exports that keep or compute state without touching hardware:
// the LCD controller's display modes, scePower's voltage and clock limits, and
// the RTC's callback slot. Behaviour follows the uOFW documentation of 6.60.
#include "libs/prx/guest_call.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/scePower/sce_power.hpp"

#include <array>
#include <cstdint>

namespace anypsp::prx {
namespace {

constexpr uint32_t kAlready = 0x80000020u;
constexpr uint32_t kNotFound = 0x80000025u;
constexpr uint32_t kInvalidSize = 0x80000104u;
constexpr uint32_t kInvalidMode = 0x80000107u;
constexpr uint32_t kInvalidFormat = 0x80000108u;

// --- sceLcdc ---------------------------------------------------------------

/// Front porch, sync, back porch and visible size along one axis.
struct Timing {
    uint32_t front, sync, back, visible;
    uint32_t total() const { return front + sync + back + visible; }
};
struct DisplayMode {
    uint32_t id;
    float pixel_clock;
    bool interlaced;
    Timing x, y;
};
constexpr std::array<DisplayMode, 13> kModes{{
    {0, 9000000.0f, false, {2, 41, 2, 480}, {10, 2, 2, 272}},      // the PSP's own screen
    {1, 27000000.0f, false, {16, 61, 61, 720}, {9, 6, 30, 480}},
    {2, 25175000.0f, false, {32, 96, 32, 640}, {10, 2, 33, 480}},
    {3, 27000000.0f, false, {61, 96, 61, 640}, {10, 2, 33, 480}},
    {4, 13500000.0f, false, {16, 61, 61, 720}, {5, 3, 14, 240}},
    {5, 13500000.0f, false, {16, 61, 61, 720}, {6, 3, 14, 240}},
    {6, 13500000.0f, false, {16, 61, 61, 720}, {3, 3, 14, 505}},
    {11, 9000000.0f, false, {3, 41, 2, 480}, {10, 2, 2, 272}},
    {12, 27000000.0f, false, {16, 61, 61, 720}, {10, 6, 30, 480}},
    {14, 9000000.0f, false, {10, 51, 4, 320}, {5, 5, 5, 180}},
    {15, 18000000.0f, false, {2, 41, 2, 480}, {10, 2, 2, 272}},
    {16, 18000000.0f, false, {3, 41, 2, 480}, {10, 2, 2, 272}},
    {17, 13500000.0f, true, {16, 61, 61, 720}, {10, 6, 30, 479}},
}};

struct Lcdc {
    DisplayMode mode = kModes[0];
    uint32_t width = 480, height = 272, format = 0;
    int32_t h_offset = 0;
    bool enabled = true;
};
Lcdc g_lcdc;

const DisplayMode* find_mode(uint32_t id) {
    for (const auto& mode : kModes)
        if (mode.id == id) return &mode;
    return nullptr;
}
uint32_t check_mode(uint32_t id, int32_t width, int32_t height, int32_t format) {
    if (format >= 4) return kInvalidFormat;
    const DisplayMode* mode = find_mode(id);
    if (!mode) return kInvalidMode;
    const auto fits = [](int32_t asked, int32_t available, int32_t screen) {
        return asked >= screen ? asked <= available : available < screen;
    };
    if ((width & 3) || !fits(width, static_cast<int32_t>(mode->x.visible), 480) ||
        !fits(height, static_cast<int32_t>(mode->y.visible), 272))
        return kInvalidSize;
    return 0;
}
void lcdc_check_mode(CpuContext* ctx) {
    ctx->r[2] = check_mode(ctx->r[4], static_cast<int32_t>(ctx->r[5]), static_cast<int32_t>(ctx->r[6]),
                           static_cast<int32_t>(ctx->r[7]));
}
void lcdc_set_mode(CpuContext* ctx) {
    lcdc_check_mode(ctx);
    if (ctx->r[2]) return;
    g_lcdc.mode = *find_mode(ctx->r[4]);
    g_lcdc.width = ctx->r[5];
    g_lcdc.height = ctx->r[6];
    g_lcdc.format = ctx->r[7];
}
void store_all(CpuContext* ctx, std::initializer_list<uint32_t> values) {
    uint32_t reg = 4;
    for (const uint32_t value : values) {
        if (ctx->mem && ctx->r[reg]) ctx->mem->write_u32(ctx->r[reg], value);
        ++reg;
    }
    ctx->r[2] = 0;
}
void lcdc_get_mode(CpuContext* ctx) {
    store_all(ctx, {g_lcdc.mode.id, g_lcdc.width, g_lcdc.height, g_lcdc.format});
}
void lcdc_get_vsync_timings(CpuContext* ctx) {
    const Timing& y = g_lcdc.mode.y;
    store_all(ctx, {y.front, y.back, y.sync, y.front + y.back + y.sync, y.total()});
}
void lcdc_get_pixel_clock(CpuContext* ctx) { ctx->f[0] = g_lcdc.mode.pixel_clock; }
void lcdc_get_hsync_freq(CpuContext* ctx) {
    ctx->f[0] = g_lcdc.mode.pixel_clock / static_cast<float>(g_lcdc.mode.x.total());
}
void lcdc_get_vsync_freq(CpuContext* ctx) {
    // An interlaced field has half a line's worth of pixels per line.
    const uint32_t line = g_lcdc.mode.x.total() >> (g_lcdc.mode.interlaced ? 1 : 0);
    ctx->f[0] = g_lcdc.mode.pixel_clock / static_cast<float>(line * g_lcdc.mode.y.total());
}
void lcdc_set_h_offset(CpuContext* ctx) {
    const int32_t offset = static_cast<int32_t>(ctx->r[5]), moved = offset - g_lcdc.h_offset;
    g_lcdc.h_offset = offset;
    if (g_lcdc.mode.id != 0) {
        g_lcdc.mode.x.front -= static_cast<uint32_t>(moved);
        g_lcdc.mode.x.sync += static_cast<uint32_t>(moved);
    }
    ctx->r[2] = 0;
}
void lcdc_enable(CpuContext* ctx) { g_lcdc.enabled = true; ctx->r[2] = 0; }
void lcdc_disable(CpuContext* ctx) { g_lcdc.enabled = false; ctx->r[2] = 0; }
void lcdc_init(CpuContext* ctx) { g_lcdc = Lcdc{}; ctx->r[2] = 0; }
void lcdc_read_vpc(CpuContext* ctx) {
    call_export(ctx, "sceDisplay", 0x773DD3A3u /* sceDisplayGetCurrentHcount */, {});
}

// --- scePower ----------------------------------------------------------------

/// A pair whose halves are only replaced by values other than -1.
struct Pair {
    int32_t max = -1, normal = -1;
    void set(CpuContext* ctx) {
        const auto max_value = static_cast<int16_t>(ctx->r[4]), normal_value = static_cast<int16_t>(ctx->r[5]);
        if (max_value != -1) max = max_value;
        if (normal_value != -1) normal = normal_value;
        ctx->r[2] = 0;
    }
};
Pair g_tachyon_voltage, g_ddr_voltage, g_ddr_strength;
Pair g_cpu_limit, g_bus_limit, g_pll_limit; // lower, upper
uint32_t g_wlan_clock_limit = 1;            // 0 none, 1 222 MHz, 2 266 MHz
uint32_t g_wakeup_condition = 0;

void get_pair(CpuContext* ctx, const Pair& pair) {
    if (ctx->mem && ctx->r[4]) ctx->mem->write_u16(ctx->r[4], static_cast<uint16_t>(pair.max));
    if (ctx->mem && ctx->r[5]) ctx->mem->write_u16(ctx->r[5], static_cast<uint16_t>(pair.normal));
    ctx->r[2] = 0;
}
/// The maximum applies from a PLL frequency up, in MHz.
void current(CpuContext* ctx, const Pair& pair, int32_t from) {
    const auto pll = static_cast<int32_t>(call_export(ctx, "scePower", 0x34F9C463u /* scePowerGetPllClockFrequencyInt */, {}));
    ctx->r[2] = static_cast<uint32_t>(pll >= from ? pair.max : pair.normal);
}
void power_set_tachyon_voltage(CpuContext* ctx) { g_tachyon_voltage.set(ctx); }
void power_get_tachyon_voltage(CpuContext* ctx) { get_pair(ctx, g_tachyon_voltage); }
void power_current_tachyon_voltage(CpuContext* ctx) { current(ctx, g_tachyon_voltage, 266); }
void power_set_ddr_voltage(CpuContext* ctx) { g_ddr_voltage.set(ctx); }
void power_get_ddr_voltage(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4]) ctx->mem->write_u16(ctx->r[4], static_cast<uint16_t>(g_ddr_voltage.max));
    if (ctx->mem && ctx->r[5]) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(g_ddr_voltage.normal)); // 32 bits here
    ctx->r[2] = 0;
}
void power_current_ddr_voltage(CpuContext* ctx) { current(ctx, g_ddr_voltage, 333); }
void power_set_ddr_strength(CpuContext* ctx) { g_ddr_strength.set(ctx); }
void power_get_ddr_strength(CpuContext* ctx) { get_pair(ctx, g_ddr_strength); }
void power_current_ddr_strength(CpuContext* ctx) { current(ctx, g_ddr_strength, 333); }
void power_limit_cpu(CpuContext* ctx) { g_cpu_limit.set(ctx); }
void power_limit_bus(CpuContext* ctx) { g_bus_limit.set(ctx); }
void power_limit_pll(CpuContext* ctx) { g_pll_limit.set(ctx); }
void power_set_exclusive_wlan(CpuContext* ctx) { g_wlan_clock_limit = ctx->r[4] & 0xFFu; ctx->r[2] = 0; }
void power_check_wlan_condition(CpuContext* ctx) {
    const auto mhz = static_cast<int32_t>(ctx->r[4]);
    const bool too_fast = (g_wlan_clock_limit == 1 && mhz > 222) || (g_wlan_clock_limit == 2 && mhz > 266);
    ctx->r[2] = too_fast ? 0x802B0300u : 0u;
}
void power_set_wakeup_condition(CpuContext* ctx) { g_wakeup_condition = ctx->r[4]; ctx->r[2] = 0; }
void power_backlight_maximum(CpuContext* ctx) {
    const uint32_t online = call_export(ctx, "scePower", 0x87440F5Eu /* scePowerIsPowerOnline */, {});
    ctx->r[2] = online == 1 ? 4u : 3u;
}

// --- sceRtc --------------------------------------------------------------------

int32_t g_rtc_callback = -1;

void rtc_register_callback(CpuContext* ctx) {
    if (g_rtc_callback >= 0) { ctx->r[2] = kAlready; return; }
    g_rtc_callback = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void rtc_unregister_callback(CpuContext* ctx) {
    if (g_rtc_callback < 0 || g_rtc_callback != static_cast<int32_t>(ctx->r[4])) { ctx->r[2] = kNotFound; return; }
    g_rtc_callback = -1;
    ctx->r[2] = 0;
}
/// No secure clock was ever set on this virtual PSP: the driver then hands out
/// its fixed start date together with "operation not permitted".
void rtc_get_secure_tick(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4]) {
        ctx->mem->write_u32(ctx->r[4], 0xB3A14000u);
        ctx->mem->write_u32(ctx->r[4] + 4, 0x00DDDEF8u);
    }
    ctx->r[2] = 0x80010001u;
}

} // namespace

void register_sce_driver_state(nid::NidRegistry& reg) {
    // Charging over the cable or not: the port is activated either way (JPCSP sceUsb.java).
    for (const char* library : {"sceUsb", "sceUsb_driver"})
        reg.register_firmware_variants(library, "sceUsbActivateWithCharging", "sceUsb", 0x586DB82Cu, {0xE20B23A6u});
    reg.register_handler("sceLcdc_driver", 0x17D400B3u, "sceLcdcCheckMode", &lcdc_check_mode);
    reg.register_handler("sceLcdc_driver", 0x069F1235u, "sceLcdcSetMode", &lcdc_set_mode);
    reg.register_handler("sceLcdc_driver", 0x096C8E92u, "sceLcdcGetMode", &lcdc_get_mode);
    reg.register_handler("sceLcdc_driver", 0x17C9E4D7u, "sceLcdcGetVsyncTimings", &lcdc_get_vsync_timings);
    reg.register_handler("sceLcdc_driver", 0x21F76A95u, "sceLcdcGetPixelClockFreq", &lcdc_get_pixel_clock);
    reg.register_handler("sceLcdc_driver", 0x193609C8u, "sceLcdcGetLcdcClockFreq", &lcdc_get_pixel_clock);
    reg.register_handler("sceLcdc_driver", 0x30E6B81Du, "sceLcdcGetHsyncFreq", &lcdc_get_hsync_freq);
    reg.register_handler("sceLcdc_driver", 0x28542D29u, "sceLcdcGetVsyncFreq", &lcdc_get_vsync_freq);
    reg.register_handler("sceLcdc_driver", 0x00EF7E87u, "sceLcdcSetHOffset", &lcdc_set_h_offset);
    reg.register_handler("sceLcdc_driver", 0x0BFF31C5u, "sceLcdcEnable", &lcdc_enable);
    reg.register_handler("sceLcdc_driver", 0x0214C485u, "sceLcdcDisable", &lcdc_disable);
    reg.register_handler("sceLcdc_driver", 0x20AB2E05u, "sceLcdcInit", &lcdc_init);
    reg.register_handler("sceLcdc_driver", 0x02FE803Du, "sceLcdcReadVPC", &lcdc_read_vpc);
    // Drivers may restart the PSP in every way, programs only in one.
    reg.register_handler("scePower_driver", 0x9DAF25A0u, "scePowerRequestColdReset", &restart_console, true);
    reg.register_handler("scePower_driver", 0x115EF5AEu, "scePowerSetTachyonVoltage", &power_set_tachyon_voltage);
    reg.register_handler("scePower_driver", 0x071F03B8u, "scePowerGetTachyonVoltage", &power_get_tachyon_voltage);
    reg.register_handler("scePower_driver", 0x19DC5455u, "scePowerGetCurrentTachyonVoltage", &power_current_tachyon_voltage);
    reg.register_handler("scePower_driver", 0x018AB235u, "scePowerSetDdrVoltage", &power_set_ddr_voltage);
    reg.register_handler("scePower_driver", 0x06C83A4Fu, "scePowerGetDdrVoltage", &power_get_ddr_voltage);
    reg.register_handler("scePower_driver", 0x4098E486u, "scePowerGetCurrentDdrVoltage", &power_current_ddr_voltage);
    reg.register_handler("scePower_driver", 0x2D4B1D6Cu, "scePowerSetDdrStrength", &power_set_ddr_strength);
    reg.register_handler("scePower_driver", 0x14267256u, "scePowerGetDdrStrength", &power_get_ddr_strength);
    reg.register_handler("scePower_driver", 0x0655D7C3u, "scePowerGetCurrentDdrStrength", &power_current_ddr_strength);
    reg.register_handler("scePower_driver", 0x252FE28Du, "scePowerLimitScCpuClock", &power_limit_cpu);
    reg.register_handler("scePower_driver", 0x2F67557Du, "scePowerLimitScBusClock", &power_limit_bus);
    reg.register_handler("scePower_driver", 0x09FD9CFCu, "scePowerLimitPllClock", &power_limit_pll);
    reg.register_handler("scePower_driver", 0x114B75ABu, "scePowerSetExclusiveWlan", &power_set_exclusive_wlan);
    reg.register_handler("scePower_driver", 0x114D3560u, "scePowerCheckWlanCondition", &power_check_wlan_condition);
    reg.register_handler("scePower_driver", 0x0F8A5C16u, "scePowerSetWakeupCondition", &power_set_wakeup_condition);
    reg.register_handler("scePower_driver", 0x2509FF3Bu, "scePowerGetBacklightMaximum", &power_backlight_maximum);
    reg.register_handler("sceRtc_driver", 0x03EEB0E5u, "sceRtcRegisterCallback", &rtc_register_callback);
    reg.register_handler("sceRtc_driver", 0x6A676D2Du, "sceRtcUnregisterCallback", &rtc_unregister_callback);
    reg.register_handler("sceRtc_driver", 0x14C88796u, "sceRtcGetCurrentSecureTick", &rtc_get_secure_tick);
}

} // namespace anypsp::prx
