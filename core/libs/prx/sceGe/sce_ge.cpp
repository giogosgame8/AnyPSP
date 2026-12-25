#include "libs/prx/sceGe/sce_ge.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "gpu/ge_parser.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>

namespace anypsp::prx {
namespace {

gpu::SoftwareGeBackend g_default_sw_backend(480, 272);
gpu::GeBackend* g_active_backend = &g_default_sw_backend;
int32_t g_next_list_id = 1;

void sceGeListEnQueue(CpuContext* ctx) {
    const uint32_t list_addr = ctx->r[4];
    const uint32_t stall_addr = ctx->r[5];
    const int32_t qid = g_next_list_id++;

    if (ctx->mem != nullptr && list_addr != 0 && g_active_backend != nullptr) {
        const uint32_t prev_written = g_default_sw_backend.pixels_written();
        auto reader = [mem = ctx->mem](uint32_t addr) { return mem->read_u32(addr); };
        if (g_active_backend == &g_default_sw_backend) {
            g_default_sw_backend.set_memory_reader(reader);
        }
        gpu::parse_ge_display_list(list_addr, stall_addr, reader, *g_active_backend);

        // Flush software-rasterized pixels back into guest VRAM so sceDisplay
        // presentation and --dump-frame see GE output.
        if (g_active_backend == &g_default_sw_backend &&
            g_default_sw_backend.pixels_written() > prev_written) {
            const auto& ds = get_display_state();
            const uint32_t w = std::min(g_default_sw_backend.width(),
                                        static_cast<uint32_t>(std::max(1, ds.width)));
            const uint32_t h = std::min(g_default_sw_backend.height(),
                                        static_cast<uint32_t>(std::max(1, ds.height)));
            const uint32_t stride = static_cast<uint32_t>(std::max(ds.buffer_width, ds.width));
            const auto& fb = g_default_sw_backend.framebuffer();
            if (ds.pixel_format == 3 && ds.fb_addr >= VRAM_BASE) {
                for (uint32_t y = 0; y < h; ++y) {
                    const uint32_t dst_row = ds.fb_addr + y * stride * 4u;
                    if (dst_row + w * 4u > VRAM_BASE + VRAM_SIZE) break;
                    ctx->mem->write_block(dst_row, fb.data() + static_cast<size_t>(y) * g_default_sw_backend.width(),
                                          static_cast<size_t>(w) * 4u);
                }
            }
        }
    }

    ctx->r[2] = static_cast<uint32_t>(qid);
}

void sceGeListSync(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeDrawSync(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeEdramGetAddr(CpuContext* ctx) { ctx->r[2] = VRAM_BASE; }
void sceGeEdramGetSize(CpuContext* ctx) { ctx->r[2] = VRAM_SIZE; }
void sceGeBreak(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeContinue(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeListUpdateStallAddr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeSetCallback(CpuContext* ctx) { ctx->r[2] = 1; }
void sceGeUnsetCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeGetCmd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeGetMtx(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeListDeQueue(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeSaveContext(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeRestoreContext(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeEdramSetAddrTranslation(CpuContext* ctx) {
    static uint32_t g_edram_translation = 0x400u;
    const uint32_t prev = g_edram_translation;
    g_edram_translation = ctx->r[4];
    ctx->r[2] = prev;
}
void sceGeGetStack(CpuContext* ctx) {
    const uint32_t stack_id = ctx->r[4];
    const uint32_t out_addr = ctx->r[5];
    if (stack_id >= 32) {
        ctx->r[2] = 0x80000102u; // invalid index
        return;
    }
    if (ctx->mem && out_addr != 0) {
        for (uint32_t i = 0; i < 8; ++i) ctx->mem->write_u32(out_addr + i * 4u, 0);
    }
    ctx->r[2] = 0;
}
void sceGeListEnQueueHead(CpuContext* ctx) { sceGeListEnQueue(ctx); }

} // namespace

void set_ge_backend(gpu::GeBackend* backend) {
    g_active_backend = backend ? backend : &g_default_sw_backend;
}

gpu::SoftwareGeBackend& default_ge_backend() { return g_default_sw_backend; }

void register_sce_ge(nid::NidRegistry& reg) {
    reg.register_by_name("sceGe_user", "sceGeListEnQueue", &sceGeListEnQueue, true);
    reg.register_by_name("sceGe_user", "sceGeListSync", &sceGeListSync, true);
    reg.register_by_name("sceGe_user", "sceGeDrawSync", &sceGeDrawSync, true);
    reg.register_by_name("sceGe_user", "sceGeEdramGetAddr", &sceGeEdramGetAddr, true);
    reg.register_by_name("sceGe_user", "sceGeEdramGetSize", &sceGeEdramGetSize, true);
    reg.register_by_name("sceGe_user", "sceGeBreak", &sceGeBreak, true);
    reg.register_by_name("sceGe_user", "sceGeContinue", &sceGeContinue, true);
    reg.register_by_name("sceGe_user", "sceGeListUpdateStallAddr", &sceGeListUpdateStallAddr, true);
    reg.register_by_name("sceGe_user", "sceGeSetCallback", &sceGeSetCallback, true);
    reg.register_by_name("sceGe_user", "sceGeUnsetCallback", &sceGeUnsetCallback, true);
    reg.register_by_name("sceGe_user", "sceGeGetCmd", &sceGeGetCmd, true);
    reg.register_by_name("sceGe_user", "sceGeGetMtx", &sceGeGetMtx, true);
    reg.register_by_name("sceGe_user", "sceGeListDeQueue", &sceGeListDeQueue, true);
    reg.register_by_name("sceGe_user", "sceGeSaveContext", &sceGeSaveContext, true);
    reg.register_by_name("sceGe_user", "sceGeRestoreContext", &sceGeRestoreContext, true);
    reg.register_by_name("sceGe_user", "sceGeEdramSetAddrTranslation", &sceGeEdramSetAddrTranslation, true);
    reg.register_by_name("sceGe_user", "sceGeGetStack", &sceGeGetStack, true);
    reg.register_by_name("sceGe_user", "sceGeListEnQueueHead", &sceGeListEnQueueHead, true);
}

} // namespace anypsp::prx
