#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

void sceKernelStdin(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStdout(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelStderr(CpuContext* ctx) { ctx->r[2] = 2; }
/// A PSP has these five, but they only return an error (uOFW iofilemgr/stdio.c). Programs use
/// sceIoRead and sceIoWrite with the numbers from sceKernelStdin and its siblings.
void stdio_error(CpuContext* ctx) { ctx->r[2] = 0x80020001u; }
/// Does nothing on a PSP (uOFW). It has no result either, so $v0 stays as it is.
void sceKernelStdioSendChar(CpuContext*) {}

} // namespace

void register_stdio_for_user(nid::NidRegistry& reg) {
    reg.register_by_name("StdioForUser", "sceKernelStdin", &sceKernelStdin, true);
    reg.register_by_name("StdioForUser", "sceKernelStdout", &sceKernelStdout, true);
    reg.register_by_name("StdioForUser", "sceKernelStderr", &sceKernelStderr, true);
    reg.register_by_name("StdioForKernel", "sceKernelStdin", &sceKernelStdin, true);
    reg.register_by_name("StdioForKernel", "sceKernelStdout", &sceKernelStdout, true);
    reg.register_by_name("StdioForKernel", "sceKernelStderr", &sceKernelStderr, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioClose", &stdio_error, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioLseek", &stdio_error, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioOpen", &stdio_error, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioRead", &stdio_error, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioSendChar", &sceKernelStdioSendChar, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioWrite", &stdio_error, true);
}

} // namespace anypsp::prx
