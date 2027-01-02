#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// CPU interrupt state. The PSP kernel keeps a per-CPU interrupt enable flag;
// sceKernelCpuSuspendIntr returns the previous state and ResumeIntr restores
// it (see PSPSDK pspkernel.h documentation for these exports).
// ---------------------------------------------------------------------------

struct IntrHandlerState {
    uint32_t handler = 0;
    uint32_t arg = 0;
    bool enabled = true;
};
std::unordered_map<uint32_t, IntrHandlerState> g_intr_handlers;

// Codes from PSPSDK's public pspkerror.h.
constexpr uint32_t ERR_ILLEGAL_INTRCODE = 0x80020065u;
constexpr uint32_t ERR_FOUND_HANDLER = 0x80020067u;
constexpr uint32_t ERR_NOTFOUND_HANDLER = 0x80020068u;

constexpr uint32_t kGeInterrupt = 25;
constexpr uint32_t kInterruptCount = 67;
constexpr uint32_t kSubInterruptCount = 32;
constexpr uint32_t kUserSubInterruptCount = 16; // the rest belongs to the kernel

struct SubIntrState {
    uint32_t handler = 0;
    uint32_t arg = 0;
    bool enabled = false; // may be set before a handler is registered
    bool suspended = false;
    bool occurred = false;

    bool active() const { return handler != 0 && enabled && !suspended; }
};
std::map<uint32_t, SubIntrState> g_sub_intr_handlers; // by sub_intr_key
uint32_t g_user_intr_stack = 0;

uint32_t sub_intr_key(uint32_t intno, uint32_t subno) { return (intno << 8) | (subno & 0xffu); }

/// Why an interrupt takes no user handlers, or 0 for the two that do. As recorded on
/// hardware; some interrupts give one code for registering and the other for releasing.
uint32_t interrupt_error(uint32_t intno, bool release) {
    if (intno == kGeInterrupt || intno == kVblankInterrupt) return 0u;
    if (intno >= kInterruptCount) return ERR_ILLEGAL_INTRCODE;
    switch (intno) {
    case 4: case 6: case 21:
        return release ? ERR_NOTFOUND_HANDLER : ERR_ILLEGAL_INTRCODE;
    case 7: case 10: case 12: case 15: case 16: case 17: case 18: case 19: case 20: case 22:
    case 23: case 24: case 26: case 31: case 36: case 50: case 56: case 57: case 58: case 59:
    case 60: case 61: case 65:
        return ERR_ILLEGAL_INTRCODE;
    default:
        return ERR_NOTFOUND_HANDLER;
    }
}

/// The sub-interrupt in $a0/$a1, or nullptr with the error in $v0.
SubIntrState* find_sub_interrupt(CpuContext* ctx) {
    if (ctx->r[4] >= kInterruptCount || ctx->r[5] >= kSubInterruptCount) {
        ctx->r[2] = ERR_ILLEGAL_INTRCODE;
        return nullptr;
    }
    ctx->r[2] = 0u;
    return &g_sub_intr_handlers[sub_intr_key(ctx->r[4], ctx->r[5])];
}

void cpu_resume_intr(CpuContext* ctx) {
    g_interrupts_enabled = (ctx->r[4] & 1u) != 0;
    ctx->r[2] = 0u;
    guest_reschedule();
}

void kuKernelGetModel(CpuContext* ctx) { ctx->r[2] = 1; } // PSP-2000 (Slim)
void kuKernelLoadModule(CpuContext* ctx) { ctx->r[2] = 1; }

// Kernel_Library variants forward to the shared ThreadMan state.
void sceKernelLockLwMutex(CpuContext* ctx) { tm_lock_lwmutex(ctx); }
void sceKernelLockLwMutexCB(CpuContext* ctx) { tm_lock_lwmutex_cb(ctx); }
void sceKernelTryLockLwMutex(CpuContext* ctx) { tm_trylock_lwmutex(ctx); }
void sceKernelTryLockLwMutex600(CpuContext* ctx) { tm_trylock_lwmutex_600(ctx); }
void sceKernelUnlockLwMutex(CpuContext* ctx) { tm_unlock_lwmutex(ctx); }
void sceKernelReferLwMutexStatus(CpuContext* ctx) { tm_refer_lwmutex_status(ctx); }

void sceKernelCheckThreadStack(CpuContext* ctx) { tm_check_thread_stack(ctx); }
void sceKernelExitGame(CpuContext* ctx) { tm_exit_game(ctx); }
void sceKernelGetThreadId(CpuContext* ctx) { tm_get_thread_id(ctx); }
void sceKernelRegisterExitCallback(CpuContext* ctx) { tm_register_exit_callback(ctx); }
void sceKernelGetTlsAddr(CpuContext* ctx) { tm_get_tls_address(ctx); }

void sceKernelMemcpy(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t src = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (ctx->mem && dst != 0 && src != 0 && len > 0 && len <= 0x04000000u) {
        try {
            if (dst > src && dst - src < len) {
                // From the start to the end, as recorded on a PSP: what is copied onto the source is copied again.
                for (uint32_t i = 0; i < len; ++i) ctx->mem->write_u8(dst + i, ctx->mem->read_u8(src + i));
            } else {
                std::vector<uint8_t> tmp(len);
                ctx->mem->read_block(src, tmp.data(), len);
                ctx->mem->write_block(dst, tmp.data(), len);
            }
        } catch (const MemoryAccessError&) {
        }
    }
    ctx->r[2] = dst;
}
void sceKernelMemset(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint8_t val = static_cast<uint8_t>(ctx->r[5] & 0xFFu);
    const uint32_t len = ctx->r[6];
    if (ctx->mem && dst != 0 && len > 0 && len <= 0x04000000u) {
        try {
            std::vector<uint8_t> tmp(len, val);
            ctx->mem->write_block(dst, tmp.data(), len);
        } catch (const MemoryAccessError&) {
        }
    }
    ctx->r[2] = dst;
}

// Genuine return trampolines (would normally restore a saved thread context
// from kernel stack) are not modelled; the runtime unwinds guest calls itself.
void sceKernelReturnFromCallback(CpuContext* ctx) { ctx->r[2] = 0u; }
void sceKernelReturnFromChangeStack(CpuContext* ctx) { ctx->r[2] = 0u; }
void sceKernelReturnFromTimerHandler(CpuContext* ctx) { ctx->r[2] = 0u; }

} // namespace

// ---------------------------------------------------------------------------
// Shared InterruptManager entry points (also wired into
// InterruptManagerForKernel by sce_kernel_drivers.cpp).
// ---------------------------------------------------------------------------
void sceKernelCpuSuspendIntr(CpuContext* ctx) {
    ctx->r[2] = g_interrupts_enabled ? 1u : 0u;
    g_interrupts_enabled = false;
}

void sceKernelCpuResumeIntr(CpuContext* ctx) { cpu_resume_intr(ctx); }
void sceKernelCpuResumeIntrWithSync(CpuContext* ctx) { cpu_resume_intr(ctx); }

void sceKernelIsCpuIntrEnable(CpuContext* ctx) { ctx->r[2] = g_interrupts_enabled ? 1u : 0u; }
/// Tells whether the state returned by sceKernelCpuSuspendIntr stands for "suspended".
void sceKernelIsCpuIntrSuspended(CpuContext* ctx) { ctx->r[2] = ctx->r[4] == 0u ? 1u : 0u; }

void sceKernelIsIntrContext(CpuContext* ctx) {
    ctx->r[2] = guest_in_interrupt() ? 1u : 0u;
}

/// The registered handler of the interrupt in $a0, or nullptr with the error in $v0.
IntrHandlerState* find_interrupt(CpuContext* ctx) {
    const auto it = g_intr_handlers.find(ctx->r[4]);
    ctx->r[2] = ctx->r[4] >= kInterruptCount  ? ERR_ILLEGAL_INTRCODE
                : it == g_intr_handlers.end() ? ERR_NOTFOUND_HANDLER
                                              : 0u;
    return ctx->r[2] == 0u ? &it->second : nullptr;
}

void sceKernelDisableIntr(CpuContext* ctx) {
    if (IntrHandlerState* const state = find_interrupt(ctx)) state->enabled = false;
}

void sceKernelEnableIntr(CpuContext* ctx) {
    if (IntrHandlerState* const state = find_interrupt(ctx)) state->enabled = true;
}

void sceKernelRegisterIntrHandler(CpuContext* ctx) {
    if (ctx->r[4] >= kInterruptCount || ctx->r[6] == 0) {
        ctx->r[2] = ERR_ILLEGAL_INTRCODE;
        return;
    }
    const bool added = g_intr_handlers.try_emplace(ctx->r[4], IntrHandlerState{ctx->r[6], ctx->r[7], true}).second;
    ctx->r[2] = added ? 0u : ERR_FOUND_HANDLER;
}

void sceKernelReleaseIntrHandler(CpuContext* ctx) {
    if (find_interrupt(ctx)) g_intr_handlers.erase(ctx->r[4]);
}

void sceKernelRegisterSubIntrHandler(CpuContext* ctx) {
    const uint32_t intno = ctx->r[4], subno = ctx->r[5];
    ctx->r[2] = interrupt_error(intno, false);
    if (ctx->r[2] != 0u) return;
    if (subno >= kUserSubInterruptCount) {
        // The kernel's own vblank handlers.
        const bool taken = (subno >= 18 && subno <= 20) || (subno >= 24 && subno <= 26);
        ctx->r[2] = taken ? ERR_FOUND_HANDLER : ERR_ILLEGAL_INTRCODE;
        return;
    }
    SubIntrState& state = g_sub_intr_handlers[sub_intr_key(intno, subno)];
    if (state.handler != 0) {
        ctx->r[2] = ERR_FOUND_HANDLER;
        return;
    }
    state.handler = ctx->r[6];
    state.arg = ctx->r[7];
    state.occurred = false;
}

void sceKernelReleaseSubIntrHandler(CpuContext* ctx) {
    ctx->r[2] = interrupt_error(ctx->r[4], true);
    if (ctx->r[2] != 0u) return;
    SubIntrState* const state = find_sub_interrupt(ctx);
    if (!state) return;
    if (state->handler == 0) {
        ctx->r[2] = ERR_NOTFOUND_HANDLER;
        return;
    }
    *state = {}; // also disables it
}

void sceKernelEnableSubIntr(CpuContext* ctx) {
    if (SubIntrState* const state = find_sub_interrupt(ctx)) {
        state->enabled = true;
        state->suspended = false;
    }
}

void sceKernelDisableSubIntr(CpuContext* ctx) {
    if (SubIntrState* const state = find_sub_interrupt(ctx)) state->enabled = false;
}

void sceKernelSuspendSubIntr(CpuContext* ctx) {
    if (SubIntrState* const state = find_sub_interrupt(ctx)) state->suspended = true;
}

void sceKernelResumeSubIntr(CpuContext* ctx) {
    if (SubIntrState* const state = find_sub_interrupt(ctx)) state->suspended = false;
}

void sceKernelIsSubInterruptOccurred(CpuContext* ctx) {
    auto it = g_sub_intr_handlers.find(sub_intr_key(ctx->r[4], ctx->r[5]));
    ctx->r[2] = (it != g_sub_intr_handlers.end() && it->second.occurred && !it->second.suspended)
                    ? 1u
                    : 0u;
}

// sceKernelRegisterUserSpaceIntrStack(address, size, argument), as documented by uOFW (interruptman.c). AnyPSP's
// handlers have a stack of their own, so only the checks matter.
void sceKernelRegisterUserSpaceIntrStack(CpuContext* ctx) {
    constexpr uint32_t kSize = 0x2000, kErrSize = 0x80000104u, kErrStack = 0x8002006Cu, kErrAlreadySet = 0x8002006Du;
    if (ctx->r[5] != kSize) {
        ctx->r[2] = kErrSize;
    } else if (g_user_intr_stack != 0u) {
        ctx->r[2] = kErrAlreadySet;
    } else if (((ctx->r[4] | ctx->r[6]) & 0x80000000u) != 0u) {
        ctx->r[2] = kErrStack;
    } else {
        g_user_intr_stack = ctx->r[4] + kSize;
        ctx->r[2] = 0u;
    }
}

/// The function for programs always fails (uOFW interruptman.c, PPSSPP).
void QueryIntrHandlerInfo(CpuContext* ctx) { ctx->r[2] = 0x80020001u; }

// sceKernelCallSubIntrHandler(interrupt, number, first, third): calls a handler at once, as documented by uOFW. The
// handler's own argument comes second.
void sceKernelCallSubIntrHandler(CpuContext* ctx) {
    const auto it = g_sub_intr_handlers.find(sub_intr_key(ctx->r[4], ctx->r[5]));
    if (ctx->r[4] >= kInterruptCount || ctx->r[5] >= kSubInterruptCount || it == g_sub_intr_handlers.end() ||
        it->second.handler == 0u) {
        ctx->r[2] = ERR_NOTFOUND_HANDLER;
        return;
    }
    ctx->r[2] = call_guest_interrupt(ctx, it->second.handler, ctx->r[6], it->second.arg, ctx->r[7]);
}

// InterruptManagerForKernel shares the exact same handlers as Kernel_Library
// and InterruptManager (see kernel_interrupts.hpp). Called from
// register_sce_kernel_drivers.
void reg_interrupt_kernel_aliases(nid::NidRegistry& reg) {
    reg.register_by_name("InterruptManagerForKernel", "sceKernelCheckThreadStack", &sceKernelCheckThreadStack, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelCpuResumeIntr", &sceKernelCpuResumeIntr, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelCpuResumeIntrWithSync", &sceKernelCpuResumeIntrWithSync, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelCpuSuspendIntr", &sceKernelCpuSuspendIntr, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelDisableIntr", &sceKernelDisableIntr, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelEnableIntr", &sceKernelEnableIntr, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelExitGame", &sceKernelExitGame, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelGetThreadId", &sceKernelGetThreadId, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelGetTlsAddr", &sceKernelGetTlsAddr, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelIsCpuIntrEnable", &sceKernelIsCpuIntrEnable, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelIsCpuIntrSuspended", &sceKernelIsCpuIntrSuspended, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelIsIntrContext", &sceKernelIsIntrContext, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelLockLwMutex", &sceKernelLockLwMutex, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelLockLwMutexCB", &sceKernelLockLwMutexCB, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelMemcpy", &sceKernelMemcpy, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelMemset", &sceKernelMemset, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelReferLwMutexStatus", &sceKernelReferLwMutexStatus, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelRegisterExitCallback", &sceKernelRegisterExitCallback, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelRegisterIntrHandler", &sceKernelRegisterIntrHandler, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelReleaseIntrHandler", &sceKernelReleaseIntrHandler, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelTryLockLwMutex", &sceKernelTryLockLwMutex, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelTryLockLwMutex_600", &sceKernelTryLockLwMutex600, true);
    reg.register_by_name("InterruptManagerForKernel", "sceKernelUnlockLwMutex", &sceKernelUnlockLwMutex, true);
}

bool cpu_interrupts_enabled() { return g_interrupts_enabled; }
void enable_cpu_interrupts() {
    g_interrupts_enabled = true;
}
void reset_sub_interrupts() {
    g_sub_intr_handlers.clear();
    g_user_intr_stack = 0;
}

bool has_sub_interrupt_handler(uint32_t interrupt) {
    for (uint32_t sub = 0; sub < kSubInterruptCount; ++sub) {
        const auto it = g_sub_intr_handlers.find(sub_intr_key(interrupt, sub));
        if (it != g_sub_intr_handlers.end() && it->second.active()) return true;
    }
    return false;
}

void raise_sub_interrupts(CpuContext* ctx, uint32_t interrupt) {
    // Looked up one by one: a handler can enable, disable or release the later ones.
    for (uint32_t sub = 0; sub < kSubInterruptCount; ++sub) {
        const auto it = g_sub_intr_handlers.find(sub_intr_key(interrupt, sub));
        if (it == g_sub_intr_handlers.end() || !it->second.active()) continue;
        it->second.occurred = true;
        call_guest_interrupt(ctx, it->second.handler, sub, it->second.arg);
    }
}

void register_kernel_library(nid::NidRegistry& reg) {
    reg.register_by_name("Kernel_Library", "sceKernelCpuSuspendIntr", &sceKernelCpuSuspendIntr, true);
    reg.register_by_name("Kernel_Library", "sceKernelCpuResumeIntr", &sceKernelCpuResumeIntr, true);
    reg.register_by_name("Kernel_Library", "sceKernelCpuResumeIntrWithSync", &sceKernelCpuResumeIntrWithSync, true);
    reg.register_by_name("Kernel_Library", "sceKernelLockLwMutex", &sceKernelLockLwMutex, true);
    reg.register_by_name("Kernel_Library", "sceKernelTryLockLwMutex", &sceKernelTryLockLwMutex, true);
    reg.register_by_name("Kernel_Library", "sceKernelUnlockLwMutex", &sceKernelUnlockLwMutex, true);
    reg.register_by_name("InterruptManager", "sceKernelRegisterSubIntrHandler", &sceKernelRegisterSubIntrHandler, true);
    reg.register_by_name("InterruptManager", "sceKernelReleaseSubIntrHandler", &sceKernelReleaseSubIntrHandler, true);
    reg.register_by_name("InterruptManager", "sceKernelEnableSubIntr", &sceKernelEnableSubIntr, true);
    reg.register_by_name("InterruptManager", "sceKernelDisableSubIntr", &sceKernelDisableSubIntr, true);
    // Documented model selector: this emulator presents itself as a PSP-2000.
    reg.register_by_name("KUBridge", "kuKernelGetModel", &kuKernelGetModel, true);
    // Stub: module loading through KUBridge is not implemented (no real module
    // image is loaded; returns a synthetic UID 1 like other module stubs).
    reg.register_by_name("KUBridge", "kuKernelLoadModule", &kuKernelLoadModule, false);
    reg.register_by_name("Kernel_Library", "sceKernelCheckThreadStack", &sceKernelCheckThreadStack, true);
    reg.register_by_name("Kernel_Library", "sceKernelExitGame", &sceKernelExitGame, true);
    reg.register_by_name("Kernel_Library", "sceKernelGetThreadId", &sceKernelGetThreadId, true);
    // Stub: thread-local storage pool addresses are not allocated yet; returns 0.
    reg.register_by_name("Kernel_Library", "sceKernelGetTlsAddr", &sceKernelGetTlsAddr, true);
    reg.register_by_name("Kernel_Library", "sceKernelIsCpuIntrEnable", &sceKernelIsCpuIntrEnable, true);
    reg.register_by_name("Kernel_Library", "sceKernelIsCpuIntrSuspended", &sceKernelIsCpuIntrSuspended, true);
    reg.register_by_name("Kernel_Library", "sceKernelLockLwMutexCB", &sceKernelLockLwMutexCB, true);
    reg.register_by_name("Kernel_Library", "sceKernelMemcpy", &sceKernelMemcpy, true);
    reg.register_by_name("Kernel_Library", "sceKernelMemset", &sceKernelMemset, true);
    reg.register_by_name("Kernel_Library", "sceKernelReferLwMutexStatus", &sceKernelReferLwMutexStatus, true);
    reg.register_by_name("Kernel_Library", "sceKernelRegisterExitCallback", &sceKernelRegisterExitCallback, true);
    reg.register_by_name("Kernel_Library", "sceKernelTryLockLwMutex_600", &sceKernelTryLockLwMutex600, true);
    reg.register_by_name("InterruptManager", "QueryIntrHandlerInfo", &QueryIntrHandlerInfo, true);
    reg.register_by_name("InterruptManager", "sceKernelIsSubInterruptOccurred", &sceKernelIsSubInterruptOccurred, true);
    reg.register_by_name("InterruptManager", "sceKernelRegisterUserSpaceIntrStack", &sceKernelRegisterUserSpaceIntrStack, true);
    reg.register_by_name("InterruptManager", "sceKernelResumeSubIntr", &sceKernelResumeSubIntr, true);
    reg.register_by_name("InterruptManager", "sceKernelSuspendSubIntr", &sceKernelSuspendSubIntr, true);
}

} // namespace anypsp::prx
