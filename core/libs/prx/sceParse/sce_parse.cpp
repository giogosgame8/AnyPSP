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
constexpr uint32_t SCE_HTTP_ERROR_PARSE = 0x80431062u;

bool is_unreserved_uri_char(unsigned char c) {
    return std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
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

std::string uri_unescape_str(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    for (size_t i = 0; i < src.size(); ++i) {
        if (src[i] == '%' && i + 2 < src.size()) {
            const int hi = hex_val(src[i + 1]);
            const int lo = hex_val(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(src[i]);
    }
    return out;
}

// int sceUriEscape(char *escaped, uint32_t *escapedLen, uint32_t escapedSize, const char *src)
void sceUriEscape(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[7]) {
        ctx->r[2] = SCE_URI_ERROR_INVALID_ARG;
        return;
    }
    const std::string src = ctx->mem->read_cstr(ctx->r[7], 4096);
    const std::string escaped = uri_escape_str(src);
    const uint32_t needed = static_cast<uint32_t>(escaped.size() + 1);
    if (ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], needed);
    }
    if (ctx->r[4] != 0 && ctx->r[6] > 0) {
        const size_t copy_len = std::min<size_t>(escaped.size(), static_cast<size_t>(ctx->r[6]) - 1);
        if (copy_len > 0) {
            ctx->mem->write_block(ctx->r[4], escaped.data(), copy_len);
        }
        ctx->mem->write_u8(ctx->r[4] + static_cast<uint32_t>(copy_len), 0);
    }
    ctx->r[2] = SCE_OK;
}

// int sceUriUnescape(char *unescaped, uint32_t *unescapedLen, uint32_t unescapedSize, const char *src)
void sceUriUnescape(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[7]) {
        ctx->r[2] = SCE_URI_ERROR_INVALID_ARG;
        return;
    }
    const std::string src = ctx->mem->read_cstr(ctx->r[7], 4096);
    const std::string unescaped = uri_unescape_str(src);
    const uint32_t needed = static_cast<uint32_t>(unescaped.size() + 1);
    if (ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], needed);
    }
    if (ctx->r[4] != 0 && ctx->r[6] > 0) {
        const size_t copy_len = std::min<size_t>(unescaped.size(), static_cast<size_t>(ctx->r[6]) - 1);
        if (copy_len > 0) {
            ctx->mem->write_block(ctx->r[4], unescaped.data(), copy_len);
        }
        ctx->mem->write_u8(ctx->r[4] + static_cast<uint32_t>(copy_len), 0);
    }
    ctx->r[2] = SCE_OK;
}

// int sceUriParse(SceUriElement *out, const char *uri, void *work, uint32_t *workSize, uint32_t workBufSize)
void sceUriParse(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[5]) {
        ctx->r[2] = SCE_URI_ERROR_INVALID_ARG;
        return;
    }
    const std::string uri = ctx->mem->read_cstr(ctx->r[5], 4096);
    if (ctx->r[4] != 0) {
        // SceUriElement layout: opaqueFlag(4), scheme(4), username(4), password(4),
        // hostname(4), path(4), query(4), fragment(4), port(2), reserved(2)
        for (uint32_t off = 0; off < 36; off += 4) {
            ctx->mem->write_u32(ctx->r[4] + off, 0);
        }
        uint16_t port = 0;
        const auto scheme_end = uri.find("://");
        size_t pos = 0;
        std::string scheme, host, path, query, fragment;
        if (scheme_end != std::string::npos) {
            scheme = uri.substr(0, scheme_end);
            pos = scheme_end + 3;
            port = (scheme == "https") ? 443 : 80;
        }
        const auto frag_pos = uri.find('#', pos);
        std::string main_part = (frag_pos != std::string::npos) ? uri.substr(pos, frag_pos - pos) : uri.substr(pos);
        if (frag_pos != std::string::npos) fragment = uri.substr(frag_pos + 1);
        const auto query_pos = main_part.find('?');
        if (query_pos != std::string::npos) {
            query = main_part.substr(query_pos + 1);
            main_part = main_part.substr(0, query_pos);
        }
        const auto path_pos = main_part.find('/');
        if (path_pos != std::string::npos) {
            host = main_part.substr(0, path_pos);
            path = main_part.substr(path_pos);
        } else {
            host = main_part;
            path = "/";
        }
        const auto colon_pos = host.find(':');
        if (colon_pos != std::string::npos) {
            port = static_cast<uint16_t>(std::strtoul(host.substr(colon_pos + 1).c_str(), nullptr, 10));
            host = host.substr(0, colon_pos);
        }

        const uint32_t work_addr = ctx->r[6];
        const uint32_t work_cap = (ctx->r[29] != 0) ? ctx->mem->read_u32(ctx->r[29] + 16) : 0u;
        uint32_t cursor = 0;
        auto store_str = [&](const std::string& s) -> uint32_t {
            if (work_addr == 0 || s.empty()) return 0;
            const uint32_t need = static_cast<uint32_t>(s.size() + 1);
            if (work_cap != 0 && cursor + need > work_cap) return 0;
            const uint32_t dst = work_addr + cursor;
            ctx->mem->write_block(dst, s.c_str(), need);
            cursor += need;
            return dst;
        };

        ctx->mem->write_u32(ctx->r[4] + 4, store_str(scheme));
        ctx->mem->write_u32(ctx->r[4] + 16, store_str(host));
        ctx->mem->write_u32(ctx->r[4] + 20, store_str(path));
        ctx->mem->write_u32(ctx->r[4] + 24, store_str(query));
        ctx->mem->write_u32(ctx->r[4] + 28, store_str(fragment));
        ctx->mem->write_u16(ctx->r[4] + 32, port);
        if (ctx->r[7] != 0) {
            ctx->mem->write_u32(ctx->r[7], cursor);
        }
    }
    ctx->r[2] = SCE_OK;
}

// int sceUriBuild(char *uri, uint32_t *uriLen, uint32_t uriSize, const SceUriElement *elem, uint32_t flags)
void sceUriBuild(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[7]) {
        ctx->r[2] = SCE_URI_ERROR_INVALID_ARG;
        return;
    }
    const uint32_t elem = ctx->r[7];
    auto rd_str = [&](uint32_t off) -> std::string {
        const uint32_t ptr = ctx->mem->read_u32(elem + off);
        return ptr ? ctx->mem->read_cstr(ptr, 1024) : std::string{};
    };
    const std::string scheme = rd_str(4);
    const std::string user = rd_str(8);
    const std::string pass = rd_str(12);
    const std::string host = rd_str(16);
    const std::string path = rd_str(20);
    const std::string query = rd_str(24);
    const std::string fragment = rd_str(28);
    const uint16_t port = ctx->mem->read_u16(elem + 32);

    std::string out;
    if (!scheme.empty()) out += scheme + "://";
    if (!user.empty()) {
        out += user;
        if (!pass.empty()) out += ":" + pass;
        out += "@";
    }
    out += host;
    if (port != 0) out += ":" + std::to_string(port);
    if (!path.empty()) out += path;
    if (!query.empty()) out += "?" + query;
    if (!fragment.empty()) out += "#" + fragment;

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
    if (ctx->r[29] != 0) {
        const uint32_t status_ptr = ctx->mem->read_u32(ctx->r[29] + 16);
        const uint32_t reason_ptr = ctx->mem->read_u32(ctx->r[29] + 20);
        const uint32_t reason_len_ptr = ctx->mem->read_u32(ctx->r[29] + 24);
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
                if (ctx->r[29] != 0) {
                    const uint32_t len_ptr = ctx->mem->read_u32(ctx->r[29] + 16);
                    if (len_ptr != 0) {
                        ctx->mem->write_u32(len_ptr, static_cast<uint32_t>(trimmed_end - val_start));
                    }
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
