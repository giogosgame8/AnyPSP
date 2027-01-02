#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceHttp/http_cookies.hpp"
#include "libs/prx/sceHttp/http_text.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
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
// Passwords are asked for only when the server takes them plainly ("Basic"); programs get no question for "Digest". Left out:
// storing pages.

namespace anypsp::prx {
namespace {

enum class Kind : uint32_t { Template = 0, Connection = 1, Request = 2 };
constexpr uint32_t kNoSuchHeader = 0x80431025u, kNotSent = 0x80431065u, kHasRequests = 0x80431067u, kNoSuchId = 0x80431100u; // recorded
constexpr uint32_t kUnknownScheme = 0x80431061u, kNetworkError = 0x80431063u, kBadResponse = 0x80431064u,
                   kSentAlready = 0x80431066u, kTimedOut = 0x80431068u, kUnknownMethod = 0x8043106bu, kReadOfHead = 0x8043106fu,
                   kNoLength = 0x80431071u, kSslError = 0x80431075u, kAborted = 0x80431080u, kBadUrl = 0x80433060u, kNoMemory = 0x80431077u, kListNotLoaded = 0x80431078u,
                   kTooSmall = 0x80431104u, kHandshakeFailed = 0x80435061u;
constexpr const char* kMethods[] = {"GET", "POST", "HEAD"};
constexpr uint32_t kPost = 1, kHead = 2;
constexpr uint32_t kReplaceHeader = 0;
constexpr uint32_t kMostRedirects = 6; // our choice, as the default times below
constexpr uint32_t kMostQuestions = 6; // for a password; the PS Vita's headers have this as SCE_HTTP_DEFAULT_TRY_AUTH_MAX
constexpr uint32_t kLongestName = 256; // of names and passwords, from there too
constexpr size_t kLongestText = 4096;

/// A function of the program.
struct Callback {
    uint32_t function = 0, argument = 0;
};

struct Settings {
    std::string agent;
    bool version_1_1 = true, redirect = true, cookies = true, passwords = true;
    bool keep_alive = false; // whether a connection stays for the next request
    Callback on_redirect, on_password;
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

    // Connections: what their last request left for the next one
    int32_t spare_socket = 0;
    std::unique_ptr<SecureClient> spare_secure;
    std::string spare_server;

    // Requests
    uint32_t method = 0;
    uint64_t length = 0, sent = 0; // of the content
    bool started = false, aborted = false, reused = false;
    std::string credentials; // the answer to the server's question for a password
    std::string server;      // at the other end of the socket
    uint32_t ssl_error = 0;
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
std::map<std::string, std::string> g_credentials; // that the program wanted to be kept, by server and realm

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

void close_spare(CpuContext* ctx, HttpObject& connection) {
    if (connection.spare_socket > 0) inet::close_stream(ctx, connection.spare_socket);
    connection.spare_socket = 0;
    connection.spare_secure.reset();
}

/// The response is complete. The socket stays for the next request of the connection, if all sides want that.
void leave_socket(CpuContext* ctx, HttpObject& request) {
    const auto connection = g_objects.find(request.parent);
    if (!request.settings.keep_alive || request.aborted || request.socket <= 0 || connection == g_objects.end() ||
        !request.response->connection_stays()) {
        close_socket(ctx, request);
        return;
    }
    close_spare(ctx, *connection->second);
    connection->second->spare_socket = std::exchange(request.socket, 0);
    connection->second->spare_secure = std::move(request.secure);
    connection->second->spare_server = request.server;
}

/// Takes what an earlier request to the same server left.
bool take_spare(CpuContext* ctx, HttpObject& request) {
    const auto connection = g_objects.find(request.parent);
    if (!request.settings.keep_alive || connection == g_objects.end() || connection->second->spare_socket <= 0) return false;
    if (connection->second->spare_server != request.server) {
        close_spare(ctx, *connection->second);
        return false;
    }
    request.socket = std::exchange(connection->second->spare_socket, 0);
    request.secure = std::move(connection->second->spare_secure);
    return true;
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
    add("Authorization", request.credentials);
    add("Connection", request.settings.keep_alive ? "keep-alive" : "close");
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

uint32_t connect(CpuContext* ctx, HttpObject& request, const http::Url& url) {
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
    return request.secure ? begin_secure(ctx, request) : 0u;
}

/// Connects, if the last request has left no connection, and sends everything before the content.
uint32_t begin(CpuContext* ctx, HttpObject& request, const http::Url& url) {
    const Settings& settings = request.settings;
    request.server = url.scheme + "://" + url.host + ":" + std::to_string(url.port);
    if (settings.proxy) request.server = "proxy " + settings.proxy_host + ":" + std::to_string(settings.proxy_port);
    request.reused = take_spare(ctx, request);
    if (!request.reused) {
        const uint32_t error = connect(ctx, request, url);
        request.ssl_error = error == kSslError ? kHandshakeFailed : 0u;
        if (error != 0) return error;
    }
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
    if (request.response->complete()) leave_socket(ctx, request);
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

/// Sends a request without content and waits for the headers of the response.
uint32_t ask(CpuContext* ctx, HttpObject& request, const http::Url& url) {
    for (;;) {
        request.response.reset();
        uint32_t error = begin(ctx, request, url);
        if (error == 0) error = receive_head(ctx, request, url);
        const bool no_answer = error != 0 && (!request.response || request.response->head().empty());
        if (!no_answer || !request.reused || request.aborted || error == kTimedOut) return error;
        close_socket(ctx, request); // the server had closed the connection in the meantime: once more with a new one
    }
}

/// Memory of the program while one of its functions runs.
class Loan {
public:
    explicit Loan(uint32_t size) : m_at(sysmem::allocate(sysmem::kUserPartition, sysmem::Placement::High, size)) {}
    ~Loan() {
        if (m_at != 0) sysmem::release(m_at);
    }
    Loan(const Loan&) = delete;
    Loan& operator=(const Loan&) = delete;
    uint32_t at() const { return m_at; }

private:
    uint32_t m_at;
};

/// Tells the program that the server sends it elsewhere. The arguments are those in the PS Vita's headers. They do not say
/// what the result means: a negative number, which is an error everywhere else, is taken as a wish to stay.
bool may_redirect(CpuContext* ctx, uint32_t id, HttpObject& request, const std::string& link) {
    const Callback callback = request.settings.on_redirect;
    if (callback.function == 0) return true;
    const auto size = static_cast<uint32_t>(link.size()) + 1u;
    const Loan memory(4u + size);
    if (memory.at() == 0) return true;
    ctx->mem->write_u32(memory.at(), request.method);
    ctx->mem->write_block(memory.at() + 4u, link.c_str(), size);
    const auto result = call_guest_function(ctx, callback.function,
                                            {id, static_cast<uint32_t>(request.response->status()), memory.at(), memory.at() + 4u,
                                             callback.argument});
    const uint32_t method = ctx->mem->read_u32(memory.at());
    if (method < std::size(kMethods) && method != kPost) request.method = method;
    return static_cast<int32_t>(result.first) >= 0;
}

/// Asks the program for a name and a password (PspHttpPasswordCB of PSPSDK's psphttp.h). Returns whether there is an answer
/// to try. A negative result is taken as none, see may_redirect().
bool find_password(CpuContext* ctx, uint32_t id, HttpObject& request, uint32_t question) {
    if (!request.settings.passwords || request.response->status() != 401) return false;
    std::optional<std::string> realm;
    for (const http::Header& header : request.response->headers())
        if (!realm && http::same_name(header.name, "WWW-Authenticate")) realm = http::basic_realm(header.value);
    if (!realm) return false;
    const std::string place = request.server + " " + *realm;
    if (const auto kept = g_credentials.find(place); question == 0 && kept != g_credentials.end()) {
        request.credentials = kept->second;
        return true;
    }
    const Callback callback = request.settings.on_password;
    if (callback.function == 0) return false;
    constexpr uint32_t kBasic = 0, kNoContentWanted = 0, kNumbers = 12;
    const uint32_t realm_size = static_cast<uint32_t>(realm->size()) + 1u, size = kNumbers + 2u * kLongestName + realm_size;
    const Loan memory(size);
    if (memory.at() == 0) return false;
    const std::vector<uint8_t> zeros(size);
    ctx->mem->write_block(memory.at(), zeros.data(), size);
    const uint32_t content = memory.at(), content_size = content + 4u, keep = content + 8u, name = content + kNumbers,
                   password = name + kLongestName, realm_at = password + kLongestName;
    ctx->mem->write_block(realm_at, realm->c_str(), realm_size);
    const auto result = call_guest_function(ctx, callback.function,
                                            {id, kBasic, realm_at, name, password, kNoContentWanted, content, content_size, keep,
                                             callback.argument});
    if (static_cast<int32_t>(result.first) < 0) return false;
    request.credentials = http::basic_credentials(ctx->mem->read_cstr(name, kLongestName), ctx->mem->read_cstr(password, kLongestName));
    if (ctx->mem->read_u32(keep) != 0) g_credentials[place] = request.credentials;
    return true;
}

uint32_t exchange(CpuContext* ctx, uint32_t id, HttpObject& request, uint32_t data, uint32_t size) {
    http::Url url = request.url;
    if (request.method < std::size(kMethods) && request.method != kPost) {
        if (const uint32_t error = ask(ctx, request, url)) return error;
    }
    if (request.method >= std::size(kMethods)) return kUnknownMethod;
    if (request.method == kPost) {
        // Not over a connection that the server may have closed: the content could not be sent again.
        if (!request.started) {
            if (const auto connection = g_objects.find(request.parent); connection != g_objects.end()) close_spare(ctx, *connection->second);
            if (const uint32_t error = begin(ctx, request, url)) return error;
            request.started = true;
        }
        // The content can come with one call or with several.
        const auto part = static_cast<uint32_t>(std::min<uint64_t>(data != 0 ? size : 0u, request.length - request.sent));
        std::vector<uint8_t> content(part);
        if (part != 0) ctx->mem->read_block(data, content.data(), part);
        if (const uint32_t error = send(ctx, request, content)) return error;
        if (request.aborted) return kAborted;
        request.sent += part;
        if (request.sent < request.length) return 0;
        return receive_head(ctx, request, url);
    }
    for (uint32_t redirects = 0, questions = 0;;) {
        const int status = request.response->status();
        const auto link = request.response->header("Location");
        if (questions < kMostQuestions && find_password(ctx, id, request, questions)) {
            ++questions;
        } else if (link && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            const auto next = http::follow_url(url, *link);
            if (redirects++ == kMostRedirects || !request.settings.redirect || !next || !may_redirect(ctx, id, request, *link)) return 0;
            if (next->host != url.host || next->port != url.port || next->scheme != url.scheme) request.credentials.clear();
            url = *next;
            questions = 0;
        } else {
            return 0;
        }
        if (request.aborted) return kAborted;
        close_socket(ctx, request);
        if (const uint32_t error = ask(ctx, request, url)) return error;
    }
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
    close_spare(ctx, *object);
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
    g_credentials.clear();
    ctx->r[2] = 0;
}
void sceHttpEnd(CpuContext* ctx) {
    if (g_http_user != program_number() + 1u) {
        ctx->r[2] = kHttpNotStarted;
        return;
    }
    g_http_user = 0;
    g_cookies.clear();
    g_credentials.clear();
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

void create_connection(CpuContext* ctx, const HttpObject& from, const std::string& url, bool keep_alive) {
    const auto parsed = http::parse_url(url);
    if (!parsed) {
        const std::string scheme = url.substr(0, url.find("://"));
        ctx->r[2] = http::same_name(scheme, "http") || http::same_name(scheme, "https") ? kBadUrl : kUnknownScheme;
        return;
    }
    auto object = child_of(from);
    object->url = *parsed;
    object->settings.keep_alive = keep_alive;
    ctx->r[2] = create(Kind::Connection, ctx->r[4], std::move(object));
}
void sceHttpCreateConnection(CpuContext* ctx) {
    const Object from = find(ctx, {Kind::Template});
    if (!from) return;
    create_connection(ctx, *from, text_at(ctx, ctx->r[6]) + "://" + text_at(ctx, ctx->r[5]) + ":" + std::to_string(ctx->r[7] & 0xffffu),
                      ctx->r[8] != 0u);
}
void sceHttpCreateConnectionWithURL(CpuContext* ctx) {
    if (const Object from = find(ctx, {Kind::Template})) create_connection(ctx, *from, text_at(ctx, ctx->r[5]), ctx->r[6] != 0u);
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
    const uint32_t result = exchange(ctx, ctx->r[4], *request, ctx->r[5], ctx->r[6]);
    if (result != 0) {
        // It can be sent again from the start.
        close_socket(ctx, *request);
        request->response.reset();
        request->credentials.clear();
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
/// Forgets the passwords that the program wanted to be kept.
void sceHttpFlushAuthList(CpuContext* ctx) {
    g_credentials.clear();
    ctx->r[2] = 0;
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

/// Of a template or a connection (PSPSDK). A connection begins with what its last argument says (PPSSPP).
void sceHttpEnableKeepAlive(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection}, [](Settings& s) { s.keep_alive = true; });
}
void sceHttpDisableKeepAlive(CpuContext* ctx) {
    change(ctx, {Kind::Template, Kind::Connection}, [](Settings& s) { s.keep_alive = false; });
}

// Which ids the next ones take has not been recorded, so they take all.
void change_any(CpuContext* ctx, void (*set)(Settings&)) {
    if (const Object object = find_any(ctx)) {
        set(object->settings);
        ctx->r[2] = 0;
    }
}
void sceHttpEnableAuth(CpuContext* ctx) { change_any(ctx, [](Settings& s) { s.passwords = true; }); }
void sceHttpDisableAuth(CpuContext* ctx) { change_any(ctx, [](Settings& s) { s.passwords = false; }); }
/// (id, function, its last argument)
void sceHttpSetAuthInfoCallback(CpuContext* ctx) {
    if (const Object object = find_any(ctx)) object->settings.on_password = {ctx->r[5], ctx->r[6]}, ctx->r[2] = 0;
}
/// The older one has no argument for the function.
void sceHttpSetAuthInfoCB(CpuContext* ctx) {
    if (const Object object = find_any(ctx)) object->settings.on_password = {ctx->r[5], 0}, ctx->r[2] = 0;
}
void sceHttpSetRedirectCallback(CpuContext* ctx) {
    if (const Object object = find_any(ctx)) object->settings.on_redirect = {ctx->r[5], ctx->r[6]}, ctx->r[2] = 0;
}
// Nothing to do for these: pages are never stored, and the computer decides how it puts small pieces of data together.
void sceHttpEnableCache(CpuContext* ctx) { change_any(ctx, [](Settings&) {}); }
void sceHttpDisableCache(CpuContext* ctx) { change_any(ctx, [](Settings&) {}); }
void sceHttpEnableNagle(CpuContext* ctx) { change_any(ctx, [](Settings&) {}); }
void sceHttpDisableNagle(CpuContext* ctx) { change_any(ctx, [](Settings&) {}); }
/// (id, error, details). The PS Vita's headers have the number for a failed start. The details stay as they are: no source
/// says what the PSP writes there.
void sceHttpsGetSslError(CpuContext* ctx) {
    const Object object = find_any(ctx);
    if (!object) return;
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], object->ssl_error);
    ctx->r[2] = 0;
}

// The computer checks certificates with its own list, and the library has no memory of its own.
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
void sceHttpInitCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpEndCache(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpSetMallocFunction(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsDisableOption(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsEnableOption(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHttpsInitWithPath(CpuContext* ctx) { ctx->r[2] = 0; }

/// Stands in for everything about certificates. Programs only get those in the function of sceHttpsSetSslCallback, which is
/// never called: the computer checks them by itself and does not hand them on.
void about_certificate(CpuContext* ctx) { ctx->r[2] = 0; }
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
    reg.register_handler("sceHttp", 0x2C3C82CFu, "sceHttpFlushAuthList", &sceHttpFlushAuthList, true);
    reg.register_by_name("sceHttp", "sceHttpsSetSslCallback", &about_certificate, true);
    for (const char* name : {"sceSslGetIssuerName", "sceSslGetKeyUsage", "sceSslGetNameEntryCount", "sceSslGetNameEntryInfo",
                             "sceSslGetNotAfter", "sceSslGetNotBefore", "sceSslGetSerialNumber", "sceSslGetSubjectName"})
        reg.register_by_name("sceSsl", name, &about_certificate, true);
    reg.stands_for_missing(&about_certificate);
    reg.register_by_name("sceSsl", "sceSslGetUsedMemoryCurrent", &sceSslGetUsedMemoryCurrent, true);
    reg.register_by_name("sceSsl", "sceSslGetUsedMemoryMax", &sceSslGetUsedMemoryMax, true);
}

} // namespace anypsp::prx
