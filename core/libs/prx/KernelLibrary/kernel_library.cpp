#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <vector>

namespace anypsp::prx {
namespace {

void sceKernelCpuSuspendIntr(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelCpuResumeIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelCpuResumeIntrWithSync(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelLockLwMutex(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelTryLockLwMutex(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelUnlockLwMutex(CpuContext* ctx) { ctx->r[2] = 0; }

void sceKernelRegisterSubIntrHandler(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelReleaseSubIntrHandler(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelEnableSubIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDisableSubIntr(CpuContext* ctx) { ctx->r[2] = 0; }

void kuKernelGetModel(CpuContext* ctx) { ctx->r[2] = 1; } // PSP-2000 (Slim)
void kuKernelLoadModule(CpuContext* ctx) { ctx->r[2] = 1; }

// Additional Kernel_Library
void sceKernelCheckThreadStack(CpuContext* ctx) { ctx->r[2] = 0x10000u; }
void sceKernelExitGame(CpuContext* ctx) { ctx->halted = true; ctx->r[2] = 0; }
void sceKernelGetThreadId(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelGetTlsAddr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelIsCpuIntrEnable(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelIsCpuIntrSuspended(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelLockLwMutexCB(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelTryLockLwMutex_600(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelReferLwMutexStatus(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelRegisterExitCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelMemcpy(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t src = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (ctx->mem && dst != 0 && src != 0 && len > 0) {
        std::vector<uint8_t> tmp(len);
        ctx->mem->read_block(src, tmp.data(), len);
        ctx->mem->write_block(dst, tmp.data(), len);
    }
    ctx->r[2] = dst;
}
void sceKernelMemset(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint8_t val = static_cast<uint8_t>(ctx->r[5] & 0xFFu);
    const uint32_t len = ctx->r[6];
    if (ctx->mem && dst != 0 && len > 0) {
        std::vector<uint8_t> tmp(len, val);
        ctx->mem->write_block(dst, tmp.data(), len);
    }
    ctx->r[2] = dst;
}

// Additional InterruptManager
void QueryIntrHandlerInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelIsSubInterruptOccurred(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelRegisterUserSpaceIntrStack(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelResumeSubIntr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelSuspendSubIntr(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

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
    reg.register_by_name("KUBridge", "kuKernelGetModel", &kuKernelGetModel, true);
    reg.register_by_name("KUBridge", "kuKernelLoadModule", &kuKernelLoadModule, true);
    reg.register_by_name("Kernel_Library", "sceKernelCheckThreadStack", &sceKernelCheckThreadStack, true);
    reg.register_by_name("Kernel_Library", "sceKernelExitGame", &sceKernelExitGame, true);
    reg.register_by_name("Kernel_Library", "sceKernelGetThreadId", &sceKernelGetThreadId, true);
    reg.register_by_name("Kernel_Library", "sceKernelGetTlsAddr", &sceKernelGetTlsAddr, true);
    reg.register_by_name("Kernel_Library", "sceKernelIsCpuIntrEnable", &sceKernelIsCpuIntrEnable, true);
    reg.register_by_name("Kernel_Library", "sceKernelIsCpuIntrSuspended", &sceKernelIsCpuIntrSuspended, true);
    reg.register_by_name("Kernel_Library", "sceKernelLockLwMutexCB", &sceKernelLockLwMutexCB, true);
    reg.register_by_name("Kernel_Library", "sceKernelMemcpy", &sceKernelMemcpy, true);
    reg.register_by_name("Kernel_Library", "sceKernelMemset", &sceKernelMemset, true);
    reg.register_by_name("Kernel_Library", "sceKernelReferLwMutexStatus", &sceKernelReferLwMutexStatus, true);
    reg.register_by_name("Kernel_Library", "sceKernelRegisterExitCallback", &sceKernelRegisterExitCallback, true);
    reg.register_by_name("Kernel_Library", "sceKernelTryLockLwMutex_600", &sceKernelTryLockLwMutex_600, true);
    reg.register_by_name("InterruptManager", "QueryIntrHandlerInfo", &QueryIntrHandlerInfo, true);
    reg.register_by_name("InterruptManager", "sceKernelIsSubInterruptOccurred", &sceKernelIsSubInterruptOccurred, true);
    reg.register_by_name("InterruptManager", "sceKernelRegisterUserSpaceIntrStack", &sceKernelRegisterUserSpaceIntrStack, true);
    reg.register_by_name("InterruptManager", "sceKernelResumeSubIntr", &sceKernelResumeSubIntr, true);
    reg.register_by_name("InterruptManager", "sceKernelSuspendSubIntr", &sceKernelSuspendSubIntr, true);
}

} // namespace anypsp::prx
