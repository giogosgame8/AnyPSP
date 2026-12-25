#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// Clean-room REAL scePaf stdlib, heap, string, wide-string & math functions.
// Promoted from Yellow (sce_paf_wave_i.cpp) -> Green after real implementation.
// ---------------------------------------------------------------------------
uint32_t g_paf_heap_cursor = 0x09A00000u;
std::mt19937 g_paf_rng(0x12345678u);

void paf_memcpy(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5] && ctx->r[6]) {
        std::vector<uint8_t> buf(ctx->r[6]);
        ctx->mem->read_block(ctx->r[5], buf.data(), ctx->r[6]);
        ctx->mem->write_block(ctx->r[4], buf.data(), ctx->r[6]);
    }
    ctx->r[2] = ctx->r[4];
}

void paf_memmove(CpuContext* ctx) { paf_memcpy(ctx); }

void paf_memset(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[6]) {
        std::vector<uint8_t> buf(ctx->r[6], static_cast<uint8_t>(ctx->r[5] & 0xFFu));
        ctx->mem->write_block(ctx->r[4], buf.data(), ctx->r[6]);
    }
    ctx->r[2] = ctx->r[4];
}

void paf_memcmp(CpuContext* ctx) {
    int32_t res = 0;
    if (ctx->mem && ctx->r[4] && ctx->r[5] && ctx->r[6]) {
        for (uint32_t i = 0; i < ctx->r[6]; ++i) {
            const uint8_t a = ctx->mem->read_u8(ctx->r[4] + i);
            const uint8_t b = ctx->mem->read_u8(ctx->r[5] + i);
            if (a != b) { res = static_cast<int32_t>(a) - static_cast<int32_t>(b); break; }
        }
    }
    ctx->r[2] = static_cast<uint32_t>(res);
}

void paf_alloc_aligned(CpuContext* ctx, uint32_t size, uint32_t align) {
    const uint32_t a = align ? align : 16u;
    const uint32_t aligned = (g_paf_heap_cursor + a - 1u) & ~(a - 1u);
    const uint32_t sz = (size + 15u) & ~15u;
    if (sz == 0 || aligned + sz > 0x09E80000u) { ctx->r[2] = 0; return; }
    g_paf_heap_cursor = aligned + sz;
    ctx->r[2] = aligned;
}

void paf_malloc(CpuContext* ctx) { paf_alloc_aligned(ctx, ctx->r[4], 16u); }
void paf_calloc(CpuContext* ctx) {
    const uint32_t total = ctx->r[4] * ctx->r[5];
    paf_alloc_aligned(ctx, total, 16u);
    if (ctx->mem && ctx->r[2] && total) {
        std::vector<uint8_t> zeros(total, 0);
        ctx->mem->write_block(ctx->r[2], zeros.data(), total);
    }
}
void paf_memalign(CpuContext* ctx) { paf_alloc_aligned(ctx, ctx->r[5], ctx->r[4]); }
void paf_free(CpuContext* ctx) { ctx->r[2] = 0; }

void paf_strlen(CpuContext* ctx) {
    ctx->r[2] = (ctx->mem && ctx->r[4]) ? static_cast<uint32_t>(ctx->mem->read_cstr(ctx->r[4], 65536).size()) : 0u;
}

void paf_strcpy(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5]) {
        const std::string s = ctx->mem->read_cstr(ctx->r[5], 65536);
        ctx->mem->write_block(ctx->r[4], s.c_str(), s.size() + 1);
    }
    ctx->r[2] = ctx->r[4];
}

void paf_strncpy(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5] && ctx->r[6]) {
        bool ended = false;
        for (uint32_t i = 0; i < ctx->r[6]; ++i) {
            const uint8_t c = ended ? 0 : ctx->mem->read_u8(ctx->r[5] + i);
            if (c == 0) ended = true;
            ctx->mem->write_u8(ctx->r[4] + i, c);
        }
    }
    ctx->r[2] = ctx->r[4];
}

void paf_strcat(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5]) {
        const std::string dst = ctx->mem->read_cstr(ctx->r[4], 65536);
        const std::string src = ctx->mem->read_cstr(ctx->r[5], 65536);
        ctx->mem->write_block(ctx->r[4] + static_cast<uint32_t>(dst.size()), src.c_str(), src.size() + 1);
    }
    ctx->r[2] = ctx->r[4];
}

void paf_strncat(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5] && ctx->r[6]) {
        const std::string dst = ctx->mem->read_cstr(ctx->r[4], 65536);
        uint32_t pos = ctx->r[4] + static_cast<uint32_t>(dst.size());
        uint32_t i = 0;
        for (; i < ctx->r[6]; ++i) {
            const uint8_t c = ctx->mem->read_u8(ctx->r[5] + i);
            if (c == 0) break;
            ctx->mem->write_u8(pos + i, c);
        }
        ctx->mem->write_u8(pos + i, 0);
    }
    ctx->r[2] = ctx->r[4];
}

void paf_strcmp(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0; return; }
    const std::string a = ctx->mem->read_cstr(ctx->r[4], 65536);
    const std::string b = ctx->mem->read_cstr(ctx->r[5], 65536);
    ctx->r[2] = static_cast<uint32_t>(a.compare(b));
}

void paf_strncmp(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5] || !ctx->r[6]) { ctx->r[2] = 0; return; }
    for (uint32_t i = 0; i < ctx->r[6]; ++i) {
        const uint8_t a = ctx->mem->read_u8(ctx->r[4] + i);
        const uint8_t b = ctx->mem->read_u8(ctx->r[5] + i);
        if (a != b) { ctx->r[2] = static_cast<uint32_t>(static_cast<int32_t>(a) - static_cast<int32_t>(b)); return; }
        if (a == 0) break;
    }
    ctx->r[2] = 0;
}

void paf_strcasecmp(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0; return; }
    const std::string a = ctx->mem->read_cstr(ctx->r[4], 65536);
    const std::string b = ctx->mem->read_cstr(ctx->r[5], 65536);
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const int ca = std::tolower(static_cast<unsigned char>(a[i]));
        const int cb = std::tolower(static_cast<unsigned char>(b[i]));
        if (ca != cb) { ctx->r[2] = static_cast<uint32_t>(ca - cb); return; }
    }
    ctx->r[2] = static_cast<uint32_t>(static_cast<int>(a.size()) - static_cast<int>(b.size()));
}

void paf_strchr(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    const uint8_t ch = static_cast<uint8_t>(ctx->r[5] & 0xFFu);
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 65536);
    const size_t pos = s.find(static_cast<char>(ch));
    ctx->r[2] = (pos != std::string::npos) ? (ctx->r[4] + static_cast<uint32_t>(pos)) : (ch == 0 ? ctx->r[4] + static_cast<uint32_t>(s.size()) : 0u);
}

void paf_strrchr(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    const uint8_t ch = static_cast<uint8_t>(ctx->r[5] & 0xFFu);
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 65536);
    const size_t pos = s.rfind(static_cast<char>(ch));
    ctx->r[2] = (pos != std::string::npos) ? (ctx->r[4] + static_cast<uint32_t>(pos)) : (ch == 0 ? ctx->r[4] + static_cast<uint32_t>(s.size()) : 0u);
}

void paf_strstr(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0; return; }
    const std::string hay = ctx->mem->read_cstr(ctx->r[4], 65536);
    const std::string needle = ctx->mem->read_cstr(ctx->r[5], 65536);
    const size_t pos = hay.find(needle);
    ctx->r[2] = (pos != std::string::npos) ? (ctx->r[4] + static_cast<uint32_t>(pos)) : 0u;
}

void paf_atoi(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    ctx->r[2] = static_cast<uint32_t>(std::atoi(ctx->mem->read_cstr(ctx->r[4], 64).c_str()));
}

void paf_strtol(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 64);
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, static_cast<int>(ctx->r[6]));
    if (ctx->r[5]) {
        ctx->mem->write_u32(ctx->r[5], ctx->r[4] + static_cast<uint32_t>(end - s.c_str()));
    }
    ctx->r[2] = static_cast<uint32_t>(v);
}

// Wide strings (UTF-16 / 16-bit wchar_t on PSP)
void paf_wcslen(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    uint32_t len = 0;
    while (len < 65536 && ctx->mem->read_u16(ctx->r[4] + len * 2u) != 0) ++len;
    ctx->r[2] = len;
}
void paf_wcscpy(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5]) {
        for (uint32_t i = 0; i < 65536; ++i) {
            const uint16_t ch = ctx->mem->read_u16(ctx->r[5] + i * 2u);
            ctx->mem->write_u16(ctx->r[4] + i * 2u, ch);
            if (ch == 0) break;
        }
    }
    ctx->r[2] = ctx->r[4];
}
void paf_wcsncpy(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5] && ctx->r[6]) {
        bool ended = false;
        for (uint32_t i = 0; i < ctx->r[6]; ++i) {
            const uint16_t ch = ended ? 0 : ctx->mem->read_u16(ctx->r[5] + i * 2u);
            if (ch == 0) ended = true;
            ctx->mem->write_u16(ctx->r[4] + i * 2u, ch);
        }
    }
    ctx->r[2] = ctx->r[4];
}
void paf_wcscmp(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0; return; }
    for (uint32_t i = 0; i < 65536; ++i) {
        const uint16_t a = ctx->mem->read_u16(ctx->r[4] + i * 2u);
        const uint16_t b = ctx->mem->read_u16(ctx->r[5] + i * 2u);
        if (a != b) { ctx->r[2] = static_cast<uint32_t>(static_cast<int32_t>(a) - static_cast<int32_t>(b)); return; }
        if (a == 0) break;
    }
    ctx->r[2] = 0;
}
void paf_wcsncmp(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5] || !ctx->r[6]) { ctx->r[2] = 0; return; }
    for (uint32_t i = 0; i < ctx->r[6]; ++i) {
        const uint16_t a = ctx->mem->read_u16(ctx->r[4] + i * 2u);
        const uint16_t b = ctx->mem->read_u16(ctx->r[5] + i * 2u);
        if (a != b) { ctx->r[2] = static_cast<uint32_t>(static_cast<int32_t>(a) - static_cast<int32_t>(b)); return; }
        if (a == 0) break;
    }
    ctx->r[2] = 0;
}
void paf_wcschr(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    const uint16_t target = static_cast<uint16_t>(ctx->r[5] & 0xFFFFu);
    for (uint32_t i = 0; i < 65536; ++i) {
        const uint16_t ch = ctx->mem->read_u16(ctx->r[4] + i * 2u);
        if (ch == target) { ctx->r[2] = ctx->r[4] + i * 2u; return; }
        if (ch == 0) break;
    }
    ctx->r[2] = 0;
}

// Real FPU math ($f12 -> $f0, $f12/$f13 -> $f0)
void paf_sqrtf(CpuContext* ctx) { ctx->f[0] = std::sqrt(ctx->f[12]); }
void paf_floorf(CpuContext* ctx) { ctx->f[0] = std::floor(ctx->f[12]); }
void paf_sinf(CpuContext* ctx) { ctx->f[0] = std::sin(ctx->f[12]); }
void paf_cosf(CpuContext* ctx) { ctx->f[0] = std::cos(ctx->f[12]); }
void paf_acosf(CpuContext* ctx) { ctx->f[0] = std::acos(ctx->f[12]); }
void paf_atan2f(CpuContext* ctx) { ctx->f[0] = std::atan2(ctx->f[12], ctx->f[13]); }
void paf_fabsf(CpuContext* ctx) { ctx->f[0] = std::fabs(ctx->f[12]); }
void paf_srand(CpuContext* ctx) { g_paf_rng.seed(ctx->r[4]); ctx->r[2] = 0; }
void paf_rand(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_paf_rng() & 0x7FFFFFFFu); }

// Real UTF-8 / UTF-16 / UCS-4 conversion & validation (sceCcc inside scePaf)
uint32_t decode_utf8_at(const GuestMemory& mem, uint32_t& addr) {
    const uint8_t b0 = mem.read_u8(addr++);
    if (b0 < 0x80u) return b0;
    if ((b0 & 0xE0u) == 0xC0u) {
        const uint8_t b1 = mem.read_u8(addr++);
        return ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        const uint8_t b1 = mem.read_u8(addr++);
        const uint8_t b2 = mem.read_u8(addr++);
        return ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        const uint8_t b1 = mem.read_u8(addr++);
        const uint8_t b2 = mem.read_u8(addr++);
        const uint8_t b3 = mem.read_u8(addr++);
        return ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
    }
    return 0xFFFDu;
}

void ccc_strlen_utf8(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    uint32_t p = ctx->r[4];
    uint32_t count = 0;
    while (count < 65536 && ctx->mem->read_u8(p) != 0) {
        decode_utf8_at(*ctx->mem, p);
        ++count;
    }
    ctx->r[2] = count;
}

void ccc_strlen_utf16(CpuContext* ctx) { paf_wcslen(ctx); }

void ccc_is_valid_ucs4(CpuContext* ctx) {
    const uint32_t cp = ctx->r[4];
    const bool valid = (cp <= 0x10FFFFu) && !(cp >= 0xD800u && cp <= 0xDFFFu);
    ctx->r[2] = valid ? 1u : 0u;
}

void ccc_decode_utf8(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    uint32_t p = ctx->mem->read_u32(ctx->r[4]);
    const uint32_t cp = decode_utf8_at(*ctx->mem, p);
    ctx->mem->write_u32(ctx->r[4], p);
    ctx->r[2] = cp;
}

void ccc_decode_utf16(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    uint32_t p = ctx->mem->read_u32(ctx->r[4]);
    const uint16_t u0 = ctx->mem->read_u16(p);
    p += 2;
    uint32_t cp = u0;
    if (u0 >= 0xD800u && u0 <= 0xDBFFu) {
        const uint16_t u1 = ctx->mem->read_u16(p);
        if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
            p += 2;
            cp = 0x10000u + ((static_cast<uint32_t>(u0 - 0xD800u) << 10) | (u1 - 0xDC00u));
        }
    }
    ctx->mem->write_u32(ctx->r[4], p);
    ctx->r[2] = cp;
}

void ccc_encode_utf16(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    uint32_t dst = ctx->mem->read_u32(ctx->r[4]);
    const uint32_t cp = ctx->r[5];
    if (cp <= 0xFFFFu) {
        ctx->mem->write_u16(dst, static_cast<uint16_t>(cp));
        dst += 2;
    } else if (cp <= 0x10FFFFu) {
        const uint32_t v = cp - 0x10000u;
        ctx->mem->write_u16(dst + 0, static_cast<uint16_t>(0xD800u | (v >> 10)));
        ctx->mem->write_u16(dst + 2, static_cast<uint16_t>(0xDC00u | (v & 0x3FFu)));
        dst += 4;
    }
    ctx->mem->write_u32(ctx->r[4], dst);
    ctx->r[2] = cp;
}

void ccc_utf8_to_utf16(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[6]) { ctx->r[2] = 0; return; }
    const uint32_t dst = ctx->r[4];
    const uint32_t max_chars = ctx->r[5];
    uint32_t src = ctx->r[6];
    uint32_t written = 0;
    while (written < max_chars && ctx->mem->read_u8(src) != 0) {
        const uint32_t cp = decode_utf8_at(*ctx->mem, src);
        if (cp <= 0xFFFFu) {
            ctx->mem->write_u16(dst + written * 2u, static_cast<uint16_t>(cp));
            ++written;
        }
    }
    if (written < max_chars) ctx->mem->write_u16(dst + written * 2u, 0);
    ctx->r[2] = written;
}

void ccc_utf16_to_utf8(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[6]) { ctx->r[2] = 0; return; }
    const uint32_t dst = ctx->r[4];
    const uint32_t max_bytes = ctx->r[5];
    uint32_t src = ctx->r[6];
    uint32_t written = 0;
    while (written < max_bytes) {
        const uint16_t cp = ctx->mem->read_u16(src);
        src += 2;
        if (cp == 0) break;
        if (cp < 0x80u) {
            ctx->mem->write_u8(dst + written++, static_cast<uint8_t>(cp));
        } else if (cp < 0x800u && written + 2 <= max_bytes) {
            ctx->mem->write_u8(dst + written++, static_cast<uint8_t>(0xC0u | (cp >> 6)));
            ctx->mem->write_u8(dst + written++, static_cast<uint8_t>(0x80u | (cp & 0x3Fu)));
        } else if (written + 3 <= max_bytes) {
            ctx->mem->write_u8(dst + written++, static_cast<uint8_t>(0xE0u | (cp >> 12)));
            ctx->mem->write_u8(dst + written++, static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu)));
            ctx->mem->write_u8(dst + written++, static_cast<uint8_t>(0x80u | (cp & 0x3Fu)));
        } else {
            break;
        }
    }
    if (written < max_bytes) ctx->mem->write_u8(dst + written, 0);
    ctx->r[2] = written;
}

} // namespace

void register_sce_paf_stdlib(nid::NidRegistry& reg) {
    // Memory & Heap (13)
    reg.register_handler("scePaf", 0xAB7592FFu, "memcpy", &paf_memcpy, true);
    reg.register_handler("scePaf", 0x10F3BB61u, "memset", &paf_memset, true);
    reg.register_handler("scePaf", 0x81D0D1F7u, "memcmp", &paf_memcmp, true);
    reg.register_handler("scePaf", 0x481C9ADAu, "malloc", &paf_malloc, true);
    reg.register_handler("scePaf", 0xAD8AF84Fu, "free", &paf_free, true);
    reg.register_handler("scePaf", 0xF95EA3F1u, "sce_paf_private_memcpy", &paf_memcpy, true);
    reg.register_handler("scePaf", 0x6BA9C299u, "sce_paf_private_memmove", &paf_memmove, true);
    reg.register_handler("scePaf", 0x6829D7AFu, "sce_paf_private_memset", &paf_memset, true);
    reg.register_handler("scePaf", 0x3FBD9639u, "sce_paf_private_memcmp", &paf_memcmp, true);
    reg.register_handler("scePaf", 0x5FAC9869u, "sce_paf_private_malloc", &paf_malloc, true);
    reg.register_handler("scePaf", 0xCE699963u, "sce_paf_private_calloc", &paf_calloc, true);
    reg.register_handler("scePaf", 0x3586BE05u, "sce_paf_private_memalign", &paf_memalign, true);
    reg.register_handler("scePaf", 0x545FE2DAu, "sce_paf_private_free", &paf_free, true);

    // Strings (14)
    reg.register_handler("scePaf", 0xCA79D58Bu, "sce_paf_private_strlen", &paf_strlen, true);
    reg.register_handler("scePaf", 0x980228BAu, "sce_paf_private_strcpy", &paf_strcpy, true);
    reg.register_handler("scePaf", 0xFF2F98C6u, "sce_paf_private_strncpy", &paf_strncpy, true);
    reg.register_handler("scePaf", 0x26168DD3u, "sce_paf_private_strcat", &paf_strcat, true);
    reg.register_handler("scePaf", 0x626D68A1u, "sce_paf_private_strncat", &paf_strncat, true);
    reg.register_handler("scePaf", 0x66FE90D7u, "sce_paf_private_strcmp", &paf_strcmp, true);
    reg.register_handler("scePaf", 0xF0B4CAE7u, "sce_paf_private_strncmp", &paf_strncmp, true);
    reg.register_handler("scePaf", 0xED2B47FAu, "sce_paf_private_strcasecmp", &paf_strcasecmp, true);
    reg.register_handler("scePaf", 0x993E9FDCu, "sce_paf_private_strchr", &paf_strchr, true);
    reg.register_handler("scePaf", 0x77D981F5u, "sce_paf_private_strrchr", &paf_strrchr, true);
    reg.register_handler("scePaf", 0x3188E7DBu, "sce_paf_private_strstr", &paf_strstr, true);
    reg.register_handler("scePaf", 0x6C234A6Au, "sce_paf_private_atoi", &paf_atoi, true);
    reg.register_handler("scePaf", 0x37A98AE9u, "sce_paf_private_atol", &paf_atoi, true);
    reg.register_handler("scePaf", 0xFBA47E77u, "sce_paf_private_strtol", &paf_strtol, true);

    // Wide Strings (6)
    reg.register_handler("scePaf", 0xFD4C9F47u, "sce_paf_private_wcslen", &paf_wcslen, true);
    reg.register_handler("scePaf", 0x45D851D1u, "sce_paf_private_wcscpy", &paf_wcscpy, true);
    reg.register_handler("scePaf", 0xCB2198ABu, "sce_paf_private_wcsncpy", &paf_wcsncpy, true);
    reg.register_handler("scePaf", 0x2FDC80B3u, "sce_paf_private_wcscmp", &paf_wcscmp, true);
    reg.register_handler("scePaf", 0x54C0DD23u, "sce_paf_private_wcsncmp", &paf_wcsncmp, true);
    reg.register_handler("scePaf", 0x51AAAAF4u, "sce_paf_private_wcschr", &paf_wcschr, true);

    // Math & PRNG (14)
    reg.register_handler("scePaf", 0x09F5941Eu, "sqrtf", &paf_sqrtf, true);
    reg.register_handler("scePaf", 0x7EDCC45Eu, "floorf", &paf_floorf, true);
    reg.register_handler("scePaf", 0xE13B6DAEu, "sinf", &paf_sinf, true);
    reg.register_handler("scePaf", 0xEB6D20A5u, "cosf", &paf_cosf, true);
    reg.register_handler("scePaf", 0x820C80E6u, "acosf", &paf_acosf, true);
    reg.register_handler("scePaf", 0x7BED034Eu, "sce_paf_private_sqrtf", &paf_sqrtf, true);
    reg.register_handler("scePaf", 0xB3D58D25u, "sce_paf_private_floorf", &paf_floorf, true);
    reg.register_handler("scePaf", 0x296897BCu, "sce_paf_private_sinf", &paf_sinf, true);
    reg.register_handler("scePaf", 0xDEDF238Fu, "sce_paf_private_cosf", &paf_cosf, true);
    reg.register_handler("scePaf", 0x44AAF96Cu, "sce_paf_private_acosf", &paf_acosf, true);
    reg.register_handler("scePaf", 0x9D0192FDu, "sce_paf_private_atan2f", &paf_atan2f, true);
    reg.register_handler("scePaf", 0xFEAFC77Au, "sce_paf_private_fabsf", &paf_fabsf, true);
    reg.register_handler("scePaf", 0xA82E3C19u, "sce_paf_private_srand", &paf_srand, true);
    reg.register_handler("scePaf", 0x4370175Au, "sce_paf_private_rand", &paf_rand, true);

    // UTF-8 / UTF-16 / UCS-4 (8)
    reg.register_handler("scePaf", 0x00D1378Fu, "sceCccUTF8toUTF16", &ccc_utf8_to_utf16, true);
    reg.register_handler("scePaf", 0x41B724A5u, "sceCccUTF16toUTF8", &ccc_utf16_to_utf8, true);
    reg.register_handler("scePaf", 0x4BDEB2A8u, "sceCccStrlenUTF16", &ccc_strlen_utf16, true);
    reg.register_handler("scePaf", 0xB7D3C112u, "sceCccStrlenUTF8", &ccc_strlen_utf8, true);
    reg.register_handler("scePaf", 0xC6A8BEE2u, "sceCccDecodeUTF8", &ccc_decode_utf8, true);
    reg.register_handler("scePaf", 0xE0CF8091u, "sceCccDecodeUTF16", &ccc_decode_utf16, true);
    reg.register_handler("scePaf", 0x8406F469u, "sceCccEncodeUTF16", &ccc_encode_utf16, true);
    reg.register_handler("scePaf", 0xD2B18485u, "sceCccIsValidUCS4", &ccc_is_valid_ucs4, true);
}

} // namespace anypsp::prx
