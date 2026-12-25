#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <iostream>
#include <vector>

namespace anypsp::prx {
namespace {

void sceKernelStdin(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStdout(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelStderr(CpuContext* ctx) { ctx->r[2] = 2; }
void sceKernelRegisterStdoutPipe(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelRegisterStderrPipe(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStdioOpen(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelStdioClose(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStdioLseek(CpuContext* ctx) { ctx->r[2] = 0; ctx->r[3] = 0; }
void sceKernelStdioRead(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStdioSendChar(CpuContext* ctx) {
    const char c = static_cast<char>(ctx->r[4] & 0xFFu);
    std::cout.put(c);
    std::cout.flush();
    ctx->r[2] = static_cast<uint32_t>(static_cast<unsigned char>(c));
}
void sceKernelStdioWrite(CpuContext* ctx) {
    const uint32_t fd = ctx->r[4];
    const uint32_t buf = ctx->r[5];
    const uint32_t sz = ctx->r[6];
    if (ctx->mem && buf != 0 && sz > 0) {
        std::vector<char> host(sz);
        ctx->mem->read_block(buf, host.data(), sz);
        auto& stream = (fd == 2) ? std::cerr : std::cout;
        stream.write(host.data(), static_cast<std::streamsize>(sz));
        stream.flush();
    }
    ctx->r[2] = sz;
}

} // namespace

void register_stdio_for_user(nid::NidRegistry& reg) {
    reg.register_by_name("StdioForUser", "sceKernelStdin", &sceKernelStdin, true);
    reg.register_by_name("StdioForUser", "sceKernelStdout", &sceKernelStdout, true);
    reg.register_by_name("StdioForUser", "sceKernelStderr", &sceKernelStderr, true);
    reg.register_by_name("StdioForUser", "sceKernelRegisterStderrPipe", &sceKernelRegisterStderrPipe, true);
    reg.register_by_name("StdioForUser", "sceKernelRegisterStdoutPipe", &sceKernelRegisterStdoutPipe, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioClose", &sceKernelStdioClose, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioLseek", &sceKernelStdioLseek, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioOpen", &sceKernelStdioOpen, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioRead", &sceKernelStdioRead, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioSendChar", &sceKernelStdioSendChar, true);
    reg.register_by_name("StdioForUser", "sceKernelStdioWrite", &sceKernelStdioWrite, true);
}

} // namespace anypsp::prx
