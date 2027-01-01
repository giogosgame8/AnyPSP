// sceUsbGps: the GPS receiver for the USB port. None is ever attached here, so this is a PSP whose driver runs and finds no
// receiver. States, settings and errors are those that PSPSDK describes (pspusbgps.h). Which error comes first when several
// fit, and that data and a restart are "not available" without a receiver, follows from their names, not from a recording.
#include "libs/nid/nid_registry.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceUsb/sce_usb.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrNotStarted = 0x80244001u, kErrNotOpened = 0x80244002u, kErrAlreadyOpened = 0x80244003u;
constexpr uint32_t kErrNotAvailable = 0x80244004u, kErrInvalidParameter = 0x80244007u, kErrNoInitData = 0x802440FFu;
constexpr uint32_t kNoReceiver = 0u; // the state

struct Settings {
    uint32_t session = 0; ///< of the driver, when it was opened; 0: not open
    uint32_t init_data_place = 0, power_mode = 0, idle_seconds = 30;
    uint8_t hold_still = 0;
};
Settings g_gps;

/// Sets the result to the error, if the program may not use the receiver yet.
bool ready(CpuContext* ctx) {
    const uint32_t session = usb_driver_session("USBGps_Driver");
    ctx->r[2] = session == 0u ? kErrNotStarted : g_gps.session != session ? kErrNotOpened : 0u;
    return ctx->r[2] == 0u;
}
/// The same for a setting. `valid` is whether the PSP knows it.
bool ready(CpuContext* ctx, bool valid) {
    if (ready(ctx) && !valid) ctx->r[2] = kErrInvalidParameter;
    return ctx->r[2] == 0u;
}

void sceUsbGpsOpen(CpuContext* ctx) {
    if (ready(ctx)) ctx->r[2] = kErrAlreadyOpened;
    if (ctx->r[2] != kErrNotOpened) return;
    g_gps = {usb_driver_session("USBGps_Driver")};
    ctx->r[2] = 0u;
}
void sceUsbGpsClose(CpuContext* ctx) {
    if (ready(ctx)) g_gps.session = 0u;
}
void sceUsbGpsGetState(CpuContext* ctx) {
    if (ready(ctx, ctx->r[4] != 0u)) ctx->mem->write_u32(ctx->r[4], kNoReceiver);
}
void needs_receiver(CpuContext* ctx) {
    if (ready(ctx)) ctx->r[2] = kErrNotAvailable;
}
void sceUsbGpsSaveInitData(CpuContext* ctx) {
    if (ready(ctx)) ctx->r[2] = kErrNoInitData;
}
void sceUsbGpsSetStaticNavMode(CpuContext* ctx) {
    if (ready(ctx, (ctx->r[4] & 0xFFu) <= 1u)) g_gps.hold_still = static_cast<uint8_t>(ctx->r[4]);
}
void sceUsbGpsGetStaticNavMode(CpuContext* ctx) {
    if (ready(ctx, ctx->r[4] != 0u)) ctx->mem->write_u8(ctx->r[4], g_gps.hold_still);
}
void sceUsbGpsSetInitDataLocation(CpuContext* ctx) {
    if (ready(ctx, ctx->r[4] <= 2u)) g_gps.init_data_place = ctx->r[4];
}
void sceUsbGpsGetInitDataLocation(CpuContext* ctx) {
    if (ready(ctx, ctx->r[4] != 0u)) ctx->mem->write_u32(ctx->r[4], g_gps.init_data_place);
}
void sceUsbGpsSetPowerSaveMode(CpuContext* ctx) {
    const uint32_t mode = ctx->r[4], seconds = ctx->r[5];
    if (!ready(ctx, (mode <= 3u || mode == 10u) && seconds >= 30u && seconds <= 600u)) return;
    g_gps.power_mode = mode;
    g_gps.idle_seconds = seconds;
}
void sceUsbGpsGetPowerSaveMode(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (ctx->r[4] != 0u) ctx->mem->write_u32(ctx->r[4], g_gps.power_mode);
    if (ctx->r[5] != 0u) ctx->mem->write_u32(ctx->r[5], g_gps.idle_seconds);
}

} // namespace

void register_sce_usb_gps(nid::NidRegistry& reg) {
    g_gps = {};
    reg.register_by_name("sceUsbGps", "sceUsbGpsOpen", &sceUsbGpsOpen, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsClose", &sceUsbGpsClose, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetState", &sceUsbGpsGetState, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetData", &needs_receiver, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsReset", &needs_receiver, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsResetInitialPosition", &needs_receiver, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSaveInitData", &sceUsbGpsSaveInitData, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSetStaticNavMode", &sceUsbGpsSetStaticNavMode, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetStaticNavMode", &sceUsbGpsGetStaticNavMode, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSetInitDataLocation", &sceUsbGpsSetInitDataLocation, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetInitDataLocation", &sceUsbGpsGetInitDataLocation, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSetPowerSaveMode", &sceUsbGpsSetPowerSaveMode, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetPowerSaveMode", &sceUsbGpsGetPowerSaveMode, true);
}

} // namespace anypsp::prx
