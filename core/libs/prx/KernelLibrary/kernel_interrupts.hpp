#pragma once

#include <cstdint>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

// InterruptManager implementations shared between Kernel_Library and the
// InterruptManagerForKernel aliases registered in sce_kernel_drivers.cpp.
void sceKernelCpuSuspendIntr(CpuContext* ctx);
void sceKernelCpuResumeIntr(CpuContext* ctx);
void sceKernelCpuResumeIntrWithSync(CpuContext* ctx);
void sceKernelIsCpuIntrEnable(CpuContext* ctx);
void sceKernelIsCpuIntrSuspended(CpuContext* ctx);
void sceKernelIsIntrContext(CpuContext* ctx);
void sceKernelRegisterIntrHandler(CpuContext* ctx);
void sceKernelReleaseIntrHandler(CpuContext* ctx);
void sceKernelEnableIntr(CpuContext* ctx);
void sceKernelDisableIntr(CpuContext* ctx);
void sceKernelRegisterSubIntrHandler(CpuContext* ctx);
void sceKernelReleaseSubIntrHandler(CpuContext* ctx);
void sceKernelEnableSubIntr(CpuContext* ctx);
void sceKernelDisableSubIntr(CpuContext* ctx);
void sceKernelSuspendSubIntr(CpuContext* ctx);
void sceKernelResumeSubIntr(CpuContext* ctx);
void sceKernelIsSubInterruptOccurred(CpuContext* ctx);
void sceKernelRegisterUserSpaceIntrStack(CpuContext* ctx);
void sceKernelCallSubIntrHandler(CpuContext* ctx);
void QueryIntrHandlerInfo(CpuContext* ctx);

constexpr uint32_t kVblankInterrupt = 30; // PSP_VBLANK_INT

/// False between sceKernelCpuSuspendIntr and sceKernelCpuResumeIntr.
bool cpu_interrupts_enabled();
void enable_cpu_interrupts();
void reset_sub_interrupts();

/// True if an enabled sub-interrupt handler is waiting for `interrupt`.
bool has_sub_interrupt_handler(uint32_t interrupt);

/// Runs the enabled handlers of `interrupt` as handler(sub, arg).
void raise_sub_interrupts(CpuContext* ctx, uint32_t interrupt);

} // namespace anypsp::prx
