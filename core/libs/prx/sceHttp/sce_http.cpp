#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>

namespace anypsp::prx {
namespace {

// Templates, connections and requests. A connection is made from a template and a request from a
// connection. The highest byte of an id is its kind, the rest the lowest free number. Which call
// accepts which kind, and the errors: pspautotests net/http/ids.
enum class Kind : uint32_t { Template = 0, Connection = 1, Request = 2 };
constexpr uint32_t kNoSuchHeader = 0x80431025u, kNotSent = 0x80431065u, kHasRequests = 0x80431067u,
                   kNoSuchId = 0x80431100u, kNoDnsServer = 0x80410402u;

struct HttpObject {
    uint32_t parent = 0;
    std::map<std::string, std::string> headers;
};
std::map<uint32_t, HttpObject> g_objects;

bool is_live(uint32_t id, std::initializer_list<Kind> kinds) {
    return g_objects.contains(id) &&
           std::any_of(kinds.begin(), kinds.end(), [&](Kind kind) { return id >> 24 == static_cast<uint32_t>(kind); });
}

uint32_t create(Kind kind, uint32_t parent) {
    uint32_t id = (static_cast<uint32_t>(kind) << 24) + 1u;
    while (g_objects.contains(id)) ++id;
    g_objects[id].parent = parent;
    return id;
}

/// For calls that only change a setting of these kinds of objects.
uint32_t setting_result(uint32_t id, std::initializer_list<Kind> kinds) { return is_live(id, kinds) ? 0u : kNoSuchId; }

void sceHttpInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnd(CpuContext* ctx) {
    g_objects.clear();
    ctx->r[2] = 0;
}
void sceHttpCreateTemplate(CpuContext* ctx) { ctx->r[2] = create(Kind::Template, 0); }
void sceHttpDeleteTemplate(CpuContext* ctx) {
    // Its connections go on without it.
    ctx->r[2] = setting_result(ctx->r[4], {Kind::Template});
    if (ctx->r[2] == 0u) g_objects.erase(ctx->r[4]);
}
void sceHttpCreateConnection(CpuContext* ctx) {
    ctx->r[2] = is_live(ctx->r[4], {Kind::Template}) ? create(Kind::Connection, ctx->r[4]) : kNoSuchId;
}
void sceHttpCreateConnectionWithURL(CpuContext* ctx) { sceHttpCreateConnection(ctx); }
void sceHttpDeleteConnection(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    ctx->r[2] = setting_result(id, {Kind::Connection});
    if (ctx->r[2] != 0u) return;
    if (std::any_of(g_objects.begin(), g_objects.end(), [&](const auto& object) { return object.second.parent == id; })) {
        ctx->r[2] = kHasRequests;
        return;
    }
    g_objects.erase(id);
}
void sceHttpCreateRequest(CpuContext* ctx) {
    ctx->r[2] = is_live(ctx->r[4], {Kind::Connection}) ? create(Kind::Request, ctx->r[4]) : kNoSuchId;
}
void sceHttpCreateRequestWithURL(CpuContext* ctx) { sceHttpCreateRequest(ctx); }
void sceHttpDeleteRequest(CpuContext* ctx) {
    ctx->r[2] = setting_result(ctx->r[4], {Kind::Request});
    if (ctx->r[2] == 0u) g_objects.erase(ctx->r[4]);
}
void sceHttpSendRequest(CpuContext* ctx) {
    // What a PSP without a connection to the internet answers.
    ctx->r[2] = is_live(ctx->r[4], {Kind::Request}) ? kNoDnsServer : kNoSuchId;
}

/// The answer to a request, which never arrives.
void not_sent(CpuContext* ctx) { ctx->r[2] = is_live(ctx->r[4], {Kind::Request}) ? kNotSent : kNoSuchId; }
void sceHttpReadData(CpuContext* ctx) { not_sent(ctx); }
void sceHttpGetStatusCode(CpuContext* ctx) { not_sent(ctx); }
void sceHttpGetContentLength(CpuContext* ctx) { not_sent(ctx); }
void sceHttpGetAllHeader(CpuContext* ctx) { not_sent(ctx); }
void sceHttpAddExtraHeader(CpuContext* ctx) {
    ctx->r[2] = setting_result(ctx->r[4], {Kind::Template, Kind::Connection, Kind::Request});
    if (ctx->r[2] == 0u) g_objects[ctx->r[4]].headers[ctx->mem->read_cstr(ctx->r[5])] = ctx->mem->read_cstr(ctx->r[6]);
}
void sceHttpDeleteHeader(CpuContext* ctx) {
    ctx->r[2] = setting_result(ctx->r[4], {Kind::Template, Kind::Connection, Kind::Request});
    if (ctx->r[2] == 0u && g_objects[ctx->r[4]].headers.erase(ctx->mem->read_cstr(ctx->r[5])) == 0u) ctx->r[2] = kNoSuchHeader;
}
void sceHttpSetResolveTimeOut(CpuContext* ctx) { ctx->r[2] = setting_result(ctx->r[4], {Kind::Template}); }
void sceHttpSetResolveRetry(CpuContext* ctx) { ctx->r[2] = setting_result(ctx->r[4], {Kind::Template}); }
void sceHttpSetConnectTimeOut(CpuContext* ctx) { ctx->r[2] = setting_result(ctx->r[4], {Kind::Template, Kind::Connection}); }
void sceHttpSetSendTimeOut(CpuContext* ctx) { ctx->r[2] = setting_result(ctx->r[4], {Kind::Template, Kind::Connection}); }
void sceHttpSetRecvTimeOut(CpuContext* ctx) { ctx->r[2] = setting_result(ctx->r[4], {Kind::Template, Kind::Connection}); }

// Not checked against a PSP yet.
void sceHttpEnableCookie(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableKeepAlive(CpuContext* ctx) { ctx->r[2] = 0; }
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
void sceHttpSetMallocFunction(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetRedirectCallback(CpuContext* ctx) { ctx->r[2] = 0; }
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
