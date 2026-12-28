#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <string>
#include <unordered_set>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// Clean-room REAL scePaf stdlib, heap, string, wide-string & math functions.
// Promoted from Yellow (sce_paf_wave_i.cpp) -> Green after real implementation.
// ---------------------------------------------------------------------------

std::mt19937 g_paf_rng(0x12345678u);

void copy_bytes(CpuContext* ctx, uint32_t dest, uint32_t src, uint32_t count) {
    if (!ctx->mem || !dest || !src || !count)
        return;
    auto* dst = ctx->mem->host_ptr(dest, count);
    std::memmove(dst, ctx->mem->host_ptr(src, count), count);
}
void paf_memcpy(CpuContext* ctx) {
    copy_bytes(ctx, ctx->r[4], ctx->r[5], ctx->r[6]);
    ctx->r[2] = ctx->r[4];
}
void paf_memmove(CpuContext* ctx) { paf_memcpy(ctx); }
void paf_bcopy(CpuContext* ctx) {
    copy_bytes(ctx, ctx->r[5], ctx->r[4], ctx->r[6]);
    ctx->r[2] = 0;
}
void paf_bzero(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5])
        std::memset(ctx->mem->host_ptr(ctx->r[4], ctx->r[5]), 0, ctx->r[5]);
    ctx->r[2] = 0;
}
void paf_memset(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[6])
        std::memset(ctx->mem->host_ptr(ctx->r[4], ctx->r[6]), ctx->r[5] & 255u, ctx->r[6]);
    ctx->r[2] = ctx->r[4];
}
void paf_memchr(CpuContext* ctx) {
    ctx->r[2] = 0;
    if (!ctx->mem || !ctx->r[4] || !ctx->r[6])
        return;
    const auto* start = ctx->mem->host_ptr(ctx->r[4], ctx->r[6]);
    auto* found = static_cast<const uint8_t*>(std::memchr(start, ctx->r[5] & 255u, ctx->r[6]));
    if (found)
        ctx->r[2] = ctx->r[4] + static_cast<uint32_t>(found - start);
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

// Use the existing PAF arena. First fit reuses holes and allows realloc to
// fail without losing the old buffer. Do the size arithmetic before narrowing.
uint32_t allocate(GuestMemory* mem, uint64_t size, uint32_t alignment = 16) {
    constexpr uint32_t begin = 0x09A00000u, end = 0x09E80000u;
    if (!mem || !size || size > end - begin || !alignment || (alignment & (alignment - 1)))
        return 0;
    const uint64_t mask = std::max(16u, alignment) - 1;
    uint64_t start = (begin + mask) & ~mask;
    auto& blocks = mem->paf_allocations();
    for (const auto& [addr, len] : blocks) {
        if (start + size <= addr)
            break;
        start = (addr + len + mask) & ~mask;
    }
    if (start + size > end)
        return 0;
    const auto ptr = static_cast<uint32_t>(start);
    blocks.emplace(ptr, static_cast<uint32_t>(size));
    return ptr;
}
void paf_malloc(CpuContext* ctx) {
    ctx->r[2] = allocate(ctx->mem, ctx->r[4]);
}
void paf_memalign(CpuContext* ctx) {
    ctx->r[2] = allocate(ctx->mem, ctx->r[5], ctx->r[4]);
}
void paf_calloc(CpuContext* ctx) {
    const uint64_t size = uint64_t{ctx->r[4]} * ctx->r[5];
    ctx->r[2] = allocate(ctx->mem, size);
    if (ctx->r[2])
        std::memset(ctx->mem->host_ptr(ctx->r[2], size), 0, size);
}
void paf_free(CpuContext* ctx) {
    if (ctx->mem)
        ctx->mem->paf_allocations().erase(ctx->r[4]);
    ctx->r[2] = 0;
}
void paf_realloc(CpuContext* ctx) {
    const auto ptr = ctx->r[4], size = ctx->r[5];
    ctx->r[2] = 0;
    if (!ctx->mem)
        return;
    if (!ptr) {
        ctx->r[2] = allocate(ctx->mem, size);
        return;
    }
    if (!size) {
        paf_free(ctx);
        return;
    }
    auto& blocks = ctx->mem->paf_allocations();
    auto it = blocks.find(ptr);
    if (it == blocks.end())
        return;
    const auto next = std::next(it);
    const auto limit = next == blocks.end() ? 0x09E80000u : next->first;
    if (size <= limit - ptr) {
        it->second = size;
        ctx->r[2] = ptr;
        return;
    }
    const auto replacement = allocate(ctx->mem, size);
    if (!replacement)
        return;
    copy_bytes(ctx, replacement, ptr, it->second);
    blocks.erase(it);
    ctx->r[2] = replacement;
}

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

// PSP long is 32 bits, including on hosts where long is wider.
void parse_signed(CpuContext* ctx, uint32_t base, uint32_t end_ptr) {
    ctx->r[2] = 0;
    if (!ctx->mem || !ctx->r[4] || base == 1 || base > 36)
        return;
    const auto text = ctx->mem->read_cstr(ctx->r[4], 65536);
    char* end = nullptr;
    const auto value = std::strtoll(text.c_str(), &end, static_cast<int>(base));
    if (end_ptr)
        ctx->mem->write_u32(end_ptr, ctx->r[4] + static_cast<uint32_t>(end - text.c_str()));
    ctx->r[2] = static_cast<uint32_t>(std::clamp<long long>(value, INT32_MIN, INT32_MAX));
}
void paf_atoi(CpuContext* ctx) {
    parse_signed(ctx, 10, 0);
}
void paf_strtol(CpuContext* ctx) {
    parse_signed(ctx, ctx->r[6], ctx->r[5]);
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
uint32_t lower_ascii(uint32_t c) {
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}
void paf_tolower(CpuContext* ctx) {
    ctx->r[2] = lower_ascii(ctx->r[4]);
}
void paf_toupper(CpuContext* ctx) {
    const auto c = ctx->r[4];
    ctx->r[2] = c >= 'a' && c <= 'z' ? c - 32 : c;
}
void paf_abs(CpuContext* ctx) {
    const auto x = ctx->r[4];
    ctx->r[2] = (x >> 31) ? 0u - x : x;
}
void compare_folded(CpuContext* ctx, uint32_t count, bool wide) {
    ctx->r[2] = 0;
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5])
        return;
    for (uint32_t i = 0; i < count; ++i) {
        auto read = [&](uint32_t p) {
            return lower_ascii(wide ? ctx->mem->read_u16(p + i * 2) : ctx->mem->read_u8(p + i));
        };
        const auto a = read(ctx->r[4]), b = read(ctx->r[5]);
        if (!a || a != b) {
            ctx->r[2] = a - b;
            return;
        }
    }
}
void paf_strncasecmp(CpuContext* ctx) {
    compare_folded(ctx, ctx->r[6], false);
}
void paf_wcscasecmp(CpuContext* ctx) {
    compare_folded(ctx, 65536, true);
}
void find_any(CpuContext* ctx, bool wide) {
    ctx->r[2] = 0;
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5])
        return;
    const auto step = wide ? 2u : 1u;
    auto read = [&](uint32_t p) -> uint16_t {
        return wide ? ctx->mem->read_u16(p) : ctx->mem->read_u8(p);
    };
    std::unordered_set<uint16_t> accept;
    for (uint32_t i = 0; i < 65536; ++i) {
        auto c = read(ctx->r[5] + step * i);
        if (!c)
            break;
        accept.insert(c);
    }
    for (uint32_t i = 0; i < 65536; ++i) {
        auto pos = ctx->r[4] + step * i;
        auto c = read(pos);
        if (!c)
            break;
        if (accept.contains(c)) {
            ctx->r[2] = pos;
            break;
        }
    }
}
void paf_strpbrk(CpuContext* ctx) {
    find_any(ctx, false);
}
void paf_wcspbrk(CpuContext* ctx) {
    find_any(ctx, true);
}
void paf_wcsrchr(CpuContext* ctx) {
    ctx->r[2] = 0;
    if (!ctx->mem || !ctx->r[4])
        return;
    for (uint32_t i = 0; i < 65536; ++i) {
        auto addr = ctx->r[4] + 2 * i;
        auto c = ctx->mem->read_u16(addr);
        if (c == static_cast<uint16_t>(ctx->r[5]))
            ctx->r[2] = addr;
        if (!c)
            break;
    }
}
void paf_strtok_r(CpuContext* ctx) {
    ctx->r[2] = 0;
    if (!ctx->mem || !ctx->r[5] || !ctx->r[6])
        return;
    auto& mem = *ctx->mem;
    const auto save = ctx->r[6];
    auto ptr = ctx->r[4] ? ctx->r[4] : mem.read_u32(save);
    if (!ptr)
        return;
    const auto delimiters = mem.read_cstr(ctx->r[5], 65536);
    const auto text = mem.read_cstr(ptr, 65536);
    if (text.size() == 65536)
        return;
    const auto first = text.find_first_not_of(delimiters);
    const auto end = text.find_first_of(delimiters, first);
    const auto offset = static_cast<uint32_t>(end == std::string::npos ? text.size() : end);
    mem.write_u32(save, ptr + offset + static_cast<uint32_t>(end != std::string::npos));
    if (end != std::string::npos)
        mem.write_u8(ptr + offset, 0);
    if (first != std::string::npos)
        ctx->r[2] = ptr + static_cast<uint32_t>(first);
}
void paf_strtoul(CpuContext* ctx) {
    ctx->r[2] = 0;
    const auto radix = ctx->r[6];
    if (!ctx->mem || !ctx->r[4] || radix == 1 || radix > 36)
        return;
    const auto text = ctx->mem->read_cstr(ctx->r[4], 65536);
    const auto first = text.find_first_not_of(" \t\n\v\f\r");
    const bool neg = first != std::string::npos && text[first] == '-';
    auto start = first == std::string::npos ? text.size() : first;
    if (start < text.size() && (neg || text[start] == '+'))
        ++start;
    char* end = nullptr;
    const auto* digits = text.c_str() + start;
    uint64_t value = 0;
    if (std::isalnum(static_cast<unsigned char>(*digits)))
        value = std::strtoull(digits, &end, static_cast<int>(radix));
    const auto consumed = end && end != digits ? static_cast<uint32_t>(end - text.c_str()) : 0u;
    if (ctx->r[5])
        ctx->mem->write_u32(ctx->r[5], ctx->r[4] + consumed);
    const auto low = static_cast<uint32_t>(value);
    ctx->r[2] = value > UINT32_MAX ? UINT32_MAX : (neg ? 0u - low : low);
}
void paf_ceilf(CpuContext* ctx) {
    ctx->f[0] = std::ceil(ctx->f[12]);
}
void paf_logf(CpuContext* ctx) {
    ctx->f[0] = std::log(ctx->f[12]);
}
void paf_powf(CpuContext* ctx) {
    ctx->f[0] = std::pow(ctx->f[12], ctx->f[14]);
}
void paf_tanf(CpuContext* ctx) {
    ctx->f[0] = std::tan(ctx->f[12]);
}

void paf_sqrtf(CpuContext* ctx) { ctx->f[0] = std::sqrt(ctx->f[12]); }
void paf_floorf(CpuContext* ctx) { ctx->f[0] = std::floor(ctx->f[12]); }
void paf_sinf(CpuContext* ctx) { ctx->f[0] = std::sin(ctx->f[12]); }
void paf_cosf(CpuContext* ctx) { ctx->f[0] = std::cos(ctx->f[12]); }
void paf_acosf(CpuContext* ctx) { ctx->f[0] = std::acos(ctx->f[12]); }
void paf_atan2f(CpuContext* ctx) {
    ctx->f[0] = std::atan2(ctx->f[12], ctx->f[14]);
}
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

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceNet_lib", "sceNetAtoi", &paf_atoi, {0x1FB2FDDDu});
    reg.register_variants("sceNet_lib", "sceNetBcmp", &paf_memcmp, {0x4BF83CF4u});
    reg.register_variants("sceNet_lib", "sceNetBcopy", &paf_bcopy, {0x2F305274u});
    reg.register_variants("sceNet_lib", "sceNetBzero", &paf_bzero, {0x8B615F52u});
    reg.register_variants("sceNet_lib", "sceNetMemchr", &paf_memchr, {0x8E798A2Fu});
    reg.register_variants("sceNet_lib", "sceNetMemcpy", &paf_memcpy, {0xEF097716u});
    reg.register_variants("sceNet_lib", "sceNetMemset", &paf_memset, {0x57CC57DAu});
    reg.register_variants("sceNet_lib", "sceNetStrcat", &paf_strcat, {0x5705F6F9u});
    reg.register_variants("sceNet_lib", "sceNetStrncasecmp", &paf_strncasecmp, {0xB9085A96u});
    reg.register_variants("sceNet_lib", "sceNetStrrchr", &paf_strrchr, {0xF48963C6u});
    reg.register_variants("sceNet_lib", "sceNetTolower", &paf_tolower, {0x96EF9DA1u});
    reg.register_variants("sceNet_lib", "sceNetToupper", &paf_toupper, {0xC13C9307u});
    reg.register_variants("scePaf", "acosf", &paf_acosf,
                          {0x155D4AF0u, 0x4F7378F7u, 0x50EEBECEu, 0x68F22923u, 0xABFD75B5u,
                           0xAF506E9Bu, 0xEA29BDC2u, 0xF774554Fu, 0xFAB7FFBBu, 0xFD3AE486u});
    reg.register_variants("scePaf", "cosf", &paf_cosf,
                          {0x15D21449u, 0x290D512Au, 0x648EC521u, 0x756A284Bu, 0x96D817C7u,
                           0x9809EF1Du, 0xCC7E98E0u, 0xE082D74Bu, 0xE831EDD7u, 0xFD96C3A1u});
    reg.register_variants("scePaf", "floorf", &paf_floorf,
                          {0x14B3C82Bu, 0x19680DA1u, 0x481F6E97u, 0x63B27F75u, 0x6D7DFEEDu,
                           0x78DBC5CDu, 0xB2594783u, 0xB9562A37u, 0xC44E2636u, 0xF5CCD7ECu});
    reg.register_variants("scePaf", "free", &paf_free,
                          {0x18E7C842u, 0x20EF9FA7u, 0x3774B070u, 0x5B1EBDA6u, 0x60355B42u,
                           0x71B92320u, 0x7E43EC4Cu, 0x8DE27F58u, 0x9D566EACu, 0xCFD46BB6u});
    reg.register_variants("scePaf", "malloc", &paf_malloc,
                          {0x0FCDFA1Eu, 0x11250E4Eu, 0x1BEF86D2u, 0x2DF35EACu, 0x414C12ECu,
                           0x41AB0FB4u, 0x5A76E0E7u, 0x798E000Au, 0x8758FB4Au, 0x9B900798u});
    reg.register_variants("scePaf", "memcmp", &paf_memcmp,
                          {0x0052C52Cu, 0x2A2BF7D3u, 0x616E19BAu, 0x79112496u, 0x8414353Cu,
                           0x9CD6C5F4u, 0xB35CBCD3u, 0xBADAE4DDu, 0xEDE241EBu, 0xF6619F42u});
    reg.register_variants("scePaf", "memcpy", &paf_memcpy,
                          {0x13906079u, 0x1BA426DEu, 0x2F7BBB5Bu, 0x7CB81A51u, 0x9CD7BCD1u,
                           0xB4652CFEu, 0xD937A2F9u, 0xDCE3B13Eu, 0xDDF24DECu, 0xF7A832C8u});
    reg.register_variants("scePaf", "memset", &paf_memset,
                          {0x3762CCEEu, 0x5870455Cu, 0x69DFF840u, 0x6F7856C4u, 0x7D4045E1u,
                           0xBF48C1FCu, 0xC3B81133u, 0xD9E2D6E1u, 0xEEF6EFD1u, 0xF2C113B2u});
    reg.register_variants("scePaf", "sce_paf_private_abs", &paf_abs,
                          {0x1898BDB8u, 0x1DACEC77u, 0x20D545D4u, 0x5045F750u, 0x5AC156EEu,
                           0x691A3446u, 0x8E9F6C59u, 0xB4E3A16Cu, 0xB6B02057u, 0xCD743AF2u,
                           0xF6C1E0E8u});
    reg.register_variants("scePaf", "sce_paf_private_acosf", &paf_acosf,
                          {0x0FB388A0u, 0x1C8632F5u, 0x318EEE19u, 0x32454A76u, 0x868D320Fu,
                           0xB2F06F1Au, 0xB915C8CDu, 0xD6919C49u, 0xE54E57D3u, 0xFF70BCB1u});
    reg.register_variants("scePaf", "sce_paf_private_atan2f", &paf_atan2f,
                          {0x0EC9FE9Du, 0x35CF218Cu, 0x57B1C941u, 0x5912CC3Cu, 0x73E46406u,
                           0x86F2F0FEu, 0x9FB3C22Bu, 0xAD2F7E0Du, 0xB43BD048u, 0xF1075807u});
    reg.register_variants("scePaf", "sce_paf_private_atoi", &paf_atoi,
                          {0x08951F11u, 0x17FE2864u, 0x2300A4B5u, 0x51A3EACAu, 0x5CF54829u,
                           0x68DC00D6u, 0x711CD018u, 0x746499C1u, 0xD71D5DBFu, 0xEC7D3E57u});
    reg.register_variants("scePaf", "sce_paf_private_atol", &paf_atoi,
                          {0x1CB7433Cu, 0x1F445607u, 0x3A4B23C6u, 0x7FB10989u, 0xB5557BBEu,
                           0xC46CBAA6u, 0xCF98CDF9u, 0xD1465051u, 0xE23E1BB4u, 0xE9B254DAu});
    reg.register_variants("scePaf", "sce_paf_private_bcopy", &paf_bcopy,
                          {0x19B84403u, 0x1D1E4682u, 0x2F5D8F7Eu, 0x310E99B0u, 0x39A1B5A6u,
                           0x3C694138u, 0x61F60E59u, 0x77EB25F5u, 0x8B0212ECu, 0xD9BB1F66u,
                           0xDBD229F2u});
    reg.register_variants("scePaf", "sce_paf_private_bzero", &paf_bzero,
                          {0x24B9F525u, 0x313D3025u, 0x3B6922E8u, 0x51A9BA4Cu, 0x54EC9F00u,
                           0x66FE099Bu, 0x763E82C9u, 0x784EF626u, 0x99A5CD38u, 0xA2F7C774u,
                           0xB2DB31CBu});
    reg.register_variants("scePaf", "sce_paf_private_calloc", &paf_calloc,
                          {0x086626FFu, 0x2DA67DA9u, 0x533A9FB5u, 0x6562A187u, 0x6955C8C6u,
                           0x8A7723BEu, 0x9006193Bu, 0xA6FA979Bu, 0xEF86FF2Du, 0xEFD989F8u});
    reg.register_variants("scePaf", "sce_paf_private_ceilf", &paf_ceilf,
                          {0x110673DBu, 0x1E9426A4u, 0x2FF99B8Du, 0x302F609Du, 0x4A9E6946u,
                           0x608681F1u, 0x9426FE8Cu, 0xCD6C6808u, 0xCE502357u, 0xD21C9481u,
                           0xF9764170u});
    reg.register_variants("scePaf", "sce_paf_private_cosf", &paf_cosf,
                          {0x35602732u, 0x66ED038Cu, 0x748B7851u, 0x773980A4u, 0x78E94BCCu,
                           0x8FFB13F3u, 0xB71CB7F4u, 0xD12DC85Fu, 0xD5581F64u, 0xEF24868Bu});
    reg.register_variants("scePaf", "sce_paf_private_fabsf", &paf_fabsf,
                          {0x14CA3815u, 0x2306C6BEu, 0x4320FA77u, 0x5C91DF36u, 0x6711346Bu,
                           0x7CB36CF2u, 0x7D649084u, 0xCA079315u, 0xCC775AC2u, 0xE44C1667u});
    reg.register_variants("scePaf", "sce_paf_private_floorf", &paf_floorf,
                          {0x085B28F1u, 0x1FDF05AFu, 0x3089F633u, 0x7E5CD8F6u, 0xA18C7D66u,
                           0xAF0CF33Cu, 0xB613E402u, 0xD51C1B20u, 0xDBD9AEE8u, 0xF0FA434Du});
    reg.register_variants("scePaf", "sce_paf_private_free", &paf_free,
                          {0x1F538758u, 0x22FB4177u, 0x3E3C2A95u, 0x412B2F09u, 0x4729E549u,
                           0xC2369BD5u, 0xC9B72C40u, 0xDB566D4Au, 0xECC91CD2u, 0xFB6B0B9Cu});
    reg.register_variants("scePaf", "sce_paf_private_logf", &paf_logf,
                          {0x11EF5210u, 0x22BB2DA5u, 0x3865770Au, 0x714177FCu, 0x90B1FA1Eu,
                           0x93A83B23u, 0xB6E017A4u, 0xD8BDDE8Eu, 0xE69238D0u, 0xF60156AFu,
                           0xF830B13Du});
    reg.register_variants("scePaf", "sce_paf_private_malloc", &paf_malloc,
                          {0x2CA45EF0u, 0x3AC3E06Au, 0x64460608u, 0x6CEA048Cu, 0x83588D6Bu,
                           0xB9DDDCC8u, 0xCF4241BDu, 0xD4ED5A91u, 0xE635C15Cu, 0xEFCAF6CBu});
    reg.register_variants("scePaf", "sce_paf_private_memalign", &paf_memalign,
                          {0x0C2CD696u, 0x1EDF7D7Fu, 0x31AC0624u, 0x36878B57u, 0x3BD07F93u,
                           0x4E31BC99u, 0x5559F364u, 0x7EED9087u, 0x89F5B46Fu, 0xF477B340u});
    reg.register_variants("scePaf", "sce_paf_private_memchr", &paf_memchr,
                          {0x293AC43Bu, 0x342529EFu, 0x71B4AC50u, 0x79EAED6Cu, 0x87D8F003u,
                           0xA24CCC90u, 0xA5BF393Eu, 0xA657637Fu, 0xB91C1743u, 0xE44E4370u,
                           0xF800E0F8u});
    reg.register_variants("scePaf", "sce_paf_private_memcmp", &paf_memcmp,
                          {0x16789955u, 0x1F5CABC0u, 0x386710E1u, 0x454E65B1u, 0x806A822Fu,
                           0x861C4627u, 0x9C0245AFu, 0xB05D9677u, 0xB6ADE52Du, 0xEE1AC425u});
    reg.register_variants("scePaf", "sce_paf_private_memcpy", &paf_memcpy,
                          {0x28C48BBFu, 0x3308156Fu, 0x3447707Bu, 0x673CF877u, 0x76599DD5u,
                           0x9A418CCCu, 0xA54F893Cu, 0xA59A86BBu, 0xC3A28E77u, 0xE97859F6u});
    reg.register_variants("scePaf", "sce_paf_private_memmove", &paf_memmove,
                          {0x03A407E5u, 0x1551D4B5u, 0x23C8DAB5u, 0x5C227ABAu, 0x6BD7452Cu,
                           0xB39D7A1Eu, 0xC93BC1FBu, 0xE281261Eu, 0xEB8B7B97u, 0xF7C46E37u});
    reg.register_variants("scePaf", "sce_paf_private_memset", &paf_memset,
                          {0x2ACFF23Cu, 0x381CCDEAu, 0x43B6A88Au, 0x6439FDBCu, 0x66E0B008u,
                           0x6F64AB9Bu, 0x9479C11Bu, 0x98B0B575u, 0x9E2991B9u, 0xBB89C9EAu});
    reg.register_variants("scePaf", "sce_paf_private_powf", &paf_powf,
                          {0x19624778u, 0x1AA24C54u, 0x2A6FD960u, 0x35DA18EDu, 0x45B285D5u,
                           0xA6175FB7u, 0xC5E5A241u, 0xC8A758BBu, 0xE66962C1u, 0xF1B52E86u,
                           0xFBD2A60Bu});
    reg.register_variants("scePaf", "sce_paf_private_rand", &paf_rand,
                          {0x49350D1Au, 0x571F5AEDu, 0x5C6EA8A9u, 0x616F6A0Eu, 0x77D61B23u,
                           0x830CBC37u, 0xB2C6E154u, 0xC9F53C2Fu, 0xCFC724F0u, 0xD5DF76AFu});
    reg.register_variants("scePaf", "sce_paf_private_realloc", &paf_realloc,
                          {0x0F5CCA5Fu, 0x2ABD9E24u, 0x50D30E24u, 0x57DE41FDu, 0x5FCE3022u,
                           0x64A09E46u, 0x83A85EADu, 0x8FC65EB0u, 0xA89A24C1u, 0xB7C2AB62u,
                           0xFA7D64E5u});
    reg.register_variants("scePaf", "sce_paf_private_sinf", &paf_sinf,
                          {0x0AEA716Cu, 0x1027BDC4u, 0x2FCB4B86u, 0x360FADB2u, 0x65A9DDE1u,
                           0x744387EAu, 0x7B4EED64u, 0x9312A6B9u, 0xC3886DDEu, 0xED1F9CB9u});
    reg.register_variants("scePaf", "sce_paf_private_sqrtf", &paf_sqrtf,
                          {0x0FA140D2u, 0x5F086393u, 0x7EF2EA7Du, 0x9C3B8724u, 0xA9732653u,
                           0xBEF0C05Cu, 0xC638D4D4u, 0xCA4547A4u, 0xCC5B6D2Eu, 0xCF98DF83u});
    reg.register_variants("scePaf", "sce_paf_private_srand", &paf_srand,
                          {0x022DFF88u, 0x1826651Au, 0x254D318Eu, 0x26A904ADu, 0x30AF7A24u,
                           0x30DA2473u, 0x6639F869u, 0x89350C40u, 0x9FA7B2B8u, 0xD095DD26u});
    reg.register_variants("scePaf", "sce_paf_private_strcasecmp", &paf_strcasecmp,
                          {0x02D400F8u, 0x21EE8663u, 0x2E0AB700u, 0x34ABE103u, 0x4330D8D6u,
                           0x54A7ACF8u, 0xA1887D97u, 0xB612F2A6u, 0xE4CA72FEu, 0xF2F018CDu});
    reg.register_variants("scePaf", "sce_paf_private_strcat", &paf_strcat,
                          {0x066E04FBu, 0x138ABFA6u, 0x2E6E65FAu, 0x4565C9E4u, 0x4E3DF436u,
                           0x53C372FFu, 0x61BB9985u, 0x7667CC23u, 0x877A267Bu, 0x98BA1D0Bu});
    reg.register_variants("scePaf", "sce_paf_private_strchr", &paf_strchr,
                          {0x09B67F87u, 0x15005203u, 0x15BF8E66u, 0x3029535Cu, 0x363D5877u,
                           0xB98624B4u, 0xC3B2D310u, 0xD5066C75u, 0xF0664BCBu, 0xFD6C776Fu});
    reg.register_variants("scePaf", "sce_paf_private_strcmp", &paf_strcmp,
                          {0x1B952318u, 0x4900119Bu, 0x4B17254Du, 0x4CF09BA2u, 0x51618363u,
                           0x950476E1u, 0xAB754FE7u, 0xC81EA5CBu, 0xD5F000BCu, 0xE3D530AEu});
    reg.register_variants("scePaf", "sce_paf_private_strcpy", &paf_strcpy,
                          {0x1C43B48Cu, 0x726DFBA9u, 0x8F95CC01u, 0x916D3160u, 0x98DE3BA6u,
                           0xAD366728u, 0xBD5018AAu, 0xE571AF6Du, 0xE5A74996u, 0xFCBF9AD6u});
    reg.register_variants("scePaf", "sce_paf_private_strlen", &paf_strlen,
                          {0x13523CFCu, 0x2593B308u, 0x49A72E5Du, 0x58189108u, 0x9375C183u,
                           0x967A56EFu, 0xA86359EDu, 0xC1B0AA0Du, 0xCA3515A2u, 0xD7DCB972u});
    reg.register_variants("scePaf", "sce_paf_private_strncasecmp", &paf_strncasecmp,
                          {0x170E91BEu, 0x20787BCDu, 0x2B810B5Du, 0x34A01F4Bu, 0x394655C6u,
                           0x40685A9Du, 0x72CF3B52u, 0x77A8DED9u, 0xC2AEB381u, 0xDEB2D1C9u,
                           0xF9083964u});
    reg.register_variants("scePaf", "sce_paf_private_strncat", &paf_strncat,
                          {0x209E5F58u, 0x4864BB62u, 0x530A404Bu, 0x5A77B573u, 0x8166CA82u,
                           0x8A9E84EFu, 0xB7C301C1u, 0xC1A54534u, 0xF12B0D04u, 0xFD5FF027u});
    reg.register_variants("scePaf", "sce_paf_private_strncmp", &paf_strncmp,
                          {0x2302A101u, 0x4131266Bu, 0x6894083Du, 0x7B395B45u, 0x8959D75Cu,
                           0x9DF5623Cu, 0xB1975FE1u, 0xE00E38F8u, 0xE0B32AE8u, 0xF3810B20u});
    reg.register_variants("scePaf", "sce_paf_private_strncpy", &paf_strncpy,
                          {0x466D350Eu, 0x4F487FBCu, 0x706ABBFFu, 0x7620CFFDu, 0x83A6F9A8u,
                           0xACB55E4Cu, 0xC6883C73u, 0xD38E62C6u, 0xE61235DBu, 0xFE9E046Fu});
    reg.register_variants("scePaf", "sce_paf_private_strpbrk", &paf_strpbrk,
                          {0x1E088F41u, 0x2C433251u, 0x41B9631Du, 0x4853DF6Eu, 0x4CE9C8D7u,
                           0x5869A674u, 0x62D5ACE0u, 0x96542976u, 0xA75FB34Cu, 0xEDFA12F3u,
                           0xF381BA57u});
    reg.register_variants("scePaf", "sce_paf_private_strrchr", &paf_strrchr,
                          {0x064798CEu, 0x22420CC7u, 0x38157D9Du, 0x3C8A66C7u, 0x3F888FBAu,
                           0x42D04DD2u, 0x811F0310u, 0xCFC81D9Fu, 0xEDF1F329u, 0xF5863436u});
    reg.register_variants("scePaf", "sce_paf_private_strstr", &paf_strstr,
                          {0x1FC6FD06u, 0x230FE7A7u, 0x381E6706u, 0x4376CC55u, 0x59D555EBu,
                           0xA0172807u, 0xA51DA7F4u, 0xC0B95250u, 0xF9A0295Au, 0xFBE84DC1u});
    reg.register_variants("scePaf", "sce_paf_private_strtok_r", &paf_strtok_r,
                          {0x33672EF7u, 0x38D7AF98u, 0x4E2F8597u, 0x5A049E26u, 0x754EDD96u,
                           0x7E600551u, 0x905E217Fu, 0xA34473F7u, 0xA4E00AA8u, 0xA96314EDu,
                           0xDC38941Bu});
    reg.register_variants("scePaf", "sce_paf_private_strtol", &paf_strtol,
                          {0x16C3848Du, 0x35D77893u, 0x3C4BC2CDu, 0x5D2A7FC4u, 0x79CF7608u,
                           0xA28F40F2u, 0xA95BFCEEu, 0xAE23B8ECu, 0xD3F1DEBDu, 0xDFF7B9FFu});
    reg.register_variants("scePaf", "sce_paf_private_strtoul", &paf_strtoul,
                          {0x0C962B6Eu, 0x2394D451u, 0x249510F0u, 0x2D64163Au, 0x4AF11D41u,
                           0x5612DE15u, 0x9FB61E5Au, 0xA4B8A4E3u, 0xC45C51C7u, 0xD93248C0u,
                           0xE60F4DACu});
    reg.register_variants("scePaf", "sce_paf_private_tanf", &paf_tanf,
                          {0x2F9400D1u, 0x415BA420u, 0x44A0BCE4u, 0x4C92E9E3u, 0x6DBDF1A2u,
                           0x6EFCA80Eu, 0x9C41EAA3u, 0xD6FFE102u, 0xDA32A1ADu, 0xE34BD829u,
                           0xE4B1EA4Fu});
    reg.register_variants("scePaf", "sce_paf_private_tolower", &paf_tolower,
                          {0x1CC7F20Bu, 0x43911C95u, 0x4B1A374Cu, 0x7706F82Bu, 0x7BAC1B18u,
                           0x7EABEDCBu, 0xB84CF0B6u, 0xBFF1B030u, 0xC40E8247u, 0xE57487E5u,
                           0xF9EA5AF4u});
    reg.register_variants("scePaf", "sce_paf_private_toupper", &paf_toupper,
                          {0x1D5D9A68u, 0x206D8304u, 0x32AA333Eu, 0x3FD4737Cu, 0x5C698654u,
                           0x690BF64Eu, 0x77ABDC80u, 0x77C0ACB7u, 0x8D29807Eu, 0xE41E36CAu,
                           0xF55D668Cu});
    reg.register_variants("scePaf", "sce_paf_private_wcscasecmp", &paf_wcscasecmp,
                          {0x13B4FB71u, 0x2B8F751Du, 0x5289504Eu, 0x5A4AD34Eu, 0x672AD179u,
                           0x76CCCDDEu, 0x995FE552u, 0xBDE8DBE0u, 0xCB4C96CEu, 0xCFE886ADu,
                           0xFCFAA39Fu});
    reg.register_variants("scePaf", "sce_paf_private_wcschr", &paf_wcschr,
                          {0x1183E654u, 0x260C9425u, 0x2A169DA5u, 0x3BC27D6Cu, 0x4C81A4EBu,
                           0x5831C162u, 0x73F0D607u, 0xC19C95A1u, 0xE2E0836Du, 0xEF98F3D2u});
    reg.register_variants("scePaf", "sce_paf_private_wcscmp", &paf_wcscmp,
                          {0x2BFC3E48u, 0x4DA06280u, 0x4DD54DC4u, 0x617BE327u, 0xA93C7CF4u,
                           0xB7279089u, 0xC5BCB560u, 0xCCC1E8F7u, 0xD3F52950u, 0xEDE527E7u});
    reg.register_variants("scePaf", "sce_paf_private_wcscpy", &paf_wcscpy,
                          {0x2BE8DDBBu, 0x3C19FB6Au, 0x4DCF9203u, 0x5CAA9A5Cu, 0x7225EED6u,
                           0x864ACC2Du, 0xB06A8040u, 0xC48201F4u, 0xE9411837u, 0xEC805E95u});
    reg.register_variants("scePaf", "sce_paf_private_wcslen", &paf_wcslen,
                          {0x03A0E8C2u, 0x39E0877Au, 0x5E4447F6u, 0x7CD25DD5u, 0x937DE11Cu,
                           0xAF067FA2u, 0xB88EFEC4u, 0xCC70539Bu, 0xDA3EC12Du, 0xDE69A6CDu});
    reg.register_variants("scePaf", "sce_paf_private_wcsncmp", &paf_wcsncmp,
                          {0x24ACDE0Au, 0x3746085Cu, 0x420FB7ECu, 0x6D1B63ABu, 0x85D1CB6Bu,
                           0x94C12576u, 0x95692855u, 0xB70C91FDu, 0xE8CCC611u, 0xFAA5AF83u});
    reg.register_variants("scePaf", "sce_paf_private_wcsncpy", &paf_wcsncpy,
                          {0x12577BEBu, 0x22C203A8u, 0x3B450CF1u, 0x456E3E82u, 0x73A7EE2Eu,
                           0xA1DD7F31u, 0xAECE5038u, 0xCB291EE4u, 0xDC2DA267u, 0xFE83260Du});
    reg.register_variants("scePaf", "sce_paf_private_wcspbrk", &paf_wcspbrk,
                          {0x1103CCB0u, 0x39682834u, 0x3EF55DEDu, 0x42FB8B94u, 0x8A2281E0u,
                           0x8BED0209u, 0xA8CEF0CEu, 0xC4A4E1E5u, 0xE7AE30C0u, 0xED9F28D9u,
                           0xF65BF85Bu});
    reg.register_variants("scePaf", "sce_paf_private_wcsrchr", &paf_wcsrchr,
                          {0x12A9A976u, 0x31FBB252u, 0x38BC806Cu, 0x48BEC2AAu, 0x5E7CB887u,
                           0x6B590880u, 0x7CAD6CA2u, 0x7E97463Eu, 0xC8C5BFD8u, 0xD121F409u,
                           0xED3CAB64u});
    reg.register_variants("scePaf", "sinf", &paf_sinf,
                          {0x0054E918u, 0x11221CCEu, 0x137E50CDu, 0x28657777u, 0x385C9373u,
                           0x740F47D7u, 0x9276438Fu, 0xAB95E5D0u, 0xABD6BE61u, 0xF07E9C7Fu});
    reg.register_variants("scePaf", "sqrtf", &paf_sqrtf,
                          {0x2311F151u, 0x3DE09F06u, 0x5003A175u, 0x50E8FBF4u, 0x55CB4639u,
                           0x678FB6EAu, 0x90D2CEF5u, 0xA5DE7A89u, 0xBBF8B2F3u, 0xCF2C6E32u});

    // C++ allocation operators and the plain names of the same functions
    reg.register_handler("scePaf", 0x48BB05D5u, "_Znwj", &paf_malloc);
    reg.register_handler("scePaf", 0x10E9CF5Bu, "_Znaj", &paf_malloc);
    reg.register_handler("scePaf", 0x079CACECu, "_ZdlPv", &paf_free);
    reg.register_handler("scePaf", 0x19E81926u, "_ZdaPv", &paf_free);
    reg.register_handler("scePaf", 0x4788A7E2u, "rand", &paf_rand);
}

} // namespace anypsp::prx
