#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// CPU interrupt state. The PSP kernel keeps a per-CPU interrupt enable flag;
// sceKernelCpuSuspendIntr returns the previous state and ResumeIntr restores
// it (see PSPSDK pspkernel.h documentation for these exports).
// ---------------------------------------------------------------------------
bool g_intr_enabled = true;
uint32_t g_intr_suspend_depth = 0;

struct IntrHandlerState {
    uint32_t handler = 0;
    uint32_t arg = 0;
    bool enabled = true;
};
std::unordered_map<uint32_t, IntrHandlerState> g_intr_handlers;

struct SubIntrState {
    uint32_t handler = 0;
    uint32_t arg = 0;
    bool enabled = true;
    bool suspended = false;
    bool occurred = false;
};
std::unordered_map<uint32_t, SubIntrState> g_sub_intr_handlers;
uint32_t g_user_intr_stack = 0;
uint32_t g_user_intr_stack_size = 0;

uint32_t sub_intr_key(uint32_t intno, uint32_t subno) { return (intno << 8) | (subno & 0xffu); }

void cpu_resume_intr(CpuContext* ctx) {
    g_intr_enabled = (ctx->r[4] != 0);
    g_intr_suspend_depth = g_intr_enabled ? 0u : 1u;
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
            std::vector<uint8_t> tmp(len);
            ctx->mem->read_block(src, tmp.data(), len);
            ctx->mem->write_block(dst, tmp.data(), len);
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
    const uint32_t previous = g_intr_enabled ? 1u : 0u;
    g_intr_enabled = false;
    g_intr_suspend_depth = previous ? 1u : (g_intr_suspend_depth + 1u);
    ctx->r[2] = previous;
}

void sceKernelCpuResumeIntr(CpuContext* ctx) { cpu_resume_intr(ctx); }
void sceKernelCpuResumeIntrWithSync(CpuContext* ctx) { cpu_resume_intr(ctx); }

void sceKernelIsCpuIntrEnable(CpuContext* ctx) { ctx->r[2] = g_intr_enabled ? 1u : 0u; }
void sceKernelIsCpuIntrSuspended(CpuContext* ctx) { ctx->r[2] = g_intr_suspend_depth > 0 ? 1u : 0u; }

void sceKernelIsIntrContext(CpuContext* ctx) {
    // Handlers run in guest context, never in a host interrupt context.
    ctx->r[2] = (g_intr_suspend_depth > 0 && !g_intr_enabled) ? 1u : 0u;
}

void sceKernelDisableIntr(CpuContext* ctx) {
    auto& h = g_intr_handlers[ctx->r[4]];
    h.enabled = false;
    ctx->r[2] = 0u;
}

void sceKernelEnableIntr(CpuContext* ctx) {
    auto& h = g_intr_handlers[ctx->r[4]];
    h.enabled = true;
    ctx->r[2] = 0u;
}

void sceKernelRegisterIntrHandler(CpuContext* ctx) {
    IntrHandlerState h;
    h.handler = ctx->r[6];
    h.arg = ctx->r[7];
    h.enabled = true;
    g_intr_handlers[ctx->r[4]] = h;
    ctx->r[2] = 0u;
}

void sceKernelReleaseIntrHandler(CpuContext* ctx) {
    g_intr_handlers.erase(ctx->r[4]);
    ctx->r[2] = 0u;
}

void sceKernelRegisterSubIntrHandler(CpuContext* ctx) {
    SubIntrState h;
    h.handler = ctx->r[6];
    h.arg = ctx->r[7];
    h.enabled = true;
    h.suspended = false;
    g_sub_intr_handlers[sub_intr_key(ctx->r[4], ctx->r[5])] = h;
    ctx->r[2] = 0u;
}

void sceKernelReleaseSubIntrHandler(CpuContext* ctx) {
    g_sub_intr_handlers.erase(sub_intr_key(ctx->r[4], ctx->r[5]));
    ctx->r[2] = 0u;
}

void sceKernelEnableSubIntr(CpuContext* ctx) {
    auto it = g_sub_intr_handlers.find(sub_intr_key(ctx->r[4], ctx->r[5]));
    if (it != g_sub_intr_handlers.end()) {
        it->second.enabled = true;
        it->second.suspended = false;
    }
    ctx->r[2] = 0u;
}

void sceKernelDisableSubIntr(CpuContext* ctx) {
    auto it = g_sub_intr_handlers.find(sub_intr_key(ctx->r[4], ctx->r[5]));
    if (it != g_sub_intr_handlers.end()) {
        it->second.enabled = false;
    }
    ctx->r[2] = 0u;
}

void sceKernelSuspendSubIntr(CpuContext* ctx) {
    auto it = g_sub_intr_handlers.find(sub_intr_key(ctx->r[4], ctx->r[5]));
    if (it != g_sub_intr_handlers.end()) {
        it->second.suspended = true;
    }
    ctx->r[2] = 0u;
}

void sceKernelResumeSubIntr(CpuContext* ctx) {
    auto it = g_sub_intr_handlers.find(sub_intr_key(ctx->r[4], ctx->r[5]));
    if (it != g_sub_intr_handlers.end()) {
        it->second.suspended = false;
    }
    ctx->r[2] = 0u;
}

void sceKernelIsSubInterruptOccurred(CpuContext* ctx) {
    auto it = g_sub_intr_handlers.find(sub_intr_key(ctx->r[4], ctx->r[5]));
    ctx->r[2] = (it != g_sub_intr_handlers.end() && it->second.occurred && !it->second.suspended)
                    ? 1u
                    : 0u;
}

void sceKernelRegisterUserSpaceIntrStack(CpuContext* ctx) {
    g_user_intr_stack = ctx->r[4];
    g_user_intr_stack_size = ctx->r[5];
    ctx->r[2] = 0u;
}

// QueryIntrHandlerInfo(intno, subno, SceKernelIntrHandlerInfo* info):
// writes the registered handler pointer/argument into the guest structure.
void QueryIntrHandlerInfo(CpuContext* ctx) {
    const uint32_t intno = ctx->r[4];
    const uint32_t subno = ctx->r[5];
    const uint32_t info = ctx->r[6];
    auto it = g_sub_intr_handlers.find(sub_intr_key(intno, subno));
    uint32_t handler = 0;
    uint32_t arg = 0;
    if (it != g_sub_intr_handlers.end()) {
        handler = it->second.handler;
        arg = it->second.arg;
    } else {
        auto top = g_intr_handlers.find(intno);
        if (top != g_intr_handlers.end()) {
            handler = top->second.handler;
            arg = top->second.arg;
        }
    }
    if (ctx->mem && info != 0) {
        try {
            ctx->mem->write_u32(info + 0, intno);
            ctx->mem->write_u32(info + 4, subno);
            ctx->mem->write_u32(info + 8, handler);
            ctx->mem->write_u32(info + 12, arg);
        } catch (const MemoryAccessError&) {
            ctx->r[2] = 0x8002006au; // SCE_KERNEL_ERROR_ILLEGAL_ADDR
            return;
        }
    }
    ctx->r[2] = 0u;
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

bool cpu_interrupts_enabled() { return g_intr_enabled; }
void enable_cpu_interrupts() {
    g_intr_enabled = true;
    g_intr_suspend_depth = 0;
}

bool has_sub_interrupt_handler(uint32_t interrupt) {
    for (const auto& [key, state] : g_sub_intr_handlers) {
        if ((key & ~0xffu) == sub_intr_key(interrupt, 0) && state.handler != 0 && state.enabled && !state.suspended)
            return true;
    }
    return false;
}

void raise_sub_interrupts(CpuContext* ctx, uint32_t interrupt) {
    std::vector<uint32_t> keys; // handlers may register or release handlers
    for (const auto& [key, state] : g_sub_intr_handlers) {
        if ((key & ~0xffu) == sub_intr_key(interrupt, 0) && state.handler != 0 && state.enabled && !state.suspended)
            keys.push_back(key);
    }
    std::sort(keys.begin(), keys.end());
    for (const uint32_t key : keys) {
        const auto it = g_sub_intr_handlers.find(key);
        if (it == g_sub_intr_handlers.end()) continue;
        it->second.occurred = true;
        call_guest_interrupt(ctx, it->second.handler, key & 0xffu, it->second.arg);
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
