#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <cstring>
#include <unordered_map>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrFontInvalidLib = 0x80460003u;
constexpr uint32_t kErrFontInvalidHandle = 0x80460005u;

struct FontLibState {
    float h_res = 128.0f;
    float v_res = 128.0f;
};

struct FontHandleState {
    uint32_t lib_handle = 0;
    uint32_t glyph_w = 8;
    uint32_t glyph_h = 8;
};

uint32_t g_next_font_lib = 1;
uint32_t g_next_font_handle = 1;
std::unordered_map<uint32_t, FontLibState> g_font_libs;
std::unordered_map<uint32_t, FontHandleState> g_font_handles;

bool is_valid_guest_ptr(uint32_t addr, uint32_t size) {
    return addr >= USER_RAM_BASE && static_cast<uint64_t>(addr) + size <= static_cast<uint64_t>(USER_RAM_BASE) + USER_RAM_SIZE;
}

float read_f32_arg(CpuContext* ctx, size_t idx) {
    float f = 0.0f;
    uint32_t bits = ctx->r[idx];
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

void return_f32(CpuContext* ctx, float v) {
    ctx->f[0] = v;
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    ctx->r[2] = bits;
}

void write_err(CpuContext* ctx, size_t reg_idx, uint32_t err) {
    if (ctx->mem && is_valid_guest_ptr(ctx->r[reg_idx], 4u)) {
        ctx->mem->write_u32(ctx->r[reg_idx], err);
    }
}

void sceFontNewLib(CpuContext* ctx) {
    const uint32_t id = g_next_font_lib++;
    g_font_libs[id] = FontLibState{};
    write_err(ctx, 5, 0u);
    ctx->r[2] = id;
}

void sceFontDoneLib(CpuContext* ctx) {
    const uint32_t lib = ctx->r[4];
    if (g_font_libs.erase(lib) == 0) {
        ctx->r[2] = kErrFontInvalidLib;
        return;
    }
    for (auto it = g_font_handles.begin(); it != g_font_handles.end();) {
        if (it->second.lib_handle == lib) it = g_font_handles.erase(it);
        else ++it;
    }
    ctx->r[2] = 0;
}

void sceFontFlush(CpuContext* ctx) {
    ctx->r[2] = g_font_handles.count(ctx->r[4]) ? 0u : kErrFontInvalidHandle;
}

void sceFontClose(CpuContext* ctx) {
    ctx->r[2] = (g_font_handles.erase(ctx->r[4]) > 0) ? 0u : kErrFontInvalidHandle;
}

void sceFontOpen(CpuContext* ctx) {
    const uint32_t lib = ctx->r[4];
    if (g_font_libs.count(lib) == 0) {
        write_err(ctx, 7, kErrFontInvalidLib);
        ctx->r[2] = 0;
        return;
    }
    const uint32_t id = g_next_font_handle++;
    g_font_handles[id] = FontHandleState{lib, 8u, 8u};
    write_err(ctx, 7, 0u);
    ctx->r[2] = id;
}

void sceFontOpenUserFile(CpuContext* ctx) { sceFontOpen(ctx); }
void sceFontOpenUserMemory(CpuContext* ctx) { sceFontOpen(ctx); }

void sceFontGetNumFontList(CpuContext* ctx) {
    if (g_font_libs.count(ctx->r[4]) == 0) {
        write_err(ctx, 5, kErrFontInvalidLib);
        ctx->r[2] = 0;
        return;
    }
    write_err(ctx, 5, 0u);
    ctx->r[2] = 1u;
}

void sceFontGetFontList(CpuContext* ctx) {
    ctx->r[2] = g_font_libs.count(ctx->r[4]) ? 0u : kErrFontInvalidLib;
}

void sceFontFindOptimumFont(CpuContext* ctx) {
    if (g_font_libs.count(ctx->r[4]) == 0) {
        write_err(ctx, 6, kErrFontInvalidLib);
        ctx->r[2] = 0;
        return;
    }
    write_err(ctx, 6, 0u);
    ctx->r[2] = 0;
}
void sceFontFindFont(CpuContext* ctx) { sceFontFindOptimumFont(ctx); }

void sceFontGetFontInfo(CpuContext* ctx) {
    auto it = g_font_handles.find(ctx->r[4]);
    if (it == g_font_handles.end()) {
        ctx->r[2] = kErrFontInvalidHandle;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5], 16u)) {
        const uint32_t p = ctx->r[5];
        ctx->mem->write_u32(p + 0, it->second.glyph_w);  // maxGlyphWidthI
        ctx->mem->write_u32(p + 4, it->second.glyph_h);  // maxGlyphHeightI
        ctx->mem->write_u32(p + 8, it->second.glyph_h - 1u); // maxGlyphAscenderI
        ctx->mem->write_u32(p + 12, 1u);                 // maxGlyphDescenderI
    }
    ctx->r[2] = 0;
}

void sceFontGetCharInfo(CpuContext* ctx) {
    auto it = g_font_handles.find(ctx->r[4]);
    if (it == g_font_handles.end()) {
        ctx->r[2] = kErrFontInvalidHandle;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[6], 16u)) {
        const uint32_t p = ctx->r[6];
        ctx->mem->write_u32(p + 0, it->second.glyph_w);
        ctx->mem->write_u32(p + 4, it->second.glyph_h);
        ctx->mem->write_u32(p + 8, 0u);
        ctx->mem->write_u32(p + 12, it->second.glyph_h - 1u);
    }
    ctx->r[2] = 0;
}

void sceFontGetCharImageRect(CpuContext* ctx) {
    auto it = g_font_handles.find(ctx->r[4]);
    if (it == g_font_handles.end()) {
        ctx->r[2] = kErrFontInvalidHandle;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[6], 4u)) {
        const uint32_t p = ctx->r[6];
        ctx->mem->write_u16(p + 0, static_cast<uint16_t>(it->second.glyph_w));
        ctx->mem->write_u16(p + 2, static_cast<uint16_t>(it->second.glyph_h));
    }
    ctx->r[2] = 0;
}

void sceFontGetShadowInfo(CpuContext* ctx) {
    ctx->r[2] = g_font_handles.count(ctx->r[4]) ? 0u : kErrFontInvalidHandle;
}

void sceFontGetGlyphImage(CpuContext* ctx) {
    auto it = g_font_handles.find(ctx->r[4]);
    if (it == g_font_handles.end()) {
        ctx->r[2] = kErrFontInvalidHandle;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[6], 20u)) {
        const uint32_t img_desc = ctx->r[6];
        const uint32_t buf_addr = ctx->mem->read_u32(img_desc + 16);
        const uint32_t code = ctx->r[5] & 0x7Fu;
        if (is_valid_guest_ptr(buf_addr, 64u) && code > ' ') {
            for (uint32_t y = 0; y < 8; ++y) {
                for (uint32_t x = 0; x < 8; ++x) {
                    const bool border = (x == 0 || x == 7 || y == 0 || y == 7);
                    const bool diag = ((x + y + code) % 3u == 0u);
                    ctx->mem->write_u8(buf_addr + y * 8u + x, (border || diag) ? 0xFFu : 0x00u);
                }
            }
        }
    }
    ctx->r[2] = 0;
}

void sceFontGetCharGlyphImage(CpuContext* ctx) { sceFontGetGlyphImage(ctx); }
void sceFontGetCharGlyphImage_Clip(CpuContext* ctx) { sceFontGetGlyphImage(ctx); }

FontLibState* get_lib(uint32_t lib) {
    auto it = g_font_libs.find(lib);
    return (it != g_font_libs.end()) ? &it->second : nullptr;
}

void sceFontSetResolution(CpuContext* ctx) {
    auto* lib = get_lib(ctx->r[4]);
    if (!lib) { ctx->r[2] = kErrFontInvalidLib; return; }
    const float h = ctx->f[12] > 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    const float v = ctx->f[13] > 0.0f ? ctx->f[13] : read_f32_arg(ctx, 6);
    if (h > 0.0f) lib->h_res = h;
    if (v > 0.0f) lib->v_res = v;
    ctx->r[2] = 0;
}

void sceFontPixelToPointH(CpuContext* ctx) {
    auto* lib = get_lib(ctx->r[4]);
    const float res = (lib && lib->h_res > 0.0f) ? lib->h_res : 128.0f;
    const float px = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, px * 72.0f / res);
}
void sceFontPixelToPointV(CpuContext* ctx) {
    auto* lib = get_lib(ctx->r[4]);
    const float res = (lib && lib->v_res > 0.0f) ? lib->v_res : 128.0f;
    const float px = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, px * 72.0f / res);
}
void sceFontPointToPixelH(CpuContext* ctx) {
    auto* lib = get_lib(ctx->r[4]);
    const float res = lib ? lib->h_res : 128.0f;
    const float pt = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, pt * res / 72.0f);
}
void sceFontPointToPixelV(CpuContext* ctx) {
    auto* lib = get_lib(ctx->r[4]);
    const float res = lib ? lib->v_res : 128.0f;
    const float pt = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, pt * res / 72.0f);
}

} // namespace

void register_sce_font(nid::NidRegistry& reg) {
    reg.register_by_name("sceFont", "sceFontNewLib", &sceFontNewLib, true);
    reg.register_by_name("sceFont", "sceFontDoneLib", &sceFontDoneLib, true);
    reg.register_by_name("sceFont", "sceFontFlush", &sceFontFlush, true);
    reg.register_by_name("sceFont", "sceFontOpen", &sceFontOpen, true);
    reg.register_by_name("sceFont", "sceFontOpenUserFile", &sceFontOpenUserFile, true);
    reg.register_by_name("sceFont", "sceFontOpenUserMemory", &sceFontOpenUserMemory, true);
    reg.register_by_name("sceFont", "sceFontClose", &sceFontClose, true);
    reg.register_by_name("sceFont", "sceFontGetNumFontList", &sceFontGetNumFontList, true);
    reg.register_by_name("sceFont", "sceFontGetFontList", &sceFontGetFontList, true);
    reg.register_by_name("sceFont", "sceFontFindOptimumFont", &sceFontFindOptimumFont, true);
    reg.register_by_name("sceFont", "sceFontFindFont", &sceFontFindFont, true);
    reg.register_by_name("sceFont", "sceFontGetFontInfo", &sceFontGetFontInfo, true);
    reg.register_by_name("sceFont", "sceFontGetCharInfo", &sceFontGetCharInfo, true);
    reg.register_by_name("sceFont", "sceFontGetCharImageRect", &sceFontGetCharImageRect, true);
    reg.register_by_name("sceFont", "sceFontGetShadowInfo", &sceFontGetShadowInfo, true);
    reg.register_by_name("sceFont", "sceFontGetGlyphImage", &sceFontGetGlyphImage, true);
    reg.register_by_name("sceFont", "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage, true);
    reg.register_by_name("sceFont", "sceFontGetCharGlyphImage_Clip", &sceFontGetCharGlyphImage_Clip, true);
    reg.register_by_name("sceFont", "sceFontSetResolution", &sceFontSetResolution, true);
    reg.register_by_name("sceFont", "sceFontPixelToPointH", &sceFontPixelToPointH, true);
    reg.register_by_name("sceFont", "sceFontPixelToPointV", &sceFontPixelToPointV, true);
    reg.register_by_name("sceFont", "sceFontPointToPixelH", &sceFontPointToPixelH, true);
    reg.register_by_name("sceFont", "sceFontPointToPixelV", &sceFontPointToPixelV, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceLibFont_ARIB", "sceFontClose", &sceFontClose, {0x3AEA8CB6u});
    reg.register_variants("sceLibFont_ARIB", "sceFontDoneLib", &sceFontDoneLib, {0x574B6FBCu});
    reg.register_variants("sceLibFont_ARIB", "sceFontFindFont", &sceFontFindFont, {0x681E61A7u});
    reg.register_variants("sceLibFont_ARIB", "sceFontFindOptimumFont", &sceFontFindOptimumFont,
                          {0x099EF33Cu});
    reg.register_variants("sceLibFont_ARIB", "sceFontFlush", &sceFontFlush, {0x02D7F94Bu});
    reg.register_variants("sceLibFont_ARIB", "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage,
                          {0x980F4895u});
    reg.register_variants("sceLibFont_ARIB", "sceFontGetCharImageRect", &sceFontGetCharImageRect,
                          {0x5C3E4A9Eu});
    reg.register_variants("sceLibFont_ARIB", "sceFontGetCharInfo", &sceFontGetCharInfo,
                          {0xDCC80C2Fu});
    reg.register_variants("sceLibFont_ARIB", "sceFontGetFontInfo", &sceFontGetFontInfo,
                          {0x0DA7535Eu});
    reg.register_variants("sceLibFont_ARIB", "sceFontGetFontList", &sceFontGetFontList,
                          {0xBC75D85Bu});
    reg.register_variants("sceLibFont_ARIB", "sceFontGetNumFontList", &sceFontGetNumFontList,
                          {0x27F6E642u});
    reg.register_variants("sceLibFont_ARIB", "sceFontNewLib", &sceFontNewLib, {0x67F17ED7u});
    reg.register_variants("sceLibFont_ARIB", "sceFontOpen", &sceFontOpen, {0xA834319Du});
    reg.register_variants("sceLibFont_ARIB", "sceFontPixelToPointH", &sceFontPixelToPointH,
                          {0x74B21701u});
    reg.register_variants("sceLibFont_ARIB", "sceFontPixelToPointV", &sceFontPixelToPointV,
                          {0xF8F0752Eu});
    reg.register_variants("sceLibFont_ARIB", "sceFontPointToPixelH", &sceFontPointToPixelH,
                          {0x472694CDu});
    reg.register_variants("sceLibFont_ARIB", "sceFontPointToPixelV", &sceFontPointToPixelV,
                          {0x3C4B7E82u});
    reg.register_variants("sceLibFont_ARIB", "sceFontSetResolution", &sceFontSetResolution,
                          {0x48293280u});
    reg.register_variants("sceLibFont_HV", "sceFontClose", &sceFontClose, {0x3AEA8CB6u});
    reg.register_variants("sceLibFont_HV", "sceFontDoneLib", &sceFontDoneLib, {0x574B6FBCu});
    reg.register_variants("sceLibFont_HV", "sceFontFindFont", &sceFontFindFont, {0x681E61A7u});
    reg.register_variants("sceLibFont_HV", "sceFontFindOptimumFont", &sceFontFindOptimumFont,
                          {0x099EF33Cu});
    reg.register_variants("sceLibFont_HV", "sceFontFlush", &sceFontFlush, {0x02D7F94Bu});
    reg.register_variants("sceLibFont_HV", "sceFontGetCharGlyphImage", &sceFontGetCharGlyphImage,
                          {0x980F4895u});
    reg.register_variants("sceLibFont_HV", "sceFontGetCharImageRect", &sceFontGetCharImageRect,
                          {0x5C3E4A9Eu});
    reg.register_variants("sceLibFont_HV", "sceFontGetCharInfo", &sceFontGetCharInfo,
                          {0xDCC80C2Fu});
    reg.register_variants("sceLibFont_HV", "sceFontGetFontInfo", &sceFontGetFontInfo,
                          {0x0DA7535Eu});
    reg.register_variants("sceLibFont_HV", "sceFontGetFontList", &sceFontGetFontList,
                          {0xBC75D85Bu});
    reg.register_variants("sceLibFont_HV", "sceFontGetNumFontList", &sceFontGetNumFontList,
                          {0x27F6E642u});
    reg.register_variants("sceLibFont_HV", "sceFontNewLib", &sceFontNewLib, {0x67F17ED7u});
    reg.register_variants("sceLibFont_HV", "sceFontOpen", &sceFontOpen, {0xA834319Du});
    reg.register_variants("sceLibFont_HV", "sceFontPixelToPointH", &sceFontPixelToPointH,
                          {0x74B21701u});
    reg.register_variants("sceLibFont_HV", "sceFontPixelToPointV", &sceFontPixelToPointV,
                          {0xF8F0752Eu});
    reg.register_variants("sceLibFont_HV", "sceFontPointToPixelH", &sceFontPointToPixelH,
                          {0x472694CDu});
    reg.register_variants("sceLibFont_HV", "sceFontPointToPixelV", &sceFontPointToPixelV,
                          {0x3C4B7E82u});
    reg.register_variants("sceLibFont_HV", "sceFontSetResolution", &sceFontSetResolution,
                          {0x48293280u});
}

} // namespace anypsp::prx
