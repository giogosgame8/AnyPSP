#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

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
}

} // namespace anypsp::prx
