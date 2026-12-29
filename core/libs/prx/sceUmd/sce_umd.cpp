#include "libs/prx/sceUmd/sce_umd.hpp"

#include <string>

#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrInvalidArgument = 0x80010016u;
constexpr uint32_t PSP_UMD_NOT_PRESENT = 0x01u;
constexpr uint32_t PSP_UMD_PRESENT = 0x02u;
constexpr uint32_t PSP_UMD_READY = 0x10u;
constexpr uint32_t PSP_UMD_READABLE = 0x20u;
constexpr uint32_t kWaitableStates = 0x3Bu;
constexpr const char* kFlagName = "SceMediaManUser";

bool g_disc_present = true;
// The state of the drive is an event flag that programs wait on.
uint32_t g_state = PSP_UMD_PRESENT | PSP_UMD_READY;
uint32_t g_flag = 0;
uint32_t g_callback = 0;

/// The flag with the drive's state, new when a program has just been started.
uint32_t state_flag() {
    if (!kernel_flag_exists(g_flag, kFlagName)) g_flag = create_kernel_flag(kFlagName, g_state);
    return g_flag;
}

void change_state(CpuContext* ctx, uint32_t state, uint32_t reported) {
    if (!g_disc_present) state = reported = PSP_UMD_NOT_PRESENT;
    g_state = state;
    notify_kernel_callback(g_callback, reported);
    change_kernel_flag(ctx, state_flag(), state);
}

/// Reads the device name at `addr`. Returns false when there is none.
bool read_name(CpuContext* ctx, uint32_t addr, std::string& name) {
    if (addr == 0 || addr >= 0x80000000u) return false;
    try { name = ctx->mem->read_cstr(addr); }
    catch (const MemoryAccessError&) { return false; }
    return true;
}

void sceUmdCheckMedium(CpuContext* ctx) { ctx->r[2] = g_disc_present ? 1u : 0u; }

void sceUmdActivate(CpuContext* ctx) {
    std::string name;
    const uint32_t mode = ctx->r[4];
    if ((mode != 1 && mode != 2) || !read_name(ctx, ctx->r[5], name) || name != "disc0:") {
        ctx->r[2] = kErrInvalidArgument;
        return;
    }
    constexpr uint32_t kReadable = PSP_UMD_PRESENT | PSP_UMD_READABLE;
    ctx->r[2] = 0;
    // Programs that set no SDK version are not told that the drive is ready.
    change_state(ctx, kReadable | PSP_UMD_READY, compiled_sdk_version() == 0 ? kReadable : kReadable | PSP_UMD_READY);
}

void sceUmdDeactivate(CpuContext* ctx) {
    constexpr uint32_t kLastMode = 18;
    std::string name;
    if (ctx->r[4] > kLastMode || !read_name(ctx, ctx->r[5], name)) {
        ctx->r[2] = kErrInvalidArgument;
        return;
    }
    ctx->r[2] = 0;
    change_state(ctx, PSP_UMD_PRESENT | PSP_UMD_READY, PSP_UMD_PRESENT | PSP_UMD_READY);
}

void wait_state(CpuContext* ctx, uint32_t timeout_us, bool callbacks) {
    const uint32_t states = ctx->r[4];
    ctx->r[2] = (states & kWaitableStates) == 0
                    ? kErrInvalidArgument
                    : wait_kernel_flag(ctx, state_flag(), states, timeout_us, callbacks);
}
void sceUmdWaitDriveStat(CpuContext* ctx) { wait_state(ctx, 0, false); }
void sceUmdWaitDriveStatWithTimer(CpuContext* ctx) { wait_state(ctx, ctx->r[5], false); }
void sceUmdWaitDriveStatCB(CpuContext* ctx) { wait_state(ctx, ctx->r[5], true); }

void sceUmdCancelWaitDriveStat(CpuContext* ctx) {
    ctx->r[2] = 0;
    cancel_kernel_flag_waits(ctx, state_flag(), g_state);
}

void sceUmdGetDriveStat(CpuContext* ctx) { ctx->r[2] = g_state; }

void sceUmdRegisterUMDCallBack(CpuContext* ctx) {
    const bool valid = kernel_callback_exists(ctx->r[4]);
    if (valid) g_callback = ctx->r[4];
    ctx->r[2] = valid ? 0u : kErrInvalidArgument;
}

void sceUmdUnRegisterUMDCallBack(CpuContext* ctx) {
    if (ctx->r[4] != g_callback) {
        ctx->r[2] = kErrInvalidArgument;
        return;
    }
    // Up to SDK 3.00 the result is the callback.
    ctx->r[2] = compiled_sdk_version() > 0x03000000u ? 0u : g_callback;
    g_callback = 0;
}

/// SceUmdDiscInfo is {size, type}.
void sceUmdGetDiscInfo(CpuContext* ctx) {
    constexpr uint32_t kInfoSize = 8;
    const uint32_t info = ctx->r[4];
    ctx->r[2] = kErrInvalidArgument;
    if (info == 0 || info >= 0x80000000u || ctx->mem->read_u32(info) != kInfoSize) return;
    ctx->mem->write_u32(info + 4, vfs_disc_type());
    ctx->r[2] = 0;
}
void sceUmdGetErrorStat(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdReplacePermit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdReplaceProhibit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUseUMDDetectIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUnuseUMDDetectIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUseUMDInMsUsbWlan(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUnuseUMDInMsUsbWlan(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void set_disc_in_drive(bool present) {
    g_disc_present = present;
    g_state = present ? PSP_UMD_PRESENT | PSP_UMD_READY : PSP_UMD_NOT_PRESENT;
}

void register_sce_umd(nid::NidRegistry& reg) {
    reg.register_by_name("sceUmdUser", "sceUmdCheckMedium", &sceUmdCheckMedium, true);
    reg.register_by_name("sceUmdUser", "sceUmdActivate", &sceUmdActivate, true);
    reg.register_by_name("sceUmdUser", "sceUmdDeactivate", &sceUmdDeactivate, true);
    reg.register_by_name("sceUmdUser", "sceUmdWaitDriveStat", &sceUmdWaitDriveStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdWaitDriveStatCB", &sceUmdWaitDriveStatCB, true);
    reg.register_by_name("sceUmdUser", "sceUmdWaitDriveStatWithTimer", &sceUmdWaitDriveStatWithTimer, true);
    reg.register_by_name("sceUmdUser", "sceUmdGetDriveStat", &sceUmdGetDriveStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdRegisterUMDCallBack", &sceUmdRegisterUMDCallBack, true);
    reg.register_by_name("sceUmdUser", "sceUmdUnRegisterUMDCallBack", &sceUmdUnRegisterUMDCallBack, true);
    reg.register_by_name("sceUmdUser", "sceUmdCancelWaitDriveStat", &sceUmdCancelWaitDriveStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdGetDiscInfo", &sceUmdGetDiscInfo, true);
    reg.register_by_name("sceUmdUser", "sceUmdGetErrorStat", &sceUmdGetErrorStat, true);
    reg.register_by_name("sceUmdUser", "sceUmdReplacePermit", &sceUmdReplacePermit, true);
    reg.register_by_name("sceUmdUser", "sceUmdReplaceProhibit", &sceUmdReplaceProhibit, true);
    reg.register_by_name("sceUmdUser", "sceUmdUnuseUMDDetectIntr", &sceUmdUnuseUMDDetectIntr, true);
    reg.register_by_name("sceUmdUser", "sceUmdUnuseUMDInMsUsbWlan", &sceUmdUnuseUMDInMsUsbWlan, true);
    reg.register_by_name("sceUmdUser", "sceUmdUseUMDDetectIntr", &sceUmdUseUMDDetectIntr, true);
    reg.register_by_name("sceUmdUser", "sceUmdUseUMDInMsUsbWlan", &sceUmdUseUMDInMsUsbWlan, true);

    // The kernel's library has the same functions.
    reg.register_by_name("sceUmd", "sceUmdRegisterUMDCallBack", &sceUmdRegisterUMDCallBack, true);
    reg.register_by_name("sceUmd", "sceUmdUnRegisterUMDCallBack", &sceUmdUnRegisterUMDCallBack, true);
    reg.register_by_name("sceUmd", "sceUmdWaitDriveStatCB", &sceUmdWaitDriveStatCB, true);
    reg.register_by_name("sceUmd", "sceUmdWaitDriveStatWithTimer", &sceUmdWaitDriveStatWithTimer, true);
    reg.register_by_name("sceUmd", "sceUmdWaitDriveStat", &sceUmdWaitDriveStat, true);
    reg.register_by_name("sceUmd", "sceUmdCheckMedium", &sceUmdCheckMedium, true);
    reg.register_handler("sceUmd", 0xA9B5B972u, "sceUmdCheckMedium", &sceUmdCheckMedium, true);
    reg.register_by_name("sceUmd", "sceUmdActivate", &sceUmdActivate, true);
    reg.register_by_name("sceUmd", "sceUmdDeactivate", &sceUmdDeactivate, true);
    reg.register_by_name("sceUmd", "sceUmdGetDiscInfo", &sceUmdGetDiscInfo, true);
}

} // namespace anypsp::prx
