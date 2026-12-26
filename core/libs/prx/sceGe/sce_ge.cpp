#include "libs/prx/sceGe/sce_ge.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "gpu/ge_parser.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

struct GeListState {
    uint32_t current_pc = 0;
    uint32_t stall_addr = 0;
    bool finished = false;
};

gpu::SoftwareGeBackend g_default_sw_backend(480, 272);
gpu::GeBackend* g_active_backend = &g_default_sw_backend;
int32_t g_next_list_id = 1;
std::unordered_map<int32_t, GeListState> g_ge_lists;

void flush_sw_backend_to_vram(CpuContext* ctx, uint32_t prev_written) {
    if (g_active_backend != &g_default_sw_backend || !ctx || !ctx->mem) return;
    if (g_default_sw_backend.pixels_written() <= prev_written) return;
    const auto& ds = get_display_state();
    const uint32_t w = std::min(g_default_sw_backend.width(),
                                static_cast<uint32_t>(std::max(1, ds.width)));
    const uint32_t h = std::min(g_default_sw_backend.height(),
                                static_cast<uint32_t>(std::max(1, ds.height)));
    const uint32_t stride = static_cast<uint32_t>(std::max(ds.buffer_width, ds.width));
    const auto& fb = g_default_sw_backend.framebuffer();
    if (ds.fb_addr < VRAM_BASE) return;
    if (ds.pixel_format == 3) {
        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t dst_row = ds.fb_addr + y * stride * 4u;
            if (dst_row + w * 4u > VRAM_BASE + VRAM_SIZE) break;
            ctx->mem->write_block(dst_row, fb.data() + static_cast<size_t>(y) * g_default_sw_backend.width(),
                                  static_cast<size_t>(w) * 4u);
        }
    } else if (ds.pixel_format >= 0 && ds.pixel_format <= 2) {
        std::vector<uint16_t> row16(w);
        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t dst_row = ds.fb_addr + y * stride * 2u;
            if (dst_row + w * 2u > VRAM_BASE + VRAM_SIZE) break;
            const uint32_t* src = fb.data() + static_cast<size_t>(y) * g_default_sw_backend.width();
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t p = src[x];
                const uint32_t r = p & 0xFFu;
                const uint32_t g = (p >> 8) & 0xFFu;
                const uint32_t b = (p >> 16) & 0xFFu;
                const uint32_t a = (p >> 24) & 0xFFu;
                if (ds.pixel_format == 0) { // GU_PSM_5650
                    row16[x] = static_cast<uint16_t>(((r >> 3) & 0x1Fu) | (((g >> 2) & 0x3Fu) << 5) | (((b >> 3) & 0x1Fu) << 11));
                } else if (ds.pixel_format == 1) { // GU_PSM_5551
                    row16[x] = static_cast<uint16_t>(((r >> 3) & 0x1Fu) | (((g >> 3) & 0x1Fu) << 5) | (((b >> 3) & 0x1Fu) << 10) | ((a >= 128u ? 1u : 0u) << 15));
                } else { // GU_PSM_4444
                    row16[x] = static_cast<uint16_t>(((r >> 4) & 0xFu) | (((g >> 4) & 0xFu) << 4) | (((b >> 4) & 0xFu) << 8) | (((a >> 4) & 0xFu) << 12));
                }
            }
            ctx->mem->write_block(dst_row, row16.data(), static_cast<size_t>(w) * 2u);
        }
    }
}

void run_ge_slice(CpuContext* ctx, int32_t qid, uint32_t stall_addr) {
    auto it = g_ge_lists.find(qid);
    if (it == g_ge_lists.end() || it->second.finished || !ctx || !ctx->mem || !g_active_backend) return;
    auto& st = it->second;
    st.stall_addr = stall_addr;
    if (st.current_pc == 0 || (stall_addr != 0 && st.current_pc == stall_addr)) return;

    const uint32_t prev_written = g_default_sw_backend.pixels_written();
    auto reader = [mem = ctx->mem](uint32_t addr) { return mem->read_u32(addr); };
    if (g_active_backend == &g_default_sw_backend) {
        g_default_sw_backend.set_memory_reader(reader);
    }
    const auto res = gpu::parse_ge_display_list(st.current_pc, stall_addr, reader, *g_active_backend);
    st.current_pc = (stall_addr != 0) ? stall_addr : st.current_pc;
    st.finished = res.finished;
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX]   GE qid=%d pc->0x%08X finished=%d delta=%u total=%u prims=%u\n",
                     qid, st.current_pc, res.finished ? 1 : 0,
                     g_default_sw_backend.pixels_written() - prev_written,
                     g_default_sw_backend.pixels_written(),
                     g_default_sw_backend.prims_received());
    }
    flush_sw_backend_to_vram(ctx, prev_written);
}

void sceGeListEnQueue(CpuContext* ctx) {
    const uint32_t list_addr = ctx->r[4];
    const uint32_t stall_addr = ctx->r[5];
    const int32_t qid = g_next_list_id++;
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX] sceGeListEnQueue(qid=%d list=0x%08X, stall=0x%08X)\n",
                     qid, list_addr, stall_addr);
    }
    g_ge_lists[qid] = GeListState{list_addr, stall_addr, false};
    if (list_addr != 0) {
        run_ge_slice(ctx, qid, stall_addr);
    }
    ctx->r[2] = static_cast<uint32_t>(qid);
}

void sceGeListSync(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeDrawSync(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeEdramGetAddr(CpuContext* ctx) { ctx->r[2] = VRAM_BASE; }
void sceGeEdramGetSize(CpuContext* ctx) { ctx->r[2] = VRAM_SIZE; }
void sceGeBreak(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeContinue(CpuContext* ctx) { ctx->r[2] = 0; }
void sceGeListUpdateStallAddr(CpuContext* ctx) {
    const int32_t qid = static_cast<int32_t>(ctx->r[4]);
    const uint32_t stall = ctx->r[5];
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX] sceGeListUpdateStallAddr(qid=%d, stall=0x%08X)\n", qid, stall);
    }
    run_ge_slice(ctx, qid, stall);
    ctx->r[2] = 0;
}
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
