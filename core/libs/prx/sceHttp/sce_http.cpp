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

// Additional sceHttp
void sceHttpAbortRequest(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpAddCookie(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpCreateConnection(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_conn++); }
void sceHttpCreateRequest(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_req++); }
void sceHttpDeleteHeader(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableAuth(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableCookie(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableKeepAlive(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableNagle(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableRedirect(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableAuth(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableNagle(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableRedirect(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpInitCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEndCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpGetAllHeader(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0);
    ctx->r[2] = 0;
}
void sceHttpGetNetworkErrno(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceHttpGetNetworkPspError(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceHttpGetProxy(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetProxy(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetAuthInfoCB(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetAuthInfoCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetConnectTimeOut(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetMallocFunction(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetRedirectCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetResolveRetry(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsDisableOption(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsEnableOption(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsGetSslError(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceHttpsInitWithPath(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsSetSslCallback(CpuContext* ctx) { ctx->r[2] = 0; }

// Additional sceSsl
void sceSslGetIssuerName(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetKeyUsage(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetNameEntryCount(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetNameEntryInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetNotAfter(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetNotBefore(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetSerialNumber(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetSubjectName(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSslGetUsedMemoryCurrent(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], 0);
    ctx->r[2] = 0;
}
void sceSslGetUsedMemoryMax(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], 0);
    ctx->r[2] = 0;
}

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
    reg.register_by_name("sceHttp", "sceHttpAbortRequest", &sceHttpAbortRequest, true);
    reg.register_by_name("sceHttp", "sceHttpAddCookie", &sceHttpAddCookie, true);
    reg.register_by_name("sceHttp", "sceHttpCreateConnection", &sceHttpCreateConnection, true);
    reg.register_by_name("sceHttp", "sceHttpCreateRequest", &sceHttpCreateRequest, true);
    reg.register_by_name("sceHttp", "sceHttpDeleteHeader", &sceHttpDeleteHeader, true);
    reg.register_by_name("sceHttp", "sceHttpDisableAuth", &sceHttpDisableAuth, true);
    reg.register_by_name("sceHttp", "sceHttpDisableCache", &sceHttpDisableCache, true);
    reg.register_by_name("sceHttp", "sceHttpDisableCookie", &sceHttpDisableCookie, true);
    reg.register_by_name("sceHttp", "sceHttpDisableKeepAlive", &sceHttpDisableKeepAlive, true);
    reg.register_by_name("sceHttp", "sceHttpDisableNagle", &sceHttpDisableNagle, true);
    reg.register_by_name("sceHttp", "sceHttpDisableRedirect", &sceHttpDisableRedirect, true);
    reg.register_by_name("sceHttp", "sceHttpEnableAuth", &sceHttpEnableAuth, true);
    reg.register_by_name("sceHttp", "sceHttpEnableCache", &sceHttpEnableCache, true);
    reg.register_by_name("sceHttp", "sceHttpEnableNagle", &sceHttpEnableNagle, true);
    reg.register_by_name("sceHttp", "sceHttpEnableRedirect", &sceHttpEnableRedirect, true);
    reg.register_by_name("sceHttp", "sceHttpEndCache", &sceHttpEndCache, true);
    reg.register_by_name("sceHttp", "sceHttpGetAllHeader", &sceHttpGetAllHeader, true);
    reg.register_by_name("sceHttp", "sceHttpGetNetworkErrno", &sceHttpGetNetworkErrno, true);
    reg.register_by_name("sceHttp", "sceHttpGetNetworkPspError", &sceHttpGetNetworkPspError, true);
    reg.register_by_name("sceHttp", "sceHttpGetProxy", &sceHttpGetProxy, true);
    reg.register_by_name("sceHttp", "sceHttpInitCache", &sceHttpInitCache, true);
    reg.register_by_name("sceHttp", "sceHttpSetAuthInfoCB", &sceHttpSetAuthInfoCB, true);
    reg.register_by_name("sceHttp", "sceHttpSetAuthInfoCallback", &sceHttpSetAuthInfoCallback, true);
    reg.register_by_name("sceHttp", "sceHttpSetConnectTimeOut", &sceHttpSetConnectTimeOut, true);
    reg.register_by_name("sceHttp", "sceHttpSetMallocFunction", &sceHttpSetMallocFunction, true);
    reg.register_by_name("sceHttp", "sceHttpSetProxy", &sceHttpSetProxy, true);
    reg.register_by_name("sceHttp", "sceHttpSetRedirectCallback", &sceHttpSetRedirectCallback, true);
    reg.register_by_name("sceHttp", "sceHttpSetResolveRetry", &sceHttpSetResolveRetry, true);
    reg.register_by_name("sceHttp", "sceHttpsDisableOption", &sceHttpsDisableOption, true);
    reg.register_by_name("sceHttp", "sceHttpsEnableOption", &sceHttpsEnableOption, true);
    reg.register_by_name("sceHttp", "sceHttpsGetSslError", &sceHttpsGetSslError, true);
    reg.register_by_name("sceHttp", "sceHttpsInitWithPath", &sceHttpsInitWithPath, true);
    reg.register_by_name("sceHttp", "sceHttpsSetSslCallback", &sceHttpsSetSslCallback, true);
    reg.register_by_name("sceSsl", "sceSslGetIssuerName", &sceSslGetIssuerName, true);
    reg.register_by_name("sceSsl", "sceSslGetKeyUsage", &sceSslGetKeyUsage, true);
    reg.register_by_name("sceSsl", "sceSslGetNameEntryCount", &sceSslGetNameEntryCount, true);
    reg.register_by_name("sceSsl", "sceSslGetNameEntryInfo", &sceSslGetNameEntryInfo, true);
    reg.register_by_name("sceSsl", "sceSslGetNotAfter", &sceSslGetNotAfter, true);
    reg.register_by_name("sceSsl", "sceSslGetNotBefore", &sceSslGetNotBefore, true);
    reg.register_by_name("sceSsl", "sceSslGetSerialNumber", &sceSslGetSerialNumber, true);
    reg.register_by_name("sceSsl", "sceSslGetSubjectName", &sceSslGetSubjectName, true);
    reg.register_by_name("sceSsl", "sceSslGetUsedMemoryCurrent", &sceSslGetUsedMemoryCurrent, true);
    reg.register_by_name("sceSsl", "sceSslGetUsedMemoryMax", &sceSslGetUsedMemoryMax, true);
}

} // namespace anypsp::prx
