#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/scheduler.hpp"

#include <chrono>
#include <thread>

namespace anypsp::prx {
namespace {

Scheduler g_scheduler;

void sceKernelExitGame(CpuContext* ctx) {
    ctx->halted = true;
    ctx->r[2] = 0;
}

void sceKernelCreateThread(CpuContext* ctx) {
    // a0=name, a1=entry, a2=priority, a3=stackSize
    ctx->r[2] = static_cast<uint32_t>(
        g_scheduler.create_thread("guest_thread", ctx->r[5], static_cast<int32_t>(ctx->r[6]), ctx->r[7]));
}

void sceKernelStartThread(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceKernelDelayThread(CpuContext* ctx) {
    const uint32_t usec = ctx->r[4];
    if (usec > 0 && usec <= 100000) {
        std::this_thread::sleep_for(std::chrono::microseconds(usec));
    }
    ctx->r[2] = 0;
}

void sceKernelExitDeleteThread(CpuContext* ctx) {
    ctx->halted = true;
    ctx->r[2] = 0;
}

} // namespace

void register_sce_kernel(nid::NidRegistry& reg) {
    reg.register_by_name("LoadExecForUser", "sceKernelExitGame", &sceKernelExitGame);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateThread", &sceKernelCreateThread);
    reg.register_by_name("ThreadManForUser", "sceKernelStartThread", &sceKernelStartThread);
    reg.register_by_name("ThreadManForUser", "sceKernelDelayThread", &sceKernelDelayThread);
    reg.register_by_name("ThreadManForUser", "sceKernelExitDeleteThread", &sceKernelExitDeleteThread);
}

} // namespace anypsp::prx
