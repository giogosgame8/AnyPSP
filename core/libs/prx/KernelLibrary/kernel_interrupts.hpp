#pragma once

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
void QueryIntrHandlerInfo(CpuContext* ctx);

} // namespace anypsp::prx
