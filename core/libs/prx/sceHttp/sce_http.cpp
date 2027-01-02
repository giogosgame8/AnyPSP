#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceHttp/http_cookies.hpp"
#include "libs/prx/sceHttp/http_text.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "libs/prx/sceNetInet/inet_stack.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/secure_client.hpp"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// sceHttp: templates, connections and requests, over the sockets of sceNetInet. A connection is made
// from a template and a request from a connection. The highest byte of an id is its kind, the rest the
// lowest free number. Which call accepts which kind, and the errors without a network, follow the
// recordings net/http/ids and net/http/http of pspautotests.
//
// Nobody has recorded a request that gets an answer. That part follows the published rules of HTTP and
// the arguments in PSPSDK's psphttp.h. The other error numbers are those that the public headers of
// the PS Vita give for its own HTTP library: the four that are recorded here are the same there.
//
// For https the computer does the encryption and checks the certificates, not the PSP's own list: that has expired, and the
// servers of today do not speak its versions any more. Only on Windows so far, and not through a proxy.
//
// Cookies follow RFC 6265 and are forgotten when the program stops the library. That they are kept without being asked for
// is taken from JPCSP. The PSP's own list of them, which programs can load and save, has no documented form and stays out.
//
// Left out: passwords, and storing pages.

namespace anypsp::prx {
namespace {

enum class Kind : uint32_t { Template = 0, Connection = 1, Request = 2 };
constexpr uint32_t kNoSuchHeader = 0x80431025u, kNotSent = 0x80431065u, kHasRequests = 0x80431067u, kNoSuchId = 0x80431100u; // recorded
constexpr uint32_t kUnknownScheme = 0x80431061u, kNetworkError = 0x80431063u, kBadResponse = 0x80431064u,
                   kSentAlready = 0x80431066u, kTimedOut = 0x80431068u, kUnknownMethod = 0x8043106bu, kReadOfHead = 0x8043106fu,
                   kNoLength = 0x80431071u, kSslError = 0x80431075u, kAborted = 0x80431080u, kBadUrl = 0x80433060u, kNoMemory = 0x80431077u, kListNotLoaded = 0x80431078u,
                   kTooSmall = 0x80431104u;
constexpr const char* kMethods[] = {"GET", "POST", "HEAD"};
constexpr uint32_t kPost = 1, kHead = 2;
constexpr uint32_t kReplaceHeader = 0;
constexpr uint32_t kMostRedirects = 6; // our choice, as the default times below
constexpr size_t kLongestText = 4096;

struct Settings {
    std::string agent;
    bool version_1_1 = true, redirect = true, cookies = true;
    // In microseconds
    uint64_t resolve_timeout = 10'000'000, connect_timeout = 30'000'000, send_timeout = 120'000'000, receive_timeout = 120'000'000;
    uint32_t resolve_retries = 0;
    bool proxy = false;
    uint32_t proxy_mode = 0;
    std::string proxy_host;
    uint16_t proxy_port = 0;
};

struct HttpObject {
    uint32_t parent = 0;
    Settings settings;       // begin as those of the parent
    http::Headers headers;   // of this object
    http::Headers inherited; // of those that it was made from

    http::Url url; // of connections and requests

    // Requests
    uint32_t method = 0;
    uint64_t length = 0, sent = 0; // of the content
    bool started = false, aborted = false;
    int32_t socket = 0;
    std::unique_ptr<SecureClient> secure; // for https
    std::optional<http::Response> response;
    int32_t network_error = 0;
    uint32_t psp_error = 0;
    uint32_t head_copy = 0; // for the program
};
using Object = std::shared_ptr<HttpObject>;
std::map<uint32_t, Object> g_objects;
http::CookieJar g_cookies;

bool is_live(uint32_t id, std::initializer_list<Kind> kinds) {
    return g_objects.contains(id) &&
           std::any_of(kinds.begin(), kinds.end(), [&](Kind kind) { return id >> 24 == static_cast<uint32_t>(kind); });
}

/// The object if it is of one of these kinds. Otherwise $v0 is set.
Object find(CpuContext* ctx, std::initializer_list<Kind> kinds) {
    if (is_live(ctx->r[4], kinds)) return g_objects[ctx->r[4]];
    ctx->r[2] = kNoSuchId;
    return nullptr;
}
Object find_any(CpuContext* ctx) { return find(ctx, {Kind::Template, Kind::Connection, Kind::Request}); }

uint32_t create(Kind kind, uint32_t parent, Object object) {
    uint32_t id = (static_cast<uint32_t>(kind) << 24) + 1u;
    while (g_objects.contains(id)) ++id;
    object->parent = parent;
    g_objects[id] = std::move(object);
    return id;
}

/// A new object with the settings and headers of the one that it is made from.
Object child_of(const HttpObject& parent) {
    auto object = std::make_shared<HttpObject>();
    object->settings = parent.settings;
    object->inherited = parent.inherited;
    object->inherited.insert(object->inherited.end(), parent.headers.begin(), parent.headers.end());
    object->url = parent.url;
    return object;
}

std::string text_at(CpuContext* ctx, uint32_t at) { return at != 0 ? ctx->mem->read_cstr(at, kLongestText) : std::string{}; }

// ---- Exchanging a request for a response

void close_socket(CpuContext* ctx, HttpObject& request) {
    if (request.socket > 0) inet::close_stream(ctx, request.socket);
    request.socket = 0;
    request.secure.reset();
}

void give_up(CpuContext* ctx, HttpObject& request) {
    request.aborted = true;
    if (request.socket > 0) inet::abort_stream(ctx, request.socket);
}

/// The error of sceHttp for one of the network.
uint32_t network_result(HttpObject& request, int32_t result) {
    if (request.aborted) return kAborted;
    if (result == -inet::kWouldBlock) return kTimedOut;
    request.network_error = -result;
    return kNetworkError;
}

http::Headers headers_to_send(const HttpObject& request, const http::Url& url) {
    http::Headers result;
    for (const auto& list : {request.headers, request.inherited})
        for (const auto& header : list) result.push_back(header);
    // A header of the request stands for those of the same name that it inherits.
    std::erase_if(result, [&, index = size_t{0}](const http::Header& h) mutable {
        return index++ >= request.headers.size() && http::contains(request.headers, h.name);
    });
    const bool elsewhere = url.host != request.url.host || url.scheme != request.url.scheme || url.port != request.url.port;
    if (elsewhere)
        std::erase_if(result, [](const http::Header& h) { return http::same_name(h.name, "Authorization") || http::same_name(h.name, "Cookie"); });
    const auto add = [&](const char* name, const std::string& value) {
        if (!value.empty() && !http::contains(result, name)) result.push_back({name, value});
    };
    add("Host", url.port == (url.scheme == "https" ? 443 : 80) ? url.host : url.host + ":" + std::to_string(url.port));
    add("User-Agent", request.settings.agent);
    if (request.settings.cookies) add("Cookie", g_cookies.for_request(url, url.scheme == "https", std::time(nullptr)));
    if (request.method == kPost) add("Content-Length", std::to_string(request.length));
    add("Connection", "close"); // every request has its own connection
    return result;
}

uint32_t send_raw(CpuContext* ctx, HttpObject& request, const std::vector<uint8_t>& data) {
    if (data.empty()) return 0;
    const int32_t result = inet::send_stream(ctx, request.socket, data, request.settings.send_timeout);
    return result < 0 || request.aborted ? network_result(request, result) : 0u;
}
uint32_t send(CpuContext* ctx, HttpObject& request, const std::vector<uint8_t>& data) {
    if (!request.secure) return send_raw(ctx, request, data);
    std::vector<uint8_t> encrypted;
    return request.secure->encrypt(data, encrypted) ? send_raw(ctx, request, encrypted) : kSslError;
}

/// Waits for data. Without any, the server has ended the connection.
uint32_t receive(CpuContext* ctx, HttpObject& request, std::vector<uint8_t>& data) {
    using State = SecureClient::State;
    for (;;) {
        std::vector<uint8_t> arrived, answer;
        const int32_t result = inet::receive_stream(ctx, request.socket, 0x4000, request.settings.receive_timeout, arrived);
        if (result < 0 || request.aborted) return network_result(request, result);
        if (!request.secure || arrived.empty()) {
            data = std::move(arrived);
            return 0;
        }
        const bool greeting = request.secure->state() == State::Greeting;
        request.secure->receive(arrived, data, answer);
        const State state = request.secure->state();
        if (const uint32_t error = send_raw(ctx, request, answer); error != 0 && state != State::Failed) return error;
        if (state == State::Failed) return kSslError;
        if (!data.empty() || state == State::Closed || (greeting && state == State::Ready)) return 0;
    }
}

/// Agrees with the server on how to encrypt, and checks who it is.
uint32_t begin_secure(CpuContext* ctx, HttpObject& request) {
    using State = SecureClient::State;
    std::vector<uint8_t> hello, data;
    request.secure->begin(hello);
    if (const uint32_t error = send_raw(ctx, request, hello)) return error;
    while (request.secure->state() == State::Greeting) {
        if (const uint32_t error = receive(ctx, request, data)) return error;
        // Either the server has left, or it talks before it was asked.
        if (request.secure->state() == State::Greeting || !data.empty()) return kSslError;
    }
    return request.secure->state() == State::Ready ? 0u : kSslError;
}

/// Connects and sends everything before the content.
uint32_t begin(CpuContext* ctx, HttpObject& request, const http::Url& url) {
    const Settings& settings = request.settings;
    if (url.scheme != "http") {
        if (!settings.proxy) request.secure = SecureClient::create(url.host);
        if (!request.secure) return kSslError;
    }
    const std::string& host = settings.proxy ? settings.proxy_host : url.host;
    uint32_t ip = 0;
    if (const auto address = inet::parse_dotted_address(host.c_str())) {
        ip = *address;
    } else {
        const uint64_t timeout = settings.resolve_timeout * (settings.resolve_retries + 1u);
        const uint32_t error = inet::find_address(ctx, host, timeout, [&] { return request.aborted; }, ip);
        if (request.aborted) return kAborted;
        if (error != 0) return request.psp_error = error;
    }
    request.socket = inet::open_stream();
    if (request.socket < 0) return network_result(request, std::exchange(request.socket, 0));
    int32_t result = inet::connect_stream(ctx, request.socket, ip, settings.proxy ? settings.proxy_port : url.port, settings.connect_timeout);
    if (result < 0 || request.aborted) return network_result(request, result);
    if (request.secure)
        if (const uint32_t error = begin_secure(ctx, request)) return error;
    const std::string text = http::request_text(kMethods[request.method], settings.proxy ? http::to_text(url) : url.path,
                                                settings.version_1_1, headers_to_send(request, url));
    return send(ctx, request, {text.begin(), text.end()});
}

/// Waits for more of the response.
uint32_t receive_more(CpuContext* ctx, HttpObject& request) {
    std::vector<uint8_t> data;
    if (const uint32_t error = receive(ctx, request, data)) return error;
    if (data.empty()) request.response->end();
    else request.response->receive(data);
    if (request.response->bad()) return kBadResponse;
    if (request.response->complete()) close_socket(ctx, request);
    return 0;
}

uint32_t receive_head(CpuContext* ctx, HttpObject& request, const http::Url& url) {
    request.response.emplace(request.method == kHead);
    while (!request.response->has_head())
        if (const uint32_t error = receive_more(ctx, request)) return error;
    if (request.settings.cookies)
        for (const http::Header& header : request.response->headers())
            if (http::same_name(header.name, "Set-Cookie")) g_cookies.receive(url, header.value, std::time(nullptr));
    return 0;
}

uint32_t exchange(CpuContext* ctx, HttpObject& request, uint32_t data, uint32_t size) {
    http::Url url = request.url;
    if (!request.started) {
        if (request.method >= std::size(kMethods)) return kUnknownMethod;
        if (const uint32_t error = begin(ctx, request, url)) return error;
        request.started = true;
    }
    if (request.method == kPost) {
        // The content can come with one call or with several.
        const auto part = static_cast<uint32_t>(std::min<uint64_t>(data != 0 ? size : 0u, request.length - request.sent));
        std::vector<uint8_t> content(part);
        if (part != 0) ctx->mem->read_block(data, content.data(), part);
        if (const uint32_t error = send(ctx, request, content)) return error;
        if (request.aborted) return kAborted;
        request.sent += part;
        if (request.sent < request.length) return 0;
    }
    if (const uint32_t error = receive_head(ctx, request, url)) return error;
    for (uint32_t i = 0; i < kMostRedirects && request.settings.redirect && request.method != kPost; ++i) {
        const int status = request.response->status();
        const auto link = request.response->header("Location");
        if (!link || (status != 301 && status != 302 && status != 303 && status != 307 && status != 308)) break;
        const auto next = http::follow_url(url, *link);
        if (!next) break;
        url = *next;
        close_socket(ctx, request);
        request.response.reset();
        if (const uint32_t error = begin(ctx, request, url)) return error;
        if (const uint32_t error = receive_head(ctx, request, url)) return error;
    }
    return 0;
}

/// The program's copy of the headers, or 0.
uint32_t copy_of_head(CpuContext* ctx, HttpObject& request) {
    if (request.head_copy != 0) return request.head_copy;
    const std::string& head = request.response->head();
    const auto size = static_cast<uint32_t>(head.size()) + 1u;
    request.head_copy = sysmem::allocate(sysmem::kUserPartition, sysmem::Placement::High, size);
    if (request.head_copy != 0) ctx->mem->write_block(request.head_copy, head.c_str(), size);
    return request.head_copy;
}

void remove(CpuContext* ctx, uint32_t id) {
    const Object object = g_objects[id];
    g_objects.erase(id);
    if (id >> 24 != static_cast<uint32_t>(Kind::Request)) return;
    give_up(ctx, *object);
    close_socket(ctx, *object);
    if (object->head_copy != 0) sysmem::release(object->head_copy);
}

// ---- Calls

/// The program that started a library. One that ends without stopping it leaves it stopped for the next.
uint32_t g_http_user = 0, g_ssl_user = 0;
uint32_t g_http_memory = 0;
bool g_system_list = false; // whether the PSP's own cookies were asked for
constexpr uint32_t kSystemListMemory = 130 * 1024;
constexpr uint32_t kHttpNotStarted = 0x80431001u, kHttpAlreadyStarted = 0x80431020u;
constexpr uint32_t kSslNotStarted = 0x80435001u, kSslAlreadyStarted = 0x80435020u, kSslInvalidParameter = 0x804351FEu;

void sceHttpInit(CpuContext* ctx) {
    if (g_http_user == program_number() + 1u) {
        ctx->r[2] = kHttpAlreadyStarted;
        return;
    }
    g_http_user = program_number() + 1u;
    g_http_memory = ctx->r[4];
    g_system_list = false;
    g_cookies.clear();
    ctx->r[2] = 0;
}
void sceHttpEnd(CpuContext* ctx) {
    if (g_http_user != program_number() + 1u) {
        ctx->r[2] = kHttpNotStarted;
        return;
    }
    g_http_user = 0;
    g_cookies.clear();
    while (!g_objects.empty()) remove(ctx, g_objects.begin()->first);
    ctx->r[2] = 0;
}

void sceHttpCreateTemplate(CpuContext* ctx) {
    auto object = std::make_shared<HttpObject>();
    object->settings.agent = text_at(ctx, ctx->r[4]);
    object->settings.version_1_1 = ctx->r[5] != 0u;
    ctx->r[2] = create(Kind::Template, 0, std::move(object));
}
void sceHttpDeleteTemplate(CpuContext* ctx) {
    // Its connections go on without it.
    if (!find(ctx, {Kind::Template})) return;
    remove(ctx, ctx->r[4]);
    ctx->r[2] = 0;
}

void create_connection(CpuContext* ctx, const HttpObject& from, const std::string& url) {
    const auto parsed = http::parse_url(url);
    if (!parsed) {
        const std::string scheme = url.substr(0, url.find("://"));
        ctx->r[2] = http::same_name(scheme, "http") || http::same_name(scheme, "https") ? kBadUrl : kUnknownScheme;
        return;
    }
    auto object = child_of(from);
    object->url = *parsed;
    ctx->r[2] = create(Kind::Connection, ctx->r[4], std::move(object));
}
void sceHttpCreateConnection(CpuContext* ctx) {
    const Object from = find(ctx, {Kind::Template});
    if (!from) return;
    create_connection(ctx, *from, text_at(ctx, ctx->r[6]) + "://" + text_at(ctx, ctx->r[5]) + ":" + std::to_string(ctx->r[7] & 0xffffu));
}
void sceHttpCreateConnectionWithURL(CpuContext* ctx) {
    if (const Object from = find(ctx, {Kind::Template})) create_connection(ctx, *from, text_at(ctx, ctx->r[5]));
}
void sceHttpDeleteConnection(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    if (!find(ctx, {Kind::Connection})) return;
    if (std::any_of(g_objects.begin(), g_objects.end(), [&](const auto& object) { return object.second->parent == id; })) {
        ctx->r[2] = kHasRequests;
        return;
    }
    remove(ctx, id);
    ctx->r[2] = 0;
}

/// The address can be a whole one or only a path. The request goes to the connection's server either way.
void sceHttpCreateRequest(CpuContext* ctx) {
    const Object from = find(ctx, {Kind::Connection});
    if (!from) return;
    auto object = child_of(*from);
    if (const auto url = http::follow_url(from->url, text_at(ctx, ctx->r[6]))) object->url.path = url->path;
    object->method = ctx->r[5];
    object->length = uint64_t{ctx->r[9]} << 32u | ctx->r[8];
    ctx->r[2] = create(Kind::Request, ctx->r[4], std::move(object));
}
void sceHttpCreateRequestWithURL(CpuContext* ctx) { sceHttpCreateRequest(ctx); }
void sceHttpDeleteRequest(CpuContext* ctx) {
    if (!find(ctx, {Kind::Request})) return;
    remove(ctx, ctx->r[4]);
    ctx->r[2] = 0;
}

void sceHttpSendRequest(CpuContext* ctx) {
    const Object request = find(ctx, {Kind::Request});
    if (!request) return;
    if (request->response) { ctx->r[2] = kSentAlready; return; }
    request->aborted = false;
    const uint32_t result = exchange(ctx, *request, ctx->r[5], ctx->r[6]);
    if (result != 0) {
        // It can be sent again from the start.
        close_socket(ctx, *request);
        request->response.reset();
        request->started = false;
        request->sent = 0;
    }
    ctx->r[2] = result;
}
void sceHttpAbortRequest(CpuContext* ctx) {
    const Object request = find(ctx, {Kind::Request});
    if (!request) return;
    give_up(ctx, *request);
    ctx->r[2] = 0;
}

/// The request if it has a response. Otherwise $v0 is set.
Object find_answered(CpuContext* ctx) {
    const Object request = find(ctx, {Kind::Request});
    if (!request) return nullptr;
    if (request->response && request->response->has_head()) return request;
    ctx->r[2] = kNotSent;
    return nullptr;
}

/// Returns how much there was, and 0 at the end.
void sceHttpReadData(CpuContext* ctx) {
    const Object request = find_answered(ctx);
    if (!request) return;
    const uint32_t to = ctx->r[5], size = ctx->r[6];
    if (request->method == kHead) { ctx->r[2] = kReadOfHead; return; }
    while (size != 0 && request->response->available() == 0 && !request->response->complete()) {
        if (request->aborted || request->socket <= 0) { ctx->r[2] = request->aborted ? kAborted : kNetworkError; return; }
        if (const uint32_t error = receive_more(ctx, *request)) { ctx->r[2] = error; return; }
    }
    std::vector<uint8_t> data(std::min<size_t>(size, request->response->available()));
    if (!data.empty()) {
        request->response->take(data);
        ctx->mem->write_block(to, data.data(), static_cast<uint32_t>(data.size()));
    }
    ctx->r[2] = static_cast<uint32_t>(data.size());
}
void sceHttpGetStatusCode(CpuContext* ctx) {
    const Object request = find_answered(ctx);
    if (!request) return;
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(request->response->status()));
    ctx->r[2] = 0;
}
void sceHttpGetContentLength(CpuContext* ctx) {
    const Object request = find_answered(ctx);
    if (!request) return;
    const auto length = request->response->content_length();
    ctx->r[2] = length ? 0u : kNoLength;
    if (!length || ctx->r[5] == 0) return;
    ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(*length));
    ctx->mem->write_u32(ctx->r[5] + 4u, static_cast<uint32_t>(*length >> 32u));
}
void sceHttpGetAllHeader(CpuContext* ctx) {
    const Object request = find_answered(ctx);
    if (!request) return;
    const uint32_t copy = copy_of_head(ctx, *request);
    if (copy == 0) { ctx->r[2] = sysmem::kErrAllocFailed; return; }
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], copy);
    if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], static_cast<uint32_t>(request->response->head().size()));
    ctx->r[2] = 0;
}
void sceHttpGetNetworkErrno(CpuContext* ctx) {
    const Object object = find_any(ctx);
    if (!object) return;
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(object->network_error));
    ctx->r[2] = 0;
}
void sceHttpGetNetworkPspError(CpuContext* ctx) {
    const Object object = find_any(ctx);
    if (!object) return;
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], object->psp_error);
    ctx->r[2] = 0;
}

void sceHttpAddExtraHeader(CpuContext* ctx) {
    const Object object = find_any(ctx);
    if (!object) return;
    const http::Header header{text_at(ctx, ctx->r[5]), text_at(ctx, ctx->r[6])};
    ctx->r[2] = 0;
    // A line break would begin a header of its own.
    if (header.name.empty() || (header.name + header.value).find_first_of("\r\n") != std::string::npos) return;
    if (ctx->r[7] == kReplaceHeader) std::erase_if(object->headers, [&](const auto& h) { return http::same_name(h.name, header.name); });
    object->headers.push_back(header);
}
void sceHttpDeleteHeader(CpuContext* ctx) {
    const Object object = find_any(ctx);
    if (!object) return;
    const std::string name = text_at(ctx, ctx->r[5]);
    ctx->r[2] = std::erase_if(object->headers, [&](const auto& h) { return http::same_name(h.name, name); }) != 0 ? 0u : kNoSuchHeader;
}

/// For calls that only change a setting of these kinds of objects.
template <typename Change>
void change(CpuContext* ctx, std::initializer_list<Kind> kinds, const Change& set) {
    const Object object = find(ctx, kinds);
    if (!object) return;
    set(object->settings);
    ctx->r[2] = 0;
}
void sceHttpSetResolveTimeOut(CpuContext* ctx) {
    change(ctx, {Kind::Template}, [&](Settings& s) { s.resolve_timeout = ctx->r[5]; });
}
void sceHttpSetResolveRetry(CpuContext* ctx) {
    change(ctx, {Kind::Template}, [&](Settings& s) { s.resolve_retries = std::min(ctx->r[5], 100u); });
}
void sceHttpSetConnectTimeOut(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection}, [&](Settings& s) { s.connect_timeout = ctx->r[5]; });
}
void sceHttpSetSendTimeOut(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection}, [&](Settings& s) { s.send_timeout = ctx->r[5]; });
}
void sceHttpSetRecvTimeOut(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection}, [&](Settings& s) { s.receive_timeout = ctx->r[5]; });
}
void sceHttpEnableRedirect(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection, Kind::Request}, [](Settings& s) { s.redirect = true; });
}
void sceHttpDisableRedirect(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection, Kind::Request}, [](Settings& s) { s.redirect = false; });
}
void sceHttpSetProxy(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection, Kind::Request}, [&](Settings& s) {
        s.proxy_mode = ctx->r[6];
        s.proxy_host = text_at(ctx, ctx->r[7]);
        s.proxy_port = static_cast<uint16_t>(ctx->r[8]);
        s.proxy = ctx->r[5] != 0u && s.proxy_mode == 1u && !s.proxy_host.empty(); // 0: that of the PSP's settings
    });
}
void sceHttpGetProxy(CpuContext* ctx) {
    const Object object = find_any(ctx);
    if (!object) return;
    const Settings& s = object->settings;
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], s.proxy ? 1u : 0u);
    if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], s.proxy_mode);
    if (ctx->r[7] != 0 && s.proxy_host.size() < ctx->r[8])
        ctx->mem->write_block(ctx->r[7], s.proxy_host.c_str(), static_cast<uint32_t>(s.proxy_host.size()) + 1u);
    if (ctx->r[9] != 0) ctx->mem->write_u16(ctx->r[9], s.proxy_port);
    ctx->r[2] = 0;
}

void sceHttpEnableCookie(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection, Kind::Request}, [](Settings& s) { s.cookies = true; });
}
void sceHttpDisableCookie(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection, Kind::Request}, [](Settings& s) { s.cookies = false; });
}
/// (address, text as a server would send it, length)
void sceHttpAddCookie(CpuContext* ctx) {
    const auto url = http::parse_url(text_at(ctx, ctx->r[4]));
    ctx->r[2] = url ? 0u : kBadUrl;
    if (url && ctx->r[5] != 0) g_cookies.receive(*url, ctx->mem->read_cstr(ctx->r[5], std::min<size_t>(ctx->r[6], kLongestText)), std::time(nullptr));
}
/// (address, where to, where to write the length with its final zero, room there, whether for https)
void sceHttpGetCookie(CpuContext* ctx) {
    const auto url = http::parse_url(text_at(ctx, ctx->r[4]));
    const std::string text = url ? g_cookies.for_request(*url, ctx->r[8] != 0u, std::time(nullptr)) : std::string{};
    ctx->r[2] = !url ? kBadUrl : text.empty() ? kNoSuchHeader : 0u;
    if (text.empty()) return;
    const auto size = static_cast<uint32_t>(text.size()) + 1u;
    if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], size);
    if (ctx->r[5] == 0) return;
    if (ctx->r[7] < size) ctx->r[2] = kTooSmall;
    else ctx->mem->write_block(ctx->r[5], text.c_str(), size);
}
void sceHttpFlushCookie(CpuContext* ctx) {
    g_cookies.clear();
    ctx->r[2] = 0;
}
/// The PSP's own list can be loaded once, and saved only after that. It is empty here.
void sceHttpLoadSystemCookie(CpuContext* ctx) {
    const bool started = g_http_user == program_number() + 1u;
    ctx->r[2] = !started                            ? kHttpNotStarted
                : g_system_list                     ? kHttpAlreadyStarted
                : g_http_memory < kSystemListMemory ? kNoMemory
                                                    : 0u;
    if (ctx->r[2] == 0) g_system_list = true;
}
void sceHttpSaveSystemCookie(CpuContext* ctx) {
    ctx->r[2] = g_http_user != program_number() + 1u ? kHttpNotStarted : g_system_list ? 0u : kListNotLoaded;
}

// These do nothing yet.
void sceHttpEnableKeepAlive(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsLoadDefaultCert(CpuContext* ctx) { ctx->r[2] = 0; }

void sceSslInit(CpuContext* ctx) {
    const auto heap_size = static_cast<int32_t>(ctx->r[4]);
    const bool started = g_ssl_user == program_number() + 1u;
    ctx->r[2] = started ? kSslAlreadyStarted : heap_size <= 0 ? kSslInvalidParameter : 0u;
    if (ctx->r[2] == 0) g_ssl_user = program_number() + 1u;
}
void sceSslEnd(CpuContext* ctx) {
    ctx->r[2] = g_ssl_user == program_number() + 1u ? 0u : kSslNotStarted;
    g_ssl_user = 0;
}

// Additional sceHttp
void sceHttpDisableAuth(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableKeepAlive(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpDisableNagle(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableAuth(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEnableNagle(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpInitCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEndCache(CpuContext* ctx) { ctx->r[2] = 0; }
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
// The computer encrypts, so the library's own memory stays unused. The error before sceSslInit is from PPSSPP and JPCSP.
void sceSslGetUsedMemoryCurrent(CpuContext* ctx) {
    ctx->r[2] = g_ssl_user == program_number() + 1u ? 0u : kSslNotStarted;
    if (ctx->r[2] == 0 && ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], 0);
}
void sceSslGetUsedMemoryMax(CpuContext* ctx) { sceSslGetUsedMemoryCurrent(ctx); }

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
    reg.register_handler("sceHttp", 0x96F16D3Eu, "sceHttpGetCookie", &sceHttpGetCookie, true);
    reg.register_handler("sceHttp", 0x457D221Du, "sceHttpFlushCookie", &sceHttpFlushCookie, true);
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
