#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

int32_t g_next_tmpl = 1;
int32_t g_next_conn = 1;
int32_t g_next_req = 1;

void sceHttpInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpCreateTemplate(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_tmpl++); }
void sceHttpDeleteTemplate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpCreateConnectionWithURL(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_conn++); }
void sceHttpDeleteConnection(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpCreateRequestWithURL(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_req++); }
void sceHttpDeleteRequest(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSendRequest(CpuContext* ctx) { ctx->r[2] = 0x80431001u; } // offline
void sceHttpReadData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpGetStatusCode(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceHttpGetContentLength(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5] + 0, 0);
        ctx->mem->write_u32(ctx->r[5] + 4, 0);
    }
    ctx->r[2] = 0;
}
void sceHttpSetRecvTimeOut(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetResolveTimeOut(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetSendTimeOut(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableCookie(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableKeepAlive(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpAddExtraHeader(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSaveSystemCookie(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpLoadSystemCookie(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsLoadDefaultCert(CpuContext* ctx) { ctx->r[2] = 0; }

void sceSslInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslEnd(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_http(nid::NidRegistry& reg) {
    reg.register_by_name("sceHttp", "sceHttpInit", &sceHttpInit, true);
    reg.register_by_name("sceHttp", "sceHttpEnd", &sceHttpEnd, true);
    reg.register_by_name("sceHttp", "sceHttpCreateTemplate", &sceHttpCreateTemplate, true);
    reg.register_by_name("sceHttp", "sceHttpDeleteTemplate", &sceHttpDeleteTemplate, true);
    reg.register_by_name("sceHttp", "sceHttpCreateConnectionWithURL", &sceHttpCreateConnectionWithURL, true);
    reg.register_by_name("sceHttp", "sceHttpDeleteConnection", &sceHttpDeleteConnection, true);
    reg.register_by_name("sceHttp", "sceHttpCreateRequestWithURL", &sceHttpCreateRequestWithURL, true);
    reg.register_by_name("sceHttp", "sceHttpDeleteRequest", &sceHttpDeleteRequest, true);
    reg.register_by_name("sceHttp", "sceHttpSendRequest", &sceHttpSendRequest, true);
    reg.register_by_name("sceHttp", "sceHttpReadData", &sceHttpReadData, true);
    reg.register_by_name("sceHttp", "sceHttpGetStatusCode", &sceHttpGetStatusCode, true);
    reg.register_by_name("sceHttp", "sceHttpGetContentLength", &sceHttpGetContentLength, true);
    reg.register_by_name("sceHttp", "sceHttpSetRecvTimeOut", &sceHttpSetRecvTimeOut, true);
    reg.register_by_name("sceHttp", "sceHttpSetResolveTimeOut", &sceHttpSetResolveTimeOut, true);
    reg.register_by_name("sceHttp", "sceHttpSetSendTimeOut", &sceHttpSetSendTimeOut, true);
    reg.register_by_name("sceHttp", "sceHttpEnableCookie", &sceHttpEnableCookie, true);
    reg.register_by_name("sceHttp", "sceHttpEnableKeepAlive", &sceHttpEnableKeepAlive, true);
    reg.register_by_name("sceHttp", "sceHttpAddExtraHeader", &sceHttpAddExtraHeader, true);
    reg.register_by_name("sceHttp", "sceHttpSaveSystemCookie", &sceHttpSaveSystemCookie, true);
    reg.register_by_name("sceHttp", "sceHttpLoadSystemCookie", &sceHttpLoadSystemCookie, true);
    reg.register_by_name("sceHttp", "sceHttpsInit", &sceHttpsInit, true);
    reg.register_by_name("sceHttp", "sceHttpsEnd", &sceHttpsEnd, true);
    reg.register_by_name("sceHttp", "sceHttpsLoadDefaultCert", &sceHttpsLoadDefaultCert, true);
    reg.register_by_name("sceSsl", "sceSslInit", &sceSslInit, true);
    reg.register_by_name("sceSsl", "sceSslEnd", &sceSslEnd, true);
}

} // namespace anypsp::prx
