#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

void sceNetInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetFreeThreadinfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetThreadAbort(CpuContext* ctx) { ctx->r[2] = 0; }

void sceNetInetInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetGetErrno(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetClose(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetRecv(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetSend(CpuContext* ctx) { ctx->r[2] = ctx->r[6]; }
void sceNetInetSetsockopt(CpuContext* ctx) { ctx->r[2] = 0; }

void sceNetApctlInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlDisconnect(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlGetState(CpuContext* ctx) { ctx->r[2] = 0; } // Disconnected

} // namespace

void register_sce_net(nid::NidRegistry& reg) {
    reg.register_by_name("sceNet", "sceNetInit", &sceNetInit, true);
    reg.register_by_name("sceNet", "sceNetTerm", &sceNetTerm, true);
    reg.register_by_name("sceNet", "sceNetFreeThreadinfo", &sceNetFreeThreadinfo, true);
    reg.register_by_name("sceNet", "sceNetThreadAbort", &sceNetThreadAbort, true);
    reg.register_by_name("sceNetInet", "sceNetInetInit", &sceNetInetInit, true);
    reg.register_by_name("sceNetInet", "sceNetInetTerm", &sceNetInetTerm, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetErrno", &sceNetInetGetErrno, true);
    reg.register_by_name("sceNetInet", "sceNetInetClose", &sceNetInetClose, true);
    reg.register_by_name("sceNetInet", "sceNetInetRecv", &sceNetInetRecv, true);
    reg.register_by_name("sceNetInet", "sceNetInetSend", &sceNetInetSend, true);
    reg.register_by_name("sceNetInet", "sceNetInetSetsockopt", &sceNetInetSetsockopt, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlInit", &sceNetApctlInit, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlTerm", &sceNetApctlTerm, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDisconnect", &sceNetApctlDisconnect, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetState", &sceNetApctlGetState, true);
}

} // namespace anypsp::prx
