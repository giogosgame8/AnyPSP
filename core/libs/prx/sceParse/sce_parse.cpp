#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>

namespace anypsp::prx {
namespace {

constexpr uint32_t SCE_OK = 0u;
constexpr uint32_t SCE_URI_ERROR_INVALID_ARG = 0x80410101u;
// As recordings of a PSP show them.
constexpr uint32_t kUriNoTarget = 0x804331FEu, kUriTooLong = 0x80433022u, kUriInvalid = 0x80433060u;
constexpr uint32_t SCE_HTTP_ERROR_PARSE = 0x80431062u;

bool is_unreserved_uri_char(unsigned char c) {
    return std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '*';
}

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string uri_escape_str(const std::string& src) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(src.size() * 3);
    for (unsigned char c : src) {
        if (is_unreserved_uri_char(c)) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0Fu]);
            out.push_back(kHex[c & 0x0Fu]);
        }
    }
    return out;
}

/// Writes a result with its end. When there is no room it writes what fits, but not the length.
void write_uri_text(CpuContext* ctx, const std::string& text, uint32_t result) {
    const uint32_t target = ctx->r[4], length_address = ctx->r[5], room = ctx->r[6];
    const auto needed = static_cast<uint32_t>(text.size() + 1);
    ctx->r[2] = result;
    if (target != 0) {
        ctx->mem->write_block(target, text.c_str(), std::min(needed, room));
        if (needed > room) {
            ctx->r[2] = kUriTooLong;
            return;
        }
    }
    if (length_address != 0) ctx->mem->write_u32(length_address, needed);
}

// int sceUriEscape(char *escaped, uint32_t *escapedLen, uint32_t escapedSize, const char *src)
void sceUriEscape(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[7]) {
        ctx->r[2] = SCE_URI_ERROR_INVALID_ARG;
        return;
    }
    write_uri_text(ctx, uri_escape_str(ctx->mem->read_cstr(ctx->r[7], 4096)), SCE_OK);
}

// int sceUriUnescape(char *unescaped, uint32_t *unescapedLen, uint32_t unescapedSize, const char *src)
void sceUriUnescape(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[7]) {
        ctx->r[2] = SCE_URI_ERROR_INVALID_ARG;
        return;
    }
    const std::string src = ctx->mem->read_cstr(ctx->r[7], 4096);
    std::string text;
    auto result = static_cast<uint32_t>(src.size()); // and 2 more for each escaped character
    for (size_t i = 0; i < src.size(); ++i) {
        if (src[i] != '%') {
            text.push_back(src[i]);
            continue;
        }
        const int high = i + 2 < src.size() ? hex_val(src[i + 1]) : -1;
        const int low = high >= 0 ? hex_val(src[i + 2]) : -1;
        if (low < 0) {
            ctx->r[2] = kUriInvalid;
            return;
        }
        text.push_back(static_cast<char>(high << 4 | low));
        i += 2;
        result += 2u;
    }
    write_uri_text(ctx, text, result);
}

struct Uri {
    std::string scheme, user, password, host, path, query, fragment;
    bool no_slash = true;
    uint32_t port = 0;
};

/// Splits an address the way the PSP does. Returns false for a port it does not accept.
bool split_uri(const std::string& text, Uri& uri) {
    const auto letter = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    size_t at = 0;
    const size_t colon = text.find(':');
    const auto in_scheme = [&](char c) { return letter(c) || c == '+' || c == '-' || c == '.'; };
    if (colon != std::string::npos && colon > 0 && std::all_of(text.begin(), text.begin() + colon, in_scheme)) {
        uri.scheme = text.substr(0, colon);
        at = colon + 1;
        uri.no_slash = text.compare(at, 2, "//") != 0;
        if (!uri.no_slash) at += 2;
        std::string lower = uri.scheme;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        uri.port = lower == "http" ? 80u : lower == "https" ? 443u : 0u;
    }
    const auto part_end = [&](const char* ends, size_t from) { return std::min(text.find_first_of(ends, from), text.size()); };
    const size_t end = part_end("/?#", at);
    if (const size_t sign = text.find('@', at); sign < end) {
        const size_t split = std::min(text.find(':', at), sign);
        uri.user = text.substr(at, split - at);
        if (split < sign) uri.password = text.substr(split + 1, sign - split - 1);
        at = sign + 1;
    }
    size_t host_end = at;
    while (host_end < end && (letter(text[host_end]) || text[host_end] == '-' || text[host_end] == '.')) ++host_end;
    uri.host = text.substr(at, host_end - at);
    at = host_end;
    if (!uri.host.empty() && at < end && text[at] == ':') {
        const std::string port = text.substr(at + 1, end - at - 1);
        constexpr size_t kMostDigits = 5;
        constexpr unsigned long kLargest = 65536; // which becomes 0
        if (port.size() > kMostDigits || port.find_first_not_of("0123456789") != std::string::npos) return false;
        if (!port.empty()) {
            const unsigned long number = std::strtoul(port.c_str(), nullptr, 10);
            if (number > kLargest) return false;
            uri.port = static_cast<uint32_t>(number) & 0xFFFFu;
        }
        at = end;
    }
    const size_t path_end = part_end("?#", at), query_end = part_end("#", path_end);
    uri.path = text.substr(at, path_end - at);
    uri.query = text.substr(path_end, query_end - path_end);
    uri.fragment = text.substr(query_end);
    return true;
}

// int sceUriParse(SceUriElement *out, const char *uri, void *work, uint32_t *workSize, uint32_t workBufSize)
// SceUriElement: noSlash, scheme, user, password, host, path, query, fragment (4 bytes each), port (2)
void sceUriParse(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], text = ctx->r[5], work = ctx->r[6], size_address = ctx->r[7], room = ctx->r[8];
    Uri uri;
    if (!ctx->mem || text == 0 || !split_uri(ctx->mem->read_cstr(text, 4096), uri)) {
        ctx->r[2] = kUriInvalid;
        return;
    }
    const std::string* const parts[] = {&uri.scheme, &uri.user, &uri.password, &uri.host,
                                        &uri.path, &uri.query, &uri.fragment};
    uint32_t size = 0;
    for (const auto* part : parts) size += static_cast<uint32_t>(part->size() + 1);
    const bool fill = out != 0 && work != 0; // otherwise it only tells the size
    if (!fill && size_address == 0) {
        ctx->r[2] = kUriNoTarget;
        return;
    }
    if (fill && size > room) {
        ctx->r[2] = kUriTooLong;
        return;
    }
    if (size_address != 0) ctx->mem->write_u32(size_address, size);
    if (fill) {
        uint32_t field = out, target = work;
        ctx->mem->write_u32(field, uri.no_slash ? 1u : 0u);
        for (const auto* part : parts) {
            const auto bytes = static_cast<uint32_t>(part->size() + 1);
            ctx->mem->write_block(target, part->c_str(), bytes);
            ctx->mem->write_u32(field += 4u, target);
            target += bytes;
        }
        ctx->mem->write_u32(field + 4u, uri.port);
    }
    ctx->r[2] = SCE_OK;
}

// int sceUriBuild(char *uri, uint32_t *uriLen, uint32_t uriSize, const SceUriElement *elem, uint32_t flags)
// The flags say which parts are wanted. They, the slashes and that a usual port is left out are as in JPCSP and PPSSPP.
void sceUriBuild(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[7]) {
        ctx->r[2] = SCE_URI_ERROR_INVALID_ARG;
        return;
    }
    const uint32_t elem = ctx->r[7];
    const uint32_t flags = ctx->r[8];
    const auto part = [&](uint32_t off, uint32_t flag) -> std::string {
        const uint32_t ptr = (flags & flag) != 0 ? ctx->mem->read_u32(elem + off) : 0u;
        return ptr ? ctx->mem->read_cstr(ptr, 1024) : std::string{};
    };
    const std::string scheme = part(4, 0x01u);
    const std::string user = part(8, 0x10u);
    const std::string pass = part(12, 0x20u);
    const std::string host = part(16, 0x02u);
    const std::string path = part(20, 0x08u);
    const std::string query = part(24, 0x40u);
    const std::string fragment = part(28, 0x80u);
    uint32_t port = (flags & 0x04u) != 0 ? ctx->mem->read_u16(elem + 32) : 0u;
    if (const uint32_t at = ctx->mem->read_u32(elem + 4); at != 0 && port != 0) {
        const std::string name = ctx->mem->read_cstr(at, 1024);
        if ((name == "http" && port == 80) || (name == "https" && port == 443)) port = 0;
    }

    std::string out;
    if (!scheme.empty()) out += scheme + ":";
    if (ctx->mem->read_u32(elem) == 0) out += "//";
    if (!user.empty()) {
        out += user;
        if (!pass.empty()) out += ":" + pass;
        out += "@";
    }
    out += host;
    if (port != 0) out += ":" + std::to_string(port);
    out += path + query + fragment; // sceUriParse leaves "?" and "#" in them

    const uint32_t needed = static_cast<uint32_t>(out.size() + 1);
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], needed);
    if (ctx->r[4] != 0 && ctx->r[6] > 0) {
        const size_t copy_len = std::min<size_t>(out.size(), static_cast<size_t>(ctx->r[6]) - 1);
        if (copy_len > 0) ctx->mem->write_block(ctx->r[4], out.data(), copy_len);
        ctx->mem->write_u8(ctx->r[4] + static_cast<uint32_t>(copy_len), 0);
    }
    ctx->r[2] = SCE_OK;
}

// int sceParseHttpStatusLine(const char *header, uint32_t headerLen, int *major, int *minor, int *statusCode, const char **reason, uint32_t *reasonLen)
void sceParseHttpStatusLine(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || ctx->r[5] == 0) {
        ctx->r[2] = SCE_HTTP_ERROR_PARSE;
        return;
    }
    const std::string buf = ctx->mem->read_cstr(ctx->r[4], std::min<uint32_t>(ctx->r[5], 4096));
    if (buf.rfind("HTTP/", 0) != 0) {
        ctx->r[2] = SCE_HTTP_ERROR_PARSE;
        return;
    }
    const auto dot = buf.find('.', 5);
    const auto sp1 = buf.find(' ', 5);
    if (dot == std::string::npos || sp1 == std::string::npos || dot > sp1) {
        ctx->r[2] = SCE_HTTP_ERROR_PARSE;
        return;
    }
    const int major = std::atoi(buf.substr(5, dot - 5).c_str());
    const int minor = std::atoi(buf.substr(dot + 1, sp1 - dot - 1).c_str());
    size_t code_start = sp1;
    while (code_start < buf.size() && buf[code_start] == ' ') ++code_start;
    const int code = std::atoi(buf.substr(code_start, 3).c_str());
    if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], static_cast<uint32_t>(major));
    if (ctx->r[7] != 0) ctx->mem->write_u32(ctx->r[7], static_cast<uint32_t>(minor));
    {
        // Arguments 5-7 arrive in $t0-$t2 (PSP EABI).
        const uint32_t status_ptr = ctx->r[8];
        const uint32_t reason_ptr = ctx->r[9];
        const uint32_t reason_len_ptr = ctx->r[10];
        if (status_ptr != 0) ctx->mem->write_u32(status_ptr, static_cast<uint32_t>(code));
        size_t rpos = code_start;
        while (rpos < buf.size() && std::isdigit(static_cast<unsigned char>(buf[rpos]))) ++rpos;
        while (rpos < buf.size() && buf[rpos] == ' ') ++rpos;
        size_t rend = buf.find_first_of("\r\n", rpos);
        if (rend == std::string::npos) rend = buf.size();
        if (reason_ptr != 0) ctx->mem->write_u32(reason_ptr, ctx->r[4] + static_cast<uint32_t>(rpos));
        if (reason_len_ptr != 0) ctx->mem->write_u32(reason_len_ptr, static_cast<uint32_t>(rend - rpos));
    }
    ctx->r[2] = SCE_OK;
}

bool ascii_iequals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// int sceParseHttpResponseHeader(const char *header, uint32_t headerLen, const char *fieldName, const char **fieldVal, uint32_t *fieldValLen)
void sceParseHttpResponseHeader(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[6]) {
        ctx->r[2] = SCE_HTTP_ERROR_PARSE;
        return;
    }
    const std::string buf = ctx->mem->read_cstr(ctx->r[4], std::min<uint32_t>(ctx->r[5], 8192));
    const std::string target = ctx->mem->read_cstr(ctx->r[6], 256);
    size_t line_start = 0;
    while (line_start < buf.size()) {
        size_t line_end = buf.find('\n', line_start);
        if (line_end == std::string::npos) line_end = buf.size();
        size_t trimmed_end = line_end;
        if (trimmed_end > line_start && buf[trimmed_end - 1] == '\r') --trimmed_end;
        const size_t colon = buf.find(':', line_start);
        if (colon != std::string::npos && colon < trimmed_end) {
            const std::string name = buf.substr(line_start, colon - line_start);
            if (ascii_iequals(name, target)) {
                size_t val_start = colon + 1;
                while (val_start < trimmed_end && (buf[val_start] == ' ' || buf[val_start] == '\t')) {
                    ++val_start;
                }
                if (ctx->r[7] != 0) {
                    ctx->mem->write_u32(ctx->r[7], ctx->r[4] + static_cast<uint32_t>(val_start));
                }
                if (ctx->r[8] != 0) { // fifth argument ($t0 in the PSP's EABI)
                    ctx->mem->write_u32(ctx->r[8], static_cast<uint32_t>(trimmed_end - val_start));
                }
                ctx->r[2] = SCE_OK;
                return;
            }
        }
        line_start = (line_end < buf.size()) ? (line_end + 1) : buf.size();
    }
    ctx->r[2] = SCE_HTTP_ERROR_PARSE;
}

} // namespace

void register_sce_parse(nid::NidRegistry& reg) {
    // sceParseUri (4/4)
    reg.register_by_name("sceParseUri", "sceUriEscape", &sceUriEscape, true);
    reg.register_by_name("sceParseUri", "sceUriUnescape", &sceUriUnescape, true);
    reg.register_by_name("sceParseUri", "sceUriParse", &sceUriParse, true);
    reg.register_by_name("sceParseUri", "sceUriBuild", &sceUriBuild, true);
    // sceParseHttp (2/2)
    reg.register_by_name("sceParseHttp", "sceParseHttpStatusLine", &sceParseHttpStatusLine, true);
    reg.register_by_name("sceParseHttp", "sceParseHttpResponseHeader", &sceParseHttpResponseHeader, true);
}

} // namespace anypsp::prx
