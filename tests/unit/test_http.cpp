// sceHttp against a small server of our own, and the text of HTTP.
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceHttp/http_cookies.hpp"
#include "libs/prx/sceHttp/http_text.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_internet.hpp"
#include "runtime/secure_client.hpp"
#include "unit/test_framework.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <string>
#include <thread>

namespace {

using namespace anypsp;
using namespace anypsp::prx::http;

std::span<const uint8_t> bytes(std::string_view text) { return {reinterpret_cast<const uint8_t*>(text.data()), text.size()}; }

void check_urls() {
    EXPECT_TRUE(parse_url("http://Example.com") == Url({"http", "Example.com", "/", 80}));
    EXPECT_TRUE(parse_url("HTTP://a:8080/x/y?z=1#part") == Url({"http", "a", "/x/y?z=1", 8080}));
    EXPECT_TRUE(parse_url("https://me:secret@a?q") == Url({"https", "a", "/?q", 443}));
    for (const char* bad : {"", "a.com/x", "ftp://a/", "http://", "http://:80/", "http://a:0/", "http://a:70000/", "http://a:8x/", "http://a/b c", "http://a/\r\nX: y"})
        EXPECT_TRUE(!parse_url(bad));

    const Url base{"http", "a", "/one/two?q=1", 81};
    const auto leads_to = [&](const char* link) {
        const auto url = follow_url(base, link);
        return url ? to_text(*url) : std::string("nowhere");
    };
    EXPECT_EQ(leads_to("three"), std::string("http://a:81/one/three"));
    EXPECT_EQ(leads_to("/three"), std::string("http://a:81/three"));
    EXPECT_EQ(leads_to("../../three/./x/.."), std::string("http://a:81/three/"));
    EXPECT_EQ(leads_to("?q=2"), std::string("http://a:81/one/two?q=2"));
    EXPECT_EQ(leads_to("//b/c"), std::string("http://b/c"));
    EXPECT_EQ(leads_to("https://b:444/c"), std::string("https://b:444/c"));
    EXPECT_EQ(leads_to("x?to=http://c/"), std::string("http://a:81/one/x?to=http://c/"));
    EXPECT_EQ(leads_to("mailto:me"), std::string("nowhere"));
    EXPECT_EQ(leads_to(""), std::string("http://a:81/one/two?q=1"));
}

/// The content of a response that arrives in pieces of `piece` bytes, or what is wrong.
std::string content_of(std::string_view text, size_t piece, bool ends, bool head_only = false) {
    Response response(head_only);
    for (size_t i = 0; i < text.size(); i += piece) response.receive(bytes(text.substr(i, piece)));
    if (ends) response.end();
    if (response.bad()) return "bad";
    std::string content(response.available(), ' ');
    response.take({reinterpret_cast<uint8_t*>(content.data()), content.size()});
    return std::to_string(response.status()) + (response.complete() ? " " : " unfinished ") + content;
}

void check_cookies() {
    static constexpr int64_t now = 1'500'000'000;
    const auto url = [](const char* text) { return *parse_url(text); };
    CookieJar jar;
    const auto sent_at = [&](const char* to, int64_t when) {
        const auto place = url(to);
        return jar.for_request(place, place.scheme == "https", when);
    };
    const auto sent = [&](const char* to) { return sent_at(to, now); };
    jar.receive(url("http://www.game.test/shop/list?x=/a/b"), "id = 5 ; HttpOnly", now);
    EXPECT_EQ(sent("http://www.game.test/shop"), std::string("id=5"));
    EXPECT_EQ(sent("http://www.game.test/shop/other"), std::string("id=5"));
    EXPECT_EQ(sent("http://www.game.test/shopping"), std::string());
    EXPECT_EQ(sent("http://game.test/shop"), std::string());
    jar.receive(url("http://www.game.test/"), "all=1; Domain=.Game.test; Path=/", now);
    EXPECT_EQ(sent("http://other.game.test/"), std::string("all=1"));
    EXPECT_EQ(sent("http://notgame.test/"), std::string());
    EXPECT_EQ(sent("http://www.game.test/shop/"), std::string("id=5; all=1")); // the longer path first
    jar.receive(url("http://www.game.test/"), "wrong=1; Domain=else.test", now);
    jar.receive(url("http://www.game.test/"), "wrong=1; Domain=test", now);
    jar.receive(url("http://www.game.test/"), "no pair", now);
    jar.receive(url("http://www.game.test/"), "=nothing", now);
    EXPECT_EQ(sent("http://www.game.test/"), std::string("all=1"));
    jar.receive(url("http://www.game.test/"), "all=2; Domain=game.test; Path=/; Max-Age=10; Expires=Wed, 21 Oct 2015 07:28:00 GMT", now);
    EXPECT_EQ(sent_at("http://www.game.test/", now + 9), std::string("all=2"));
    EXPECT_EQ(sent_at("http://www.game.test/", now + 10), std::string());
    jar.receive(url("https://www.game.test/"), "key=9; Secure; Path=/", now);
    EXPECT_EQ(sent_at("http://www.game.test/", now + 10), std::string());
    EXPECT_EQ(sent_at("https://www.game.test/", now + 10), std::string("key=9"));
    jar.receive(url("https://www.game.test/"), "key=; Path=/; Expires=Thu, 01-Jan-1970 00:00:10 GMT", now);
    EXPECT_EQ(sent_at("https://www.game.test/", now + 10), std::string());
    EXPECT_EQ(parse_cookie_date("Wed, 21 Oct 2015 07:28:00 GMT"), int64_t{1445412480});
    EXPECT_EQ(parse_cookie_date("Wednesday, 21-Oct-15 07:28:00 GMT"), int64_t{1445412480});
    EXPECT_EQ(parse_cookie_date("Wed Oct 21 07:28:00 2015"), int64_t{1445412480});
    EXPECT_EQ(parse_cookie_date("31 Feb 2015 07:28:00"), int64_t{-1});
    EXPECT_EQ(parse_cookie_date("soon"), int64_t{-1});
}

void check_responses() {
    const auto check = [](std::string_view text, bool ends, const char* expected, bool head_only = false) {
        for (const size_t piece : {size_t{1}, size_t{2}, size_t{7}, size_t{4096}})
            EXPECT_EQ(content_of(text, piece, ends, head_only), std::string(expected));
    };
    check("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello", false, "200 hello");
    check("HTTP/1.0 200 OK\ncontent-length:3\n\nabc", false, "200 abc");
    check("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel", false, "200 unfinished hel");
    check("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel", true, "bad");
    check("HTTP/1.0 404 Not Found\r\n\r\ngone", true, "404 gone");
    check("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\nA;x=y\r\n0123456789\r\n0\r\nTrailer: 1\r\n\r\n", false,
          "200 abc0123456789");
    check("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nxyz\r\n", false, "bad");
    check("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 204 No Content\r\n\r\n", false, "204 ");
    check("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n", false, "200 ", true);
    check("HTTP/1.1 200 OK\r\nContent-Length: -5\r\n\r\n", false, "bad");
    check("SSH-2.0-server\r\n\r\n", false, "bad");
    check("", true, "bad");
    const auto stays = [](std::string_view text) {
        Response response;
        response.receive(bytes(text));
        return response.connection_stays();
    };
    EXPECT_TRUE(stays("HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\na"));
    EXPECT_TRUE(!stays("HTTP/1.1 200 OK\r\nContent-Length: 1\r\nConnection: close\r\n\r\na"));
    EXPECT_TRUE(!stays("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\na"));
    EXPECT_TRUE(!stays("HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nab"));
    EXPECT_TRUE(!stays("HTTP/1.0 200 OK\r\nContent-Length: 1\r\n\r\na"));
    EXPECT_TRUE(stays("HTTP/1.0 200 OK\r\nContent-Length: 1\r\nConnection: Keep-Alive\r\n\r\na"));
    // The example of RFC 7617, and other lengths
    EXPECT_EQ(basic_credentials("Aladdin", "open sesame"), std::string("Basic QWxhZGRpbjpvcGVuIHNlc2FtZQ=="));
    EXPECT_EQ(basic_credentials("a", "b"), std::string("Basic YTpi"));
    EXPECT_EQ(basic_credentials("a", "bc"), std::string("Basic YTpiYw=="));
    EXPECT_TRUE(basic_realm("Basic realm=\"my \\\"place\\\"\"") == std::optional<std::string>("my \"place\""));
    EXPECT_TRUE(basic_realm("basic charset=x, realm=here, y=1") == std::optional<std::string>("here"));
    EXPECT_TRUE(!basic_realm("Digest realm=\"x\""));
    Response endless;
    endless.receive(bytes(std::string(300'000, 'x')));
    EXPECT_TRUE(endless.bad());
}

/// Answers one connection after the other on 127.0.0.3, which the console knows as 10.0.0.3.
class Server {
public:
    explicit Server(std::function<std::string(const std::string&)> answer) : m_answer(std::move(answer)) {
        m_listener = HostSocket::listener(0x7f000003u, 0);
        EXPECT_TRUE(m_listener != nullptr);
        if (m_listener) m_thread = std::thread([this] { run(); });
    }
    ~Server() {
        m_stop = true;
        if (m_thread.joinable()) m_thread.join();
    }
    uint16_t port() const { return m_listener ? m_listener->port() : uint16_t{0}; }
    int connections() const { return m_connections; }

private:
    static void pause() { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    void run() {
        while (!m_stop) {
            uint32_t ip = 0;
            uint16_t from = 0;
            if (const auto client = m_listener->accept(ip, from)) {
                ++m_connections;
                while (serve(*client)) {}
            } else {
                pause();
            }
        }
    }
    /// Returns whether the connection stays for the next request.
    bool serve(HostSocket& client) {
        std::string request;
        const auto complete = [&] {
            const size_t end = request.find("\r\n\r\n"), length = request.find("Content-Length: ");
            if (end == request.npos) return false;
            return length == request.npos || request.size() - end - 4 >= std::stoul(request.substr(length + 16));
        };
        const auto encrypted = [&] { return request.starts_with("\x16\x03"); };
        while (!m_stop && !complete() && !encrypted()) {
            std::vector<uint8_t> data;
            const auto status = client.receive(4096, data);
            if (status == HostSocket::Status::Wait) pause();
            else if (status != HostSocket::Status::Ok || data.empty()) return false;
            request.append(data.begin(), data.end());
        }
        const std::string answer = encrypted() ? "HTTP/1.1 400 What?\r\n\r\n" : m_answer(request);
        size_t done = 0;
        while (!m_stop && done < answer.size()) {
            size_t sent = 0;
            // In small pieces, so that the console has to wait in between.
            const auto status = client.send(bytes(std::string_view(answer).substr(done, 40)), sent);
            if (status != HostSocket::Status::Ok && status != HostSocket::Status::Wait) return false;
            done += sent;
            pause();
        }
        if (answer.find("Connection: keep-alive") != answer.npos && !request.starts_with("GET /bye ") && !m_stop) return true;
        client.finish();
        return false;
    }

    std::function<std::string(const std::string&)> m_answer;
    std::unique_ptr<HostSocket> m_listener;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_connections{0};
    std::thread m_thread;
};

struct Console {
    nid::NidRegistry nids;
    GuestMemory memory;
    CpuContext ctx;
    uint32_t next_text = 0x08900000u;

    Console() {
        prx::register_all_prx_modules(nids);
        ctx.mem = &memory;
        prx::inet::set_own_address(&ctx, 0x0a000002u);
        EXPECT_EQ(call("sceHttpEnd", {}), 0x80431001u);
        const auto ssl = [&](const char* name) { return call(name, {0x08a02000u}, "sceSsl"); };
        EXPECT_EQ(ssl("sceSslGetUsedMemoryCurrent"), 0x80435001u); // not started
        EXPECT_EQ(ssl("sceSslGetUsedMemoryMax"), 0x80435001u);
        EXPECT_EQ(ssl("sceSslInit"), 0u);
        EXPECT_EQ(ssl("sceSslGetUsedMemoryCurrent"), 0u);
        EXPECT_EQ(ssl("sceSslEnd"), 0u);
        EXPECT_EQ(call("sceHttpInit", {0x25800u}), 0u);
        EXPECT_EQ(call("sceHttpInit", {0x25800u}), 0x80431020u);
    }
    ~Console() {
        EXPECT_EQ(call("sceHttpEnd", {}), 0u);
        prx::inet::set_own_address(&ctx, 0);
    }
    uint32_t text(const std::string& value) {
        const uint32_t at = next_text;
        memory.write_block(at, value.c_str(), static_cast<uint32_t>(value.size()) + 1u);
        next_text += (static_cast<uint32_t>(value.size()) + 16u) & ~15u;
        return at;
    }
    uint32_t call(const char* name, std::initializer_list<uint32_t> arguments, const char* library = "sceHttp") {
        auto* const function = nids.lookup(library, nid::compute_nid(name));
        EXPECT_TRUE(function && function->implemented);
        if (!function) return 0;
        uint32_t r = 4;
        for (const uint32_t argument : arguments) ctx.r[r++] = argument;
        function->handler(&ctx);
        return ctx.r[2];
    }
    uint32_t request(const std::string& url, uint32_t method, uint32_t length = 0) {
        const uint32_t from = call("sceHttpCreateTemplate", {text("tester"), 1, 0});
        call("sceHttpSetRecvTimeOut", {from, 5'000'000});
        const uint32_t connection = call("sceHttpCreateConnectionWithURL", {from, text(url), 0});
        EXPECT_EQ(connection >> 24, 1u);
        return call("sceHttpCreateRequestWithURL", {connection, method, text(url), 0, length, 0});
    }
    std::string read_all(uint32_t request) {
        constexpr uint32_t to = 0x08a00000u;
        std::string result;
        for (;;) {
            const uint32_t size = call("sceHttpReadData", {request, to, 16});
            if (static_cast<int32_t>(size) < 0) return "error";
            if (size == 0) return result;
            for (uint32_t i = 0; i < size; ++i) result += static_cast<char>(memory.read_u8(to + i));
        }
    }
    uint32_t value(const char* name, uint32_t request) {
        constexpr uint32_t to = 0x08a01000u;
        memory.write_u32(to, 0xffffffffu);
        EXPECT_EQ(call(name, {request, to}), 0u);
        return memory.read_u32(to);
    }
};

void check_calls() {
    std::string last_request;
    Server server([&](const std::string& request) -> std::string {
        last_request = request;
        const auto asks = [&](const char* start) { return request.starts_with(start); };
        if (asks("GET /hello ")) return "HTTP/1.1 200 OK\r\nContent-Length: 40\r\nX-Kind: test\r\n\r\n" + std::string(40, 'h');
        if (asks("GET /cookies ")) return "HTTP/1.1 302 Found\r\nSet-Cookie: a=1\r\nSet-Cookie: b=2; Path=/x\r\nLocation: hello\r\n\r\n";
        if (asks("GET /moved ")) return "HTTP/1.1 302 Found\r\nLocation: hello\r\nContent-Length: 0\r\n\r\n";
        if (asks("GET /circle ")) return "HTTP/1.1 302 Found\r\nLocation: /circle\r\n\r\n";
        if (asks("GET /chunks ")) return "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nsome\r\n6\r\n parts\r\n0\r\n\r\n";
        if (asks("GET /broken ")) return "HTTP/1.1 200 OK\r\nContent-Length: 40\r\n\r\nshort";
        if (asks("HEAD ")) return "HTTP/1.1 200 OK\r\nContent-Length: 1234\r\n\r\n";
        if (asks("POST ")) return "HTTP/1.1 201 Created\r\n\r\n" + request.substr(request.find("\r\n\r\n") + 4);
        return "nonsense\r\n\r\n";
    });
    Console psp;
    const std::string place = "http://10.0.0.3:" + std::to_string(server.port());

    uint32_t request = psp.request(place + "/hello", 0);
    EXPECT_EQ(psp.call("sceHttpGetStatusCode", {request, 0x08a01000u}), 0x80431065u);
    EXPECT_EQ(psp.call("sceHttpAddExtraHeader", {request, psp.text("X-Mine"), psp.text("yes"), 0}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 200u);
    EXPECT_EQ(psp.value("sceHttpGetContentLength", request), 40u);
    EXPECT_EQ(psp.read_all(request), std::string(40, 'h'));
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0x80431066u);
    EXPECT_TRUE(last_request.starts_with("GET /hello HTTP/1.1\r\n"));
    for (const std::string& line : {std::string("Host: 10.0.0.3:") + std::to_string(server.port()), std::string("User-Agent: tester"), std::string("X-Mine: yes")})
        EXPECT_TRUE(last_request.find("\r\n" + line + "\r\n") != std::string::npos);

    request = psp.request(place + "/moved", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 200u);
    EXPECT_EQ(psp.read_all(request).size(), size_t{40});
    request = psp.request(place + "/moved", 0);
    EXPECT_EQ(psp.call("sceHttpDisableRedirect", {request}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 302u);
    request = psp.request(place + "/circle", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 302u);

    request = psp.request(place + "/chunks", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.call("sceHttpGetContentLength", {request, 0x08a01000u}), 0x80431071u);
    EXPECT_EQ(psp.read_all(request), std::string("some parts"));

    request = psp.request(place + "/broken", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.read_all(request), std::string("error"));
    request = psp.request(place + "/nonsense", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0x80431064u);

    request = psp.request(place + "/", 2);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetContentLength", request), 1234u);
    EXPECT_EQ(psp.call("sceHttpReadData", {request, 0x08a00000u, 16}), 0x8043106fu);

    // The content of one request in two calls
    request = psp.request(place + "/form", 1, 9);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, psp.text("name"), 4}), 0u);
    EXPECT_EQ(psp.call("sceHttpGetStatusCode", {request, 0x08a01000u}), 0x80431065u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, psp.text("=tests"), 6}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 201u);
    EXPECT_EQ(psp.read_all(request), std::string("name=test"));

    // Cookies come back with the next request, also after a redirect
    request = psp.request(place + "/cookies", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_TRUE(last_request.starts_with("GET /hello ") && last_request.find("\r\nCookie: a=1\r\n") != std::string::npos);
    request = psp.request(place + "/hello", 0);
    EXPECT_EQ(psp.call("sceHttpDisableCookie", {request}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_TRUE(last_request.find("Cookie") == std::string::npos);
    const uint32_t mine = psp.text("http://mine.test/"), to = 0x08a01000u, size_at = 0x08a01100u;
    EXPECT_EQ(psp.call("sceHttpAddCookie", {mine, psp.text("c=3 and more"), 3}), 0u);
    EXPECT_EQ(psp.call("sceHttpGetCookie", {mine, 0, size_at, 0, 0}), 0u);
    EXPECT_EQ(psp.memory.read_u32(size_at), 4u);
    EXPECT_EQ(psp.call("sceHttpGetCookie", {mine, to, size_at, 3, 0}), 0x80431104u);
    EXPECT_EQ(psp.call("sceHttpGetCookie", {mine, to, size_at, 4, 0}), 0u);
    EXPECT_EQ(psp.memory.read_cstr(to), std::string("c=3"));
    EXPECT_EQ(psp.call("sceHttpFlushCookie", {}), 0u);
    EXPECT_EQ(psp.call("sceHttpGetCookie", {mine, to, size_at, 4, 0}), 0x80431025u);
    EXPECT_EQ(psp.call("sceHttpSaveSystemCookie", {}), 0x80431078u);
    EXPECT_EQ(psp.call("sceHttpLoadSystemCookie", {}), 0u);
    EXPECT_EQ(psp.call("sceHttpLoadSystemCookie", {}), 0x80431020u);
    EXPECT_EQ(psp.call("sceHttpSaveSystemCookie", {}), 0u);

    // Without a server, with encryption, and through a proxy
    request = psp.request("http://10.0.0.4:1/", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0x80431063u);
    EXPECT_EQ(psp.value("sceHttpGetNetworkErrno", request), 111u);
    request = psp.request("https://10.0.0.3:" + std::to_string(server.port()) + "/", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0x80431075u);
    EXPECT_EQ(psp.value("sceHttpsGetSslError", request), 0x80435061u); // it did not get to encryption
    request = psp.request("http://example.com/", 2);
    EXPECT_EQ(psp.call("sceHttpSetProxy", {request, 1, 1, psp.text("10.0.0.3"), server.port()}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_TRUE(last_request.starts_with("HEAD http://example.com/ HTTP/1.1\r\nHost: example.com\r\n"));

    EXPECT_EQ(psp.call("sceHttpCreateConnectionWithURL", {1, psp.text("gopher://a/"), 0}), 0x80431061u);
    EXPECT_EQ(psp.call("sceHttpCreateConnectionWithURL", {1, psp.text("http://a:x/"), 0}), 0x80433060u);
}

std::string g_seen;            // by the functions of the program below
uint32_t g_redirect_result = 0;
void on_redirect(CpuContext* ctx) {
    g_seen += std::to_string(ctx->r[5]) + " " + std::to_string(ctx->mem->read_u32(ctx->r[6])) + " " + ctx->mem->read_cstr(ctx->r[7]) +
              " " + std::to_string(ctx->r[8]) + ";";
    ctx->r[2] = g_redirect_result;
}
/// The first password is wrong.
void on_password(CpuContext* ctx) {
    const bool first = g_seen.empty();
    g_seen += std::to_string(ctx->r[5]) + " " + ctx->mem->read_cstr(ctx->r[6]) + " " + std::to_string(ctx->r[9]) + " " +
              std::to_string(ctx->mem->read_u32(ctx->r[29] + 4)) + ";";
    ctx->mem->write_block(ctx->r[7], "me", 3);
    ctx->mem->write_block(ctx->r[8], first ? "no" : "yes", first ? 3 : 4);
    ctx->mem->write_u32(ctx->mem->read_u32(ctx->r[29]), 1); // keep it
    ctx->r[2] = 0;
}

/// Connections that stay, and functions of the program for redirects and passwords.
void check_choices() {
    Server server([&](const std::string& request) -> std::string {
        const auto asks = [&](const char* start) { return request.starts_with(start); };
        const std::string stay = request.find("\r\nConnection: keep-alive\r\n") != request.npos ? "Connection: keep-alive\r\n" : "";
        if (asks("GET /moved ")) return "HTTP/1.1 302 Found\r\nLocation: hello\r\nContent-Length: 0\r\n\r\n";
        if (asks("GET /secret ") && request.find("\r\nAuthorization: Basic bWU6eWVz\r\n") == request.npos)
            return "HTTP/1.1 401 Who?\r\nWWW-Authenticate: Digest realm=\"x\"\r\nWWW-Authenticate: Basic realm=\"place\"\r\nContent-Length: 0\r\n\r\n";
        return "HTTP/1.1 200 OK\r\n" + stay + "Content-Length: 2\r\n\r\nok";
    });
    Console psp;
    DispatchTable table;
    constexpr uint32_t kOnRedirect = 0x08800100u, kOnPassword = 0x08800200u, kInvalidId = 0x80431100u;
    table.register_function(kOnRedirect, &on_redirect);
    table.register_function(kOnPassword, &on_password);
    psp.ctx.dispatch_table = &table;
    psp.ctx.r[29] = 0x08b00000u;
    const std::string place = "http://10.0.0.3:" + std::to_string(server.port());

    // Every request has a connection of its own, unless the program wants to keep it.
    const uint32_t from = psp.call("sceHttpCreateTemplate", {psp.text("tester"), 1, 0});
    psp.call("sceHttpSetRecvTimeOut", {from, 5'000'000});
    const auto ask_from = [&](uint32_t connection, const char* path) {
        const uint32_t request = psp.call("sceHttpCreateRequestWithURL", {connection, 0, psp.text(place + path), 0, 0, 0});
        EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
        EXPECT_EQ(psp.read_all(request), std::string("ok"));
        EXPECT_EQ(psp.call("sceHttpDeleteRequest", {request}), 0u);
    };
    const auto connections_for = [&](uint32_t keep, const char* change, const char* path) {
        const int before = server.connections();
        const uint32_t connection = psp.call("sceHttpCreateConnectionWithURL", {from, psp.text(place), keep});
        if (change) EXPECT_EQ(psp.call(change, {connection}), 0u);
        for (int i = 0; i < 3; ++i) ask_from(connection, path);
        EXPECT_EQ(psp.call("sceHttpDeleteConnection", {connection}), 0u);
        return server.connections() - before;
    };
    EXPECT_EQ(connections_for(0, nullptr, "/a"), 3);
    EXPECT_EQ(connections_for(1, nullptr, "/a"), 1);
    EXPECT_EQ(connections_for(0, "sceHttpEnableKeepAlive", "/a"), 1);
    EXPECT_EQ(connections_for(1, "sceHttpDisableKeepAlive", "/a"), 3);
    EXPECT_EQ(connections_for(1, nullptr, "/bye"), 3); // the server leaves although it said that it stays

    for (const char* name : {"sceHttpEnableKeepAlive", "sceHttpDisableAuth", "sceHttpEnableCache", "sceHttpDisableNagle",
                             "sceHttpSetRedirectCallback", "sceHttpSetAuthInfoCB", "sceHttpsGetSslError"})
        EXPECT_EQ(psp.call(name, {0x00FFFFFFu, 0, 0}), kInvalidId);

    uint32_t request = psp.request(place + "/moved", 0);
    EXPECT_EQ(psp.call("sceHttpSetRedirectCallback", {request, kOnRedirect, 7}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 200u);
    EXPECT_EQ(g_seen, std::string("302 0 hello 7;"));
    g_redirect_result = 0xFFFFFFFFu;
    request = psp.request(place + "/moved", 0);
    EXPECT_EQ(psp.call("sceHttpSetRedirectCallback", {request, kOnRedirect, 7}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 302u);

    g_seen.clear();
    request = psp.request(place + "/secret", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 401u);
    request = psp.request(place + "/secret", 0);
    EXPECT_EQ(psp.call("sceHttpSetAuthInfoCallback", {request, kOnPassword, 9}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 200u);
    EXPECT_EQ(g_seen, std::string("0 place 0 9;0 place 0 9;"));
    // It was kept, so the next request needs no question. And none at all without passwords.
    request = psp.request(place + "/secret", 0);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 200u);
    request = psp.request(place + "/secret", 0);
    EXPECT_EQ(psp.call("sceHttpDisableAuth", {request}), 0u);
    EXPECT_EQ(psp.call("sceHttpSendRequest", {request, 0, 0}), 0u);
    EXPECT_EQ(psp.value("sceHttpGetStatusCode", request), 401u);
}

/// The computer's encryption. That it works with real servers, and refuses wrong certificates, was tried by hand.
void check_encryption() {
    using State = SecureClient::State;
    const auto client = SecureClient::create("psp.example");
    if (!client) return; // not on this system
    std::vector<uint8_t> hello, plain, answer;
    client->begin(hello);
    EXPECT_TRUE(client->state() == State::Greeting);
    const std::string text(hello.begin(), hello.end());
    EXPECT_TRUE(text.starts_with("\x16\x03") && text.find("psp.example") != text.npos);
    EXPECT_TRUE(!client->encrypt(hello, answer) && answer.empty()); // too early
    const std::string alert{"\x15\x03\x03\x00\x02\x02\x28", 7}; // "handshake failure", in two pieces
    client->receive(bytes(alert.substr(0, 3)), plain, answer);
    EXPECT_TRUE(client->state() == State::Greeting);
    client->receive(bytes(alert.substr(3)), plain, answer);
    EXPECT_TRUE(client->state() == State::Failed && plain.empty());
}

/// What the PSP's menu asks about connections, beyond what games do.
void check_menu_calls() {
    anypsp::GuestMemory mem;
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    anypsp::CpuContext ctx{};
    ctx.mem = &mem;
    ctx.nids = &nids;
    constexpr uint32_t kOut = 0x08a00000u, kHandler = 0x08800000u;
    const auto call = [&](const char* library, uint32_t nid, uint32_t a, uint32_t b = 0, uint32_t c = 0) {
        const auto* entry = nids.lookup(library, nid);
        EXPECT_TRUE(entry && entry->handler);
        if (!entry || !entry->handler) return 0xffffffffu;
        ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = c;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    const auto control = [&](const char* name, uint32_t a, uint32_t b = 0) {
        return call("sceNetApctl", anypsp::nid::compute_nid(name), a, b);
    };
    // The settings that were used last, and their name.
    EXPECT_EQ(call("sceUtility", anypsp::nid::compute_nid("sceUtilityGetNetParamLatestID"), kOut), 0u);
    EXPECT_EQ(mem.read_u32(kOut), 1u);
    EXPECT_EQ(call("sceUtility_netparam_internal", 0x67C2105Bu, 1, 0, kOut), 0u); // sceUtilityGetNetParamInt
    EXPECT_EQ(mem.read_cstr(kOut), std::string("AnyPSP"));
    EXPECT_EQ(call("sceUtility_netparam_internal", 0x67C2105Bu, 2, 0, kOut), 0x80110601u);
    // Its handlers do not take the places of the program's two.
    EXPECT_EQ(control("sceNetApctlInit", 0x1000, 0x20), 0u);
    EXPECT_EQ(control("sceNetApctlAddHandler", kHandler), 0u);
    EXPECT_EQ(control("sceNetApctlAddHandler", kHandler), 1u);
    EXPECT_TRUE(control("sceNetApctlAddHandler", kHandler) >= 0x80000000u);
    EXPECT_EQ(control("sceNetApctlAddInternalHandler", kHandler), 0u);
    EXPECT_EQ(control("sceNetApctlAddInternal03Handler", kHandler), 0u);
    EXPECT_EQ(control("sceNetApctlDelInternalHandler", 0), 0u);
    EXPECT_TRUE(control("sceNetApctlDelInternalHandler", 0) >= 0x80000000u);
    EXPECT_EQ(control("sceNetApctlDelHandler", 0), 0u);
    EXPECT_EQ(control("sceNetApctlDelInternal03Handler", 0), 0u);
    control("sceNetApctlTerm", 0);
}

void set_internet_variable(const char* value) {
#ifdef _WIN32
    _putenv_s("ANYPSP_INTERNET", value);
#else
    if (*value) setenv("ANYPSP_INTERNET", value, 1);
    else unsetenv("ANYPSP_INTERNET");
#endif
}

} // namespace

void run_http_tests() {
    check_urls();
    check_cookies();
    check_responses();
    check_encryption();
    set_internet_variable("here");
    check_calls();
    check_choices();
    check_menu_calls();
    set_internet_variable("");
}
