#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

uint32_t g_next_font_lib = 1;
uint32_t g_next_font_handle = 1;

void sceFontNewLib(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], 0);
    }
    ctx->r[2] = g_next_font_lib++;
}

void sceFontOpen(CpuContext* ctx) {
    if (ctx->mem && ctx->r[7] != 0) {
        ctx->mem->write_u32(ctx->r[7], 0);
    }
    ctx->r[2] = g_next_font_handle++;
}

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

} // namespace

void register_sce_font(nid::NidRegistry& reg) {
    reg.register_by_name("sceFont", "sceFontNewLib", &sceFontNewLib, true);
    reg.register_by_name("sceFont", "sceFontOpen", &sceFontOpen, true);
    reg.register_by_name("sceFont", "sceFontGetFontInfo", &sceFontGetFontInfo, true);
    reg.register_by_name("sceFont", "sceFontGetGlyphImage", &sceFontGetGlyphImage, true);
}

} // namespace anypsp::prx
