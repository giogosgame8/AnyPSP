#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

void sceKernelStdin(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStdout(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelStderr(CpuContext* ctx) { ctx->r[2] = 2; }

} // namespace

void register_stdio_for_user(nid::NidRegistry& reg) {
    reg.register_by_name("StdioForUser", "sceKernelStdin", &sceKernelStdin, true);
    reg.register_by_name("StdioForUser", "sceKernelStdout", &sceKernelStdout, true);
    reg.register_by_name("StdioForUser", "sceKernelStderr", &sceKernelStderr, true);
}

} // namespace anypsp::prx
