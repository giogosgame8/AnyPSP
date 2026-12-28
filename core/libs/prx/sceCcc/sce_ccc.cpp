// sceCcc: conversion between UTF-8, UTF-16 and Shift-JIS.
//
// The Unicode <-> JIS mapping is not built in: the program loads two tables of
// 65536 16-bit entries and passes them to sceCccSetTable. Buffer sizes are in
// bytes, and converters return the number of characters they wrote.
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <utility>

namespace anypsp::prx {
namespace {

constexpr uint32_t kInvalid = 0xFFFFFFFFu;

uint32_t g_jis_to_ucs = 0, g_ucs_to_jis = 0;
uint32_t g_error_utf8 = 0, g_error_utf16 = 0, g_error_sjis = 0;

bool surrogate(uint32_t c) { return (c & 0xFFFFF800u) == 0xD800u; }

// Each codec reads one character and advances `at`, or writes one and returns
// its size. A malformed character reads as kInvalid.
struct Utf8 {
    static uint32_t read(const GuestMemory& mem, uint32_t& at) {
        const uint32_t lead = mem.read_u8(at++);
        if (lead < 0x80u) return lead;
        const uint32_t extra = lead >= 0xF0u && lead < 0xF8u ? 3u : lead >= 0xE0u && lead < 0xF0u ? 2u
                             : lead >= 0xC0u && lead < 0xE0u ? 1u : 0u;
        if (!extra) return kInvalid;
        uint32_t c = lead & (0x3Fu >> extra);
        for (uint32_t i = 0; i < extra; ++i) {
            const uint32_t next = mem.read_u8(at);
            if ((next & 0xC0u) != 0x80u) return kInvalid;
            c = (c << 6) | (next & 0x3Fu);
            ++at;
        }
        return c;
    }
    static uint32_t size(uint32_t c) { return c < 0x80u ? 1u : c < 0x800u ? 2u : c < 0x10000u ? 3u : 4u; }
    static void write(GuestMemory& mem, uint32_t at, uint32_t c) {
        const uint32_t n = size(c);
        if (n == 1) { mem.write_u8(at, static_cast<uint8_t>(c)); return; }
        for (uint32_t i = n - 1; i > 0; --i, c >>= 6) mem.write_u8(at + i, static_cast<uint8_t>(0x80u | (c & 0x3Fu)));
        mem.write_u8(at, static_cast<uint8_t>((0xF00u >> n) | c));
    }
};
struct Utf16 {
    static uint32_t read(const GuestMemory& mem, uint32_t& at) {
        const uint32_t c = mem.read_u16(at);
        at += 2;
        if (!surrogate(c)) return c;
        const uint32_t low = mem.read_u16(at);
        if (c >= 0xDC00u || (low & 0xFC00u) != 0xDC00u) return kInvalid;
        at += 2;
        return 0x10000u + ((c & 0x3FFu) << 10) + (low & 0x3FFu);
    }
    static uint32_t size(uint32_t c) { return c < 0x10000u ? 2u : 4u; }
    static void write(GuestMemory& mem, uint32_t at, uint32_t c) {
        if (c < 0x10000u) { mem.write_u16(at, static_cast<uint16_t>(c)); return; }
        c -= 0x10000u;
        mem.write_u16(at, static_cast<uint16_t>(0xD800u | ((c >> 10) & 0x3FFu)));
        mem.write_u16(at + 2, static_cast<uint16_t>(0xDC00u | (c & 0x3FFu)));
    }
};
/// Works in JIS codes: row and column bytes of 0x21-0x7E, or one byte below 0x100.
struct Sjis {
    static uint32_t read(const GuestMemory& mem, uint32_t& at) {
        const uint32_t lead = mem.read_u8(at++);
        if (lead < 0x80u || (lead >= 0xA1u && lead <= 0xDFu)) return lead; // ASCII and half-width kana
        if (lead == 0x80u || lead == 0xA0u || lead >= 0xF0u) return kInvalid;
        const uint32_t trail = mem.read_u8(at);
        if (trail < 0x40u || trail == 0x7Fu || trail > 0xFCu) return kInvalid;
        ++at;
        const uint32_t column = trail - (trail > 0x7Fu ? 0x41u : 0x40u);
        const uint32_t row = (lead - (lead >= 0xE0u ? 0xC1u : 0x81u)) * 2u + (column >= 94u ? 1u : 0u);
        return ((row + 0x21u) << 8) | (column % 94u + 0x21u);
    }
    static uint32_t size(uint32_t jis) { return jis < 0x100u ? 1u : 2u; }
    static void write(GuestMemory& mem, uint32_t at, uint32_t jis) {
        if (jis < 0x100u) { mem.write_u8(at, static_cast<uint8_t>(jis)); return; }
        const uint32_t row = ((jis >> 8) & 0xFFu) - 0x21u;
        const uint32_t column = (jis & 0xFFu) - 0x21u + (row & 1u ? 94u : 0u);
        const uint32_t lead = row / 2u;
        mem.write_u8(at, static_cast<uint8_t>(lead + (lead >= 0x1Fu ? 0xC1u : 0x81u)));
        mem.write_u8(at + 1, static_cast<uint8_t>(column + (column >= 0x3Fu ? 0x41u : 0x40u)));
    }
};

uint32_t look_up(const GuestMemory& mem, uint32_t table, uint32_t c, uint32_t alternative) {
    if (!table || c > 0xFFFFu) return alternative;
    const uint32_t mapped = mem.read_u16(table + c * 2u);
    return mapped ? mapped : alternative;
}

/// dst, size of dst in bytes, src
template <typename From, typename To, typename Map>
void convert(CpuContext* ctx, uint32_t terminator_size, Map map) {
    const uint32_t dst = ctx->r[4], size = ctx->r[5] & ~(terminator_size - 1u);
    uint32_t src = ctx->r[6], used = 0, count = 0;
    ctx->r[2] = 0;
    if (!ctx->mem || !dst || !src) return;
    for (;;) {
        const uint32_t c = From::read(*ctx->mem, src);
        if (c == 0 || c == kInvalid) break;
        const uint32_t out = map(c);
        if (used + To::size(out) >= size) break;
        To::write(*ctx->mem, dst + used, out);
        used += To::size(out);
        ++count;
    }
    for (uint32_t i = 0; i < terminator_size && used + i < size; ++i) ctx->mem->write_u8(dst + used + i, 0);
    ctx->r[2] = count;
}

void ccc_set_table(CpuContext* ctx) {
    g_jis_to_ucs = ctx->r[4];
    g_ucs_to_jis = ctx->r[5];
}
void ccc_utf8_to_utf16(CpuContext* ctx) { convert<Utf8, Utf16>(ctx, 2, [](uint32_t c) { return c; }); }
void ccc_utf16_to_utf8(CpuContext* ctx) { convert<Utf16, Utf8>(ctx, 1, [](uint32_t c) { return c; }); }
template <typename From>
void to_sjis(CpuContext* ctx) {
    if (!g_ucs_to_jis) { ctx->r[2] = 0; return; }
    convert<From, Sjis>(ctx, 1, [ctx](uint32_t c) { return look_up(*ctx->mem, g_ucs_to_jis, c, g_error_sjis); });
}
template <typename To>
void from_sjis(CpuContext* ctx, uint32_t terminator_size, uint32_t error) {
    if (!g_jis_to_ucs) { ctx->r[2] = 0; return; }
    convert<Sjis, To>(ctx, terminator_size,
                      [ctx, error](uint32_t c) { return look_up(*ctx->mem, g_jis_to_ucs, c, error); });
}
void ccc_utf8_to_sjis(CpuContext* ctx) { to_sjis<Utf8>(ctx); }
void ccc_utf16_to_sjis(CpuContext* ctx) { to_sjis<Utf16>(ctx); }
void ccc_sjis_to_utf8(CpuContext* ctx) { from_sjis<Utf8>(ctx, 1, g_error_utf8); }
void ccc_sjis_to_utf16(CpuContext* ctx) { from_sjis<Utf16>(ctx, 2, g_error_utf16); }

template <typename Codec>
uint32_t length(CpuContext* ctx) {
    uint32_t at = ctx->r[4], count = 0;
    if (!ctx->mem || !at) return 0;
    for (uint32_t c; (c = Codec::read(*ctx->mem, at)) != 0 && c != kInvalid;) ++count;
    return count;
}
void ccc_strlen_utf8(CpuContext* ctx) { ctx->r[2] = length<Utf8>(ctx); }
void ccc_strlen_utf16(CpuContext* ctx) { ctx->r[2] = length<Utf16>(ctx); }
void ccc_strlen_sjis(CpuContext* ctx) { ctx->r[2] = length<Sjis>(ctx); }

/// Writes a character through a pointer to a pointer, which moves past it.
template <typename Codec>
uint32_t encode(CpuContext* ctx, uint32_t c) {
    const uint32_t at = ctx->mem && ctx->r[4] ? ctx->mem->read_u32(ctx->r[4]) : 0;
    if (!at) return 0;
    Codec::write(*ctx->mem, at, c);
    ctx->mem->write_u32(ctx->r[4], at + Codec::size(c));
    return at + Codec::size(c);
}
void ccc_encode_utf8(CpuContext* ctx) { ctx->r[2] = encode<Utf8>(ctx, ctx->r[5]); }
void ccc_encode_utf16(CpuContext* ctx) {
    const uint32_t c = ctx->r[5];
    ctx->r[2] = encode<Utf16>(ctx, c > 0x10FFFFu || surrogate(c) ? g_error_utf16 : c);
}
void ccc_encode_sjis(CpuContext* ctx) { ctx->r[2] = encode<Sjis>(ctx, ctx->r[5]); }

template <typename Codec>
uint32_t decode(CpuContext* ctx, uint32_t error) {
    uint32_t at = ctx->mem && ctx->r[4] ? ctx->mem->read_u32(ctx->r[4]) : 0;
    if (!at) return 0;
    const uint32_t c = Codec::read(*ctx->mem, at);
    ctx->mem->write_u32(ctx->r[4], at);
    return c == kInvalid ? error : c;
}
void ccc_decode_utf8(CpuContext* ctx) { ctx->r[2] = decode<Utf8>(ctx, g_error_utf8); }
void ccc_decode_utf16(CpuContext* ctx) { ctx->r[2] = decode<Utf16>(ctx, g_error_utf16); }
void ccc_decode_sjis(CpuContext* ctx) { ctx->r[2] = decode<Sjis>(ctx, g_error_sjis); }

void ccc_ucs_to_jis(CpuContext* ctx) {
    ctx->r[2] = ctx->mem ? look_up(*ctx->mem, g_ucs_to_jis, ctx->r[4], ctx->r[5] & 0xFFFFu) : ctx->r[5];
}
void ccc_jis_to_ucs(CpuContext* ctx) {
    ctx->r[2] = ctx->mem ? look_up(*ctx->mem, g_jis_to_ucs, ctx->r[4] & 0xFFFFu, ctx->r[5]) : ctx->r[5];
}

void ccc_set_error_utf8(CpuContext* ctx) { ctx->r[2] = std::exchange(g_error_utf8, ctx->r[4]); }
void ccc_set_error_utf16(CpuContext* ctx) { ctx->r[2] = std::exchange(g_error_utf16, ctx->r[4]); }
void ccc_set_error_sjis(CpuContext* ctx) { ctx->r[2] = std::exchange(g_error_sjis, ctx->r[4]); }

// Whether $a0 is one whole character of an encoding. Two-byte characters have the first byte in
// the upper half. Not recorded from a PSP: these are the rules of the encodings themselves.
void answer(CpuContext* ctx, bool valid) { ctx->r[2] = valid ? 1u : 0u; }

void ccc_is_valid_unicode(CpuContext* ctx) { answer(ctx, ctx->r[4] <= 0x10FFFFu && !surrogate(ctx->r[4])); }
void ccc_is_valid_ucs2(CpuContext* ctx) { answer(ctx, ctx->r[4] <= 0xFFFFu && !surrogate(ctx->r[4])); }

void ccc_is_valid_jis(CpuContext* ctx) {
    const uint32_t c = ctx->r[4], high = c >> 8, low = c & 0xFFu;
    answer(ctx, c < 0x80u || (high >= 0x21u && high <= 0x7Eu && low >= 0x21u && low <= 0x7Eu));
}

void ccc_is_valid_sjis(CpuContext* ctx) {
    const uint32_t c = ctx->r[4], high = c >> 8, low = c & 0xFFu;
    const bool two_bytes = ((high >= 0x81u && high <= 0x9Fu) || (high >= 0xE0u && high <= 0xFCu)) && low >= 0x40u &&
                           low <= 0xFCu && low != 0x7Fu;
    answer(ctx, c < 0x80u || (c >= 0xA1u && c <= 0xDFu) || two_bytes);
}

} // namespace

void register_sce_ccc(nid::NidRegistry& reg) {
    reg.register_by_name("sceCcc", "sceCccSetTable", &ccc_set_table);
    reg.register_by_name("sceCcc", "sceCccIsValidJIS", &ccc_is_valid_jis);
    reg.register_by_name("sceCcc", "sceCccIsValidSJIS", &ccc_is_valid_sjis);
    reg.register_by_name("sceCcc", "sceCccIsValidUCS2", &ccc_is_valid_ucs2);
    reg.register_by_name("sceCcc", "sceCccIsValidUCS4", &ccc_is_valid_unicode);
    reg.register_by_name("sceCcc", "sceCccIsValidUTF16", &ccc_is_valid_unicode);
    reg.register_by_name("sceCcc", "sceCccIsValidUTF8", &ccc_is_valid_unicode);
    reg.register_by_name("sceCcc", "sceCccIsValidUnicode", &ccc_is_valid_unicode);
    reg.register_by_name("sceCcc", "sceCccUTF8toUTF16", &ccc_utf8_to_utf16);
    reg.register_by_name("sceCcc", "sceCccUTF16toUTF8", &ccc_utf16_to_utf8);
    reg.register_by_name("sceCcc", "sceCccUTF8toSJIS", &ccc_utf8_to_sjis);
    reg.register_by_name("sceCcc", "sceCccUTF16toSJIS", &ccc_utf16_to_sjis);
    reg.register_by_name("sceCcc", "sceCccSJIStoUTF8", &ccc_sjis_to_utf8);
    reg.register_by_name("sceCcc", "sceCccSJIStoUTF16", &ccc_sjis_to_utf16);
    reg.register_by_name("sceCcc", "sceCccStrlenUTF8", &ccc_strlen_utf8);
    reg.register_by_name("sceCcc", "sceCccStrlenUTF16", &ccc_strlen_utf16);
    reg.register_by_name("sceCcc", "sceCccStrlenSJIS", &ccc_strlen_sjis);
    reg.register_by_name("sceCcc", "sceCccEncodeUTF8", &ccc_encode_utf8);
    reg.register_by_name("sceCcc", "sceCccEncodeUTF16", &ccc_encode_utf16);
    reg.register_by_name("sceCcc", "sceCccEncodeSJIS", &ccc_encode_sjis);
    reg.register_by_name("sceCcc", "sceCccDecodeUTF8", &ccc_decode_utf8);
    reg.register_by_name("sceCcc", "sceCccDecodeUTF16", &ccc_decode_utf16);
    reg.register_by_name("sceCcc", "sceCccDecodeSJIS", &ccc_decode_sjis);
    reg.register_by_name("sceCcc", "sceCccUCStoJIS", &ccc_ucs_to_jis);
    reg.register_by_name("sceCcc", "sceCccJIStoUCS", &ccc_jis_to_ucs);
    reg.register_by_name("sceCcc", "sceCccSetErrorCharUTF8", &ccc_set_error_utf8);
    reg.register_by_name("sceCcc", "sceCccSetErrorCharUTF16", &ccc_set_error_utf16);
    reg.register_by_name("sceCcc", "sceCccSetErrorCharSJIS", &ccc_set_error_sjis);
}

} // namespace anypsp::prx
