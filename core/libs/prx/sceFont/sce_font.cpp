#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <cstring>

namespace anypsp::prx {
namespace {

uint32_t g_next_font_lib = 1;
uint32_t g_next_font_handle = 1;
float g_h_res = 128.0f;
float g_v_res = 128.0f;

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

void sceFontNewLib(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = g_next_font_lib++;
}

void sceFontDoneLib(CpuContext* ctx) { ctx->r[2] = 0; }
void sceFontFlush(CpuContext* ctx) { ctx->r[2] = 0; }
void sceFontClose(CpuContext* ctx) { ctx->r[2] = 0; }

void sceFontOpen(CpuContext* ctx) {
    if (ctx->mem && ctx->r[7] != 0) ctx->mem->write_u32(ctx->r[7], 0);
    ctx->r[2] = g_next_font_handle++;
}

void sceFontOpenUserFile(CpuContext* ctx) { sceFontOpen(ctx); }
void sceFontOpenUserMemory(CpuContext* ctx) { sceFontOpen(ctx); }
void sceFontGetNumFontList(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 1u;
}
void sceFontGetFontList(CpuContext* ctx) { ctx->r[2] = 0; }
void sceFontFindOptimumFont(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0);
    ctx->r[2] = 0;
}
void sceFontFindFont(CpuContext* ctx) { sceFontFindOptimumFont(ctx); }

void sceFontGetFontInfo(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) {
        const uint32_t p = ctx->r[5];
        ctx->mem->write_u32(p + 0, 8u);   // maxGlyphWidthI
        ctx->mem->write_u32(p + 4, 8u);   // maxGlyphHeightI
        ctx->mem->write_u32(p + 8, 7u);   // maxGlyphAscenderI
        ctx->mem->write_u32(p + 12, 1u);  // maxGlyphDescenderI
    }
    ctx->r[2] = 0;
}

void sceFontGetCharInfo(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0) {
        const uint32_t p = ctx->r[6];
        ctx->mem->write_u32(p + 0, 8u); // bitmapWidth
        ctx->mem->write_u32(p + 4, 8u); // bitmapHeight
        ctx->mem->write_u32(p + 8, 0u); // bitmapLeft
        ctx->mem->write_u32(p + 12, 7u); // bitmapTop
    }
    ctx->r[2] = 0;
}

void sceFontGetCharImageRect(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0) {
        const uint32_t p = ctx->r[6];
        ctx->mem->write_u16(p + 0, 8u); // width
        ctx->mem->write_u16(p + 2, 8u); // height
    }
    ctx->r[2] = 0;
}

void sceFontGetShadowInfo(CpuContext* ctx) { ctx->r[2] = 0; }

void sceFontGetGlyphImage(CpuContext* ctx) {
    // r4=fontHandle, r5=charCode, r6=glyphImagePtr (buf ptr at +16)
    // Writes a clean-room 8x8 fallback glyph box/bitmap so text renders visibly.
    if (ctx->mem && ctx->r[6] != 0) {
        const uint32_t img_desc = ctx->r[6];
        const uint32_t buf_addr = ctx->mem->read_u32(img_desc + 16);
        const uint32_t code = ctx->r[5] & 0x7Fu;
        if (buf_addr != 0 && code > ' ') {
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

void sceFontSetResolution(CpuContext* ctx) {
    const float h = ctx->f[12] > 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    const float v = ctx->f[13] > 0.0f ? ctx->f[13] : read_f32_arg(ctx, 6);
    if (h > 0.0f) g_h_res = h;
    if (v > 0.0f) g_v_res = v;
    ctx->r[2] = 0;
}

void sceFontPixelToPointH(CpuContext* ctx) {
    const float px = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, px * 72.0f / (g_h_res > 0.0f ? g_h_res : 128.0f));
}
void sceFontPixelToPointV(CpuContext* ctx) {
    const float px = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, px * 72.0f / (g_v_res > 0.0f ? g_v_res : 128.0f));
}
void sceFontPointToPixelH(CpuContext* ctx) {
    const float pt = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, pt * g_h_res / 72.0f);
}
void sceFontPointToPixelV(CpuContext* ctx) {
    const float pt = ctx->f[12] != 0.0f ? ctx->f[12] : read_f32_arg(ctx, 5);
    return_f32(ctx, pt * g_v_res / 72.0f);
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
}

} // namespace anypsp::prx
