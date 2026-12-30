// sceUsb: the USB port, to which nothing is ever connected. State bits and errors are those of the
// public PSPSDK (pspusb.h).
#include "libs/prx/sceUsb/sce_usb.hpp"
#include "libs/nid/nid_registry.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrBusDriverNotStarted = 0x80243007u, kErrInvalidArgument = 0x80243002u;
constexpr uint32_t kErrIllegalAddress = 0x800200D3u, kErrIllegalMode = 0x80020195u, kErrIllegalPattern = 0x800201B1u;
constexpr uint32_t kStarted = 0x002u, kStopped = 0x001u, kDisconnected = 0x010u;
constexpr uint32_t kDeactivated = 0x100u, kActivated = 0x200u;
constexpr const char* kFlagName = "SceUsbBus";
constexpr const char* kStorageFlagName = "SceUsbStorage";

std::map<std::string, uint32_t> g_drivers; // the ones started, with the number of the start
uint32_t g_starts = 0;
bool g_activated = false;
uint32_t g_flag = 0, g_storage_flag = 0, g_callback = 0;

uint32_t port_state() {
    return (g_drivers.empty() ? kStopped : kStarted) | kDisconnected | (g_activated ? kActivated : kDeactivated);
}

/// The flag with the port's state. A new one means that a program has just been started.
uint32_t state_flag() {
    if (!kernel_flag_exists(g_flag, kFlagName)) {
        g_drivers.clear();
        g_activated = false;
        g_callback = 0;
        g_flag = create_kernel_flag(kFlagName, port_state());
    }
    return g_flag;
}

void report_state(CpuContext* ctx, uint32_t flag) {
    if (g_callback != 0) notify_kernel_callback(g_callback, port_state());
    change_kernel_flag(ctx, flag, port_state());
}

bool read_name(CpuContext* ctx, std::string& name) {
    const uint32_t address = ctx->r[4];
    ctx->r[2] = kErrIllegalAddress;
    if (address == 0 || address >= 0x80000000u) return false;
    try {
        name = ctx->mem->read_cstr(address);
    } catch (const MemoryAccessError&) {
        return false;
    }
    ctx->r[2] = name.empty() ? kErrInvalidArgument : 0u;
    return !name.empty();
}

// sceUsbStart(name, size, arguments), and the same for sceUsbStop
void sceUsbStart(CpuContext* ctx) {
    std::string name;
    const uint32_t flag = state_flag();
    if (!read_name(ctx, name)) return;
    if (g_drivers.emplace(name, g_starts + 1u).second) ++g_starts;
    report_state(ctx, flag);
}

void sceUsbStop(CpuContext* ctx) {
    std::string name;
    const uint32_t flag = state_flag();
    if (!read_name(ctx, name)) return;
    g_drivers.erase(name);
    report_state(ctx, flag);
}

void set_activated(CpuContext* ctx, bool activated) {
    const uint32_t flag = state_flag();
    ctx->r[2] = g_drivers.empty() ? kErrBusDriverNotStarted : 0u;
    if (g_drivers.empty()) return;
    g_activated = activated;
    report_state(ctx, flag);
}
void sceUsbActivate(CpuContext* ctx) { set_activated(ctx, true); }
void sceUsbDeactivate(CpuContext* ctx) { set_activated(ctx, false); }

void sceUsbGetState(CpuContext* ctx) {
    state_flag();
    ctx->r[2] = g_drivers.empty() ? kErrBusDriverNotStarted : port_state();
}

void sceUsbGetDrvState(CpuContext* ctx) {
    std::string name;
    state_flag();
    if (read_name(ctx, name)) ctx->r[2] = g_drivers.count(name) != 0 ? 1u : 2u; // started or stopped
}

/// sceUsbWaitState(state, mode, timeout): waits for all the bits (mode 0) or one of them (1).
void wait_state(CpuContext* ctx, bool callbacks) {
    const uint32_t state = ctx->r[4], mode = ctx->r[5], timeout_address = ctx->r[6];
    const uint32_t flag = state_flag();
    if (mode > 1u || state == 0u) {
        ctx->r[2] = mode > 1u ? kErrIllegalMode : kErrIllegalPattern;
        return;
    }
    const auto reached = [&] {
        const uint32_t both = port_state() & state;
        return mode == 0u ? both == state : both != 0u;
    };
    const uint32_t timeout = timeout_address != 0u ? std::max(1u, ctx->mem->read_u32(timeout_address)) : 0u;
    const uint64_t end = host_now_us() + timeout;
    while (!reached()) {
        const uint64_t now = host_now_us();
        const uint32_t left = timeout == 0u ? 0u : static_cast<uint32_t>(end > now ? end - now : 1u);
        if (const uint32_t error = wait_kernel_flag(ctx, flag, state & ~port_state(), left, callbacks)) {
            ctx->r[2] = error;
            return;
        }
    }
    ctx->r[2] = port_state();
}
void sceUsbWaitState(CpuContext* ctx) { wait_state(ctx, false); }
void sceUsbWaitStateCB(CpuContext* ctx) { wait_state(ctx, true); }

void sceUsbWaitCancel(CpuContext* ctx) {
    ctx->r[2] = 0;
    cancel_kernel_flag_waits(ctx, state_flag(), port_state());
}

// The names of these two are not known. JPCSP's notes say what they do: a callback hears of the port's state, first at once.
void register_state_callback(CpuContext* ctx) {
    state_flag();
    if (kernel_callback_exists(ctx->r[4])) {
        g_callback = ctx->r[4];
        notify_kernel_callback(g_callback, port_state());
    }
    ctx->r[2] = 0;
}
void unregister_state_callback(CpuContext* ctx) {
    if (g_callback == ctx->r[4]) g_callback = 0;
    ctx->r[2] = 0;
}

void sceUsbGetDrvList(CpuContext* ctx) { ctx->r[2] = 0; } // its arguments are not documented

// The memory stick as a drive of a computer. Without documentation, only what the PSP's menu needs is known: a thread of
// it waits for news of the connection, which never come without a cable, until the page is closed.
uint32_t storage_flag() {
    if (!kernel_flag_exists(g_storage_flag, kStorageFlagName)) g_storage_flag = create_kernel_flag(kStorageFlagName, 0u);
    return g_storage_flag;
}
void sceUsbstormlnWaitStatus(CpuContext* ctx) { ctx->r[2] = wait_kernel_flag(ctx, storage_flag(), 1u, 0u, false); }
void sceUsbstormlnCancelWaitStatus(CpuContext* ctx) {
    ctx->r[2] = 0;
    cancel_kernel_flag_waits(ctx, storage_flag(), 0u);
}

} // namespace

uint32_t usb_driver_session(const char* name) {
    state_flag();
    const auto it = g_drivers.find(name);
    return it == g_drivers.end() ? 0u : it->second;
}

void register_sce_usb(nid::NidRegistry& reg) {
    reg.register_by_name("sceUsb", "sceUsbStart", &sceUsbStart, true);
    reg.register_by_name("sceUsb", "sceUsbStop", &sceUsbStop, true);
    reg.register_by_name("sceUsb", "sceUsbGetState", &sceUsbGetState, true);
    reg.register_by_name("sceUsb", "sceUsbActivate", &sceUsbActivate, true);
    reg.register_by_name("sceUsb", "sceUsbDeactivate", &sceUsbDeactivate, true);
    reg.register_by_name("sceUsb", "sceUsbGetDrvList", &sceUsbGetDrvList, true);
    reg.register_by_name("sceUsb", "sceUsbGetDrvState", &sceUsbGetDrvState, true);
    reg.register_by_name("sceUsb", "sceUsbWaitCancel", &sceUsbWaitCancel, true);
    reg.register_by_name("sceUsb", "sceUsbWaitState", &sceUsbWaitState, true);
    reg.register_by_name("sceUsb", "sceUsbWaitStateCB", &sceUsbWaitStateCB, true);
    reg.register_handler("sceUsb", 0x8BFC3DE8u, "sceUsb_8BFC3DE8", &register_state_callback, true);
    reg.register_handler("sceUsb", 0x89DE0DC5u, "sceUsb_89DE0DC5", &unregister_state_callback, true);
    reg.register_handler("sceUsbstormln", 0xDEC0FE8Cu, "sceUsbstormlnWaitStatus", &sceUsbstormlnWaitStatus, true);
    reg.register_handler("sceUsbstormln", 0xE11DEFDFu, "sceUsbstormlnCancelWaitStatus", &sceUsbstormlnCancelWaitStatus, true);
}

} // namespace anypsp::prx
