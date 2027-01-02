#include "libs/prx/sceUmd/sce_umd.hpp"

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include "loader/disc_image.hpp"
#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrInvalidArgument = 0x80010016u;
constexpr uint32_t PSP_UMD_NOT_PRESENT = 0x01u;
constexpr uint32_t PSP_UMD_PRESENT = 0x02u;
constexpr uint32_t PSP_UMD_CHANGED = 0x04u;
constexpr uint32_t PSP_UMD_READY = 0x10u;
constexpr uint32_t PSP_UMD_READABLE = 0x20u;
constexpr uint32_t kWaitableStates = 0x3Bu;
constexpr const char* kFlagName = "SceMediaManUser";

bool g_disc_present = true;
// The state of the drive is an event flag that programs wait on.
uint32_t g_state = PSP_UMD_PRESENT | PSP_UMD_READY;
uint32_t g_flag = 0;
uint32_t g_callback = 0;
uint32_t g_error = 0;
uint32_t g_replace_callback = 0, g_replace_callback_gp = 0; // of a driver

// Changing discs while a program runs.
std::atomic<bool> g_change_permitted{false};
uint32_t g_permitting_program = 0;
std::mutex g_change_mutex;
std::string g_next_image; // guarded by the mutex
uint64_t g_inserted_at = 0;     // when the new disc is in its place, 0 when no change is going on
uint32_t g_state_after = 0;

/// A program that has just started permits nothing yet, whatever the one before it did.
void forget_last_program() {
    if (std::exchange(g_permitting_program, program_number()) == program_number()) return;
    g_change_permitted = false;
    g_inserted_at = 0;
    g_error = 0;
    g_replace_callback = 0;
    const std::lock_guard lock(g_change_mutex);
    g_next_image.clear();
}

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
    ctx->r[2] = g_error = 0;
    if (g_inserted_at != 0) g_state_after |= PSP_UMD_READABLE; // the next disc will be active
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
    ctx->r[2] = g_error = 0;
    g_state_after &= ~PSP_UMD_READABLE;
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

/// Programs without an SDK version get the error numbers of firmware 1.50 (uOFW mediaman, sceUmd_040A7090).
uint32_t error_for_program(uint32_t error) {
    if (compiled_sdk_version() != 0) return error;
    switch (error) {
    case 0x8001005Bu: return 0x80010024u; // name too long
    case 0x80010070u: return 0x80010062u; // address in use
    case 0x80010071u: return 0x80010067u; // connection aborted
    case 0x80010074u: return 0x8001006Eu; // timed out
    case 0x80010086u: return 0x8001B000u; // not supported
    case 0x80010087u: return 0x8001007Bu; // no medium
    case 0x8001B006u: return 0x8001007Cu; // wrong kind of medium
    default: return error;
    }
}
void sceUmdGetErrorStat(CpuContext* ctx) { ctx->r[2] = error_for_program(g_error); }

/// A driver can have a say in it: its function gets the new status and its answer is the result (uOFW mediaman).
void set_replace_status(CpuContext* ctx, bool permitted) {
    forget_last_program();
    g_change_permitted = permitted;
    set_allow_replace_umd(ctx, permitted);
    ctx->r[2] = 0;
    if (g_replace_callback == 0) return;
    const uint32_t gp = std::exchange(ctx->r[28], g_replace_callback_gp);
    const uint32_t answer = call_guest_function(ctx, g_replace_callback, {permitted ? 2u : 1u}).first;
    ctx->r[28] = gp;
    ctx->r[2] = answer;
}
void sceUmdUseUMDDetectIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUnuseUMDDetectIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUmdUseUMDInMsUsbWlan(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

namespace umd {

void set_drive_status(CpuContext* ctx) {
    g_state |= ctx->r[4];
    ctx->r[2] = 0;
    change_kernel_flag(ctx, state_flag(), g_state);
}
void clear_drive_status(CpuContext* ctx) {
    g_state &= ~ctx->r[4];
    ctx->r[2] = 0;
    change_kernel_flag(ctx, state_flag(), g_state);
}
void get_drive_status(CpuContext* ctx) { ctx->r[2] = g_state; }
void set_error_status(CpuContext* ctx) {
    g_error = ctx->r[4];
    ctx->r[2] = 0;
}
void get_error_status(CpuContext* ctx) { ctx->r[2] = g_error; }
void convert_error(CpuContext* ctx) { ctx->r[2] = error_for_program(ctx->r[4]); }
void set_callback_id(CpuContext* ctx) {
    g_callback = ctx->r[4];
    ctx->r[2] = 0;
}
void get_callback_id(CpuContext* ctx) { ctx->r[2] = g_callback; }
void get_event_flag_id(CpuContext* ctx) { ctx->r[2] = state_flag(); }
void get_disc_info(CpuContext* ctx) { sceUmdGetDiscInfo(ctx); }
void register_replace_callback(CpuContext* ctx) {
    forget_last_program();
    g_replace_callback = ctx->r[4];
    g_replace_callback_gp = ctx->r[28];
    ctx->r[2] = 0;
}
void unregister_replace_callback(CpuContext* ctx) { g_replace_callback = ctx->r[2] = 0; }
void replace_permit(CpuContext* ctx) { set_replace_status(ctx, true); }
void replace_prohibit(CpuContext* ctx) { set_replace_status(ctx, false); }

} // namespace umd

bool disc_change_permitted() { return g_change_permitted; }

bool change_disc(const std::string& image, std::string& error) {
    if (!g_change_permitted) {
        error = "the program does not permit another disc now";
        return false;
    }
    try { const loader::DiscImage readable(std::filesystem::path(std::u8string(image.begin(), image.end()))); }
    catch (const std::runtime_error& problem) {
        error = problem.what();
        return false;
    }
    const std::lock_guard lock(g_change_mutex);
    g_next_image = image;
    return true;
}

// The order of events and the time are PPSSPP's (__UmdReplace in Core/HLE/sceUmd.cpp).
void service_disc_change(CpuContext* ctx, uint64_t now_us) {
    constexpr uint64_t kDriveEmpty = 200'000;
    forget_last_program();
    std::string image;
    if (g_inserted_at == 0) {
        const std::lock_guard lock(g_change_mutex);
        image.swap(g_next_image);
    }
    const bool inserted = g_inserted_at != 0 && now_us >= g_inserted_at;
    if (image.empty() && !inserted) return;

    // The threads that now go on must not take over in the middle of the vblank.
    const auto registers = ctx->r;
    sceKernelCpuSuspendIntr(ctx);
    if (inserted) {
        g_inserted_at = 0;
        g_disc_present = true;
        g_state = g_state_after;
        change_kernel_flag(ctx, state_flag(), g_state);
    } else {
        bool readable = true;
        try { set_disc_image(image); }
        catch (const std::runtime_error&) { readable = false; } // it has gone since it was chosen: the old disc stays
        if (readable) {
            g_inserted_at = now_us + kDriveEmpty;
            g_state_after = PSP_UMD_PRESENT | PSP_UMD_READY | (g_state & PSP_UMD_READABLE);
            g_disc_present = false;
            g_state = PSP_UMD_NOT_PRESENT;
            change_kernel_flag(ctx, state_flag(), g_state);
            notify_kernel_callback(g_callback, PSP_UMD_PRESENT | PSP_UMD_READABLE | PSP_UMD_CHANGED);
        }
    }
    enable_cpu_interrupts();
    ctx->r = registers;
}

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
    reg.register_by_name("sceUmdUser", "sceUmdReplacePermit", &umd::replace_permit, true);
    reg.register_by_name("sceUmdUser", "sceUmdReplaceProhibit", &umd::replace_prohibit, true);
    reg.register_by_name("sceUmdUser", "sceUmdUnuseUMDDetectIntr", &sceUmdUnuseUMDDetectIntr, true);
    // The same as sceUmdReplaceProhibit in uOFW's mediaman.
    reg.register_by_name("sceUmdUser", "sceUmdUnuseUMDInMsUsbWlan", &umd::replace_prohibit, true);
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
