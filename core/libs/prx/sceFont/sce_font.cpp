#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstring>

namespace anypsp::prx {
namespace {

uint32_t g_next_font_lib = 1;
uint32_t g_next_font_handle = 1;

void sceFontNewLib(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], 0); // error code = 0
    }
    ctx->r[2] = g_next_font_lib++;
}

void sceFontOpen(CpuContext* ctx) {
    if (ctx->mem && ctx->r[7] != 0) {
        ctx->mem->write_u32(ctx->r[7], 0); // error code = 0
    }
    ctx->r[2] = g_next_font_handle++;
}

void sceFontGetFontInfo(CpuContext* ctx) {
    // Write basic clean-room monospace glyph metrics (12x16 px)
    if (ctx->mem && ctx->r[5] != 0) {
        const uint32_t p = ctx->r[5];
        ctx->mem->write_u32(p + 0, 12u);  // maxGlyphWidthI
        ctx->mem->write_u32(p + 4, 16u);  // maxGlyphHeightI
        ctx->mem->write_u32(p + 8, 12u);  // maxGlyphAscenderI
        ctx->mem->write_u32(p + 12, 4u);  // maxGlyphDescenderI
    }
    ctx->r[2] = 0;
}

void sceFontGetGlyphImage(CpuContext* ctx) {
    // Leaves destination glyph buffer clean/empty (real PGF glyph rendering requires font data)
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
