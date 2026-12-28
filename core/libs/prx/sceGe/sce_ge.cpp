#include "libs/prx/sceGe/sce_ge.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "gpu/ge_parser.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

struct GeListState {
    gpu::GeParserState parser;
    uint32_t stall_addr = 0;
    int32_t status = 1; // PSP_GE_LIST_QUEUED
    int32_t callback = 0;
    uint32_t finish_token = 0;
};

// Handlers registered through sceGeSetCallback (PspGeCallbackData).
struct GeCallbacks {
    uint32_t signal_func = 0;
    uint32_t signal_arg = 0;
    uint32_t finish_func = 0;
    uint32_t finish_arg = 0;
};

constexpr int32_t kListDone = 0;
constexpr int32_t kListDrawing = 2;
constexpr int32_t kListStalled = 3;
constexpr int32_t kListCancelled = 4;
constexpr uint32_t kInvalidId = 0x80000100u;
constexpr uint32_t kAlready = 0x80000020u;
constexpr uint32_t kInvalidMode = 0x80000107u;

gpu::SoftwareGeBackend g_default_sw_backend(480, 272);
gpu::GeBackend* g_active_backend = &g_default_sw_backend;
int32_t g_next_list_id = 1;
std::unordered_map<int32_t, GeListState> g_ge_lists;
std::deque<int32_t> g_pending_lists;
bool g_processing_lists = false;
std::unordered_map<int32_t, GeCallbacks> g_ge_callbacks;
int32_t g_next_callback_id = 0;
std::array<uint32_t, 256> g_command_registers{};
bool g_queue_paused = false; // sceGeBreak(0) until sceGeContinue

// Matrix contents as the GE keeps them: 24-bit floats, in the order of the
// sceGeGetMtx indices (8 bones, world, view, projection, texture generation).
constexpr uint32_t kMtxWorld = 8, kMtxView = 9, kMtxProjection = 10, kMtxTexGen = 11, kMtxCount = 12;
std::array<std::array<uint32_t, 16>, kMtxCount> g_matrices{};

void track_matrix(uint32_t opcode, uint32_t data) {
    static uint32_t position[5]{}; // bone, world, view, projection, texture generation
    uint32_t bank;
    switch (opcode & ~1u) {
    case 0x2A: bank = 0; break;
    case 0x3A: bank = 1; break;
    case 0x3C: bank = 2; break;
    case 0x3E: bank = 3; break;
    case 0x40: bank = 4; break;
    default: return;
    }
    if ((opcode & 1u) == 0) { position[bank] = data & 0x7Fu; return; }
    const uint32_t at = position[bank]++;
    const uint32_t size = bank == 3 ? 16u : 12u;
    if (bank == 0) {
        if (at < 96) g_matrices[at / 12][at % 12] = data;
    } else if (at < size) {
        g_matrices[kMtxWorld + bank - 1][at] = data;
    }
}

struct GeBreakpoint { uint32_t addr, count; };
std::vector<GeBreakpoint> g_breakpoints; // kept for the debugger interface; lists do not stop at them

class TrackedGeBackend final : public gpu::GeBackend {
public:
    TrackedGeBackend(gpu::GeBackend& backend, CpuContext* ctx, GeListState& list)
        : backend_(backend), ctx_(ctx), list_(list) {}
    void on_command(const gpu::GeCommand& cmd) override {
        g_command_registers[cmd.opcode] = (static_cast<uint32_t>(cmd.opcode) << 24) | cmd.data;
        track_matrix(cmd.opcode, cmd.data);
        backend_.on_command(cmd);
        const auto op = static_cast<gpu::GeCmd>(cmd.opcode);
        if (op == gpu::GeCmd::Finish) {
            list_.finish_token = cmd.data & 0xFFFFu;
        } else if (op == gpu::GeCmd::Signal) {
            const uint32_t behavior = (cmd.data >> 16) & 0xFFu;
            const auto it = g_ge_callbacks.find(list_.callback);
            if (behavior >= 1u && behavior <= 3u && it != g_ge_callbacks.end()) {
                const GeCallbacks cb = it->second;
                call_guest_interrupt(ctx_, cb.signal_func, cmd.data & 0xFFFFu, cb.signal_arg, cmd.addr);
            }
        }
    }
    void on_prim(uint32_t type, uint32_t count, uint32_t vaddr, uint32_t iaddr) override {
        backend_.on_prim(type, count, vaddr, iaddr);
    }
    void on_finish() override { backend_.on_finish(); }
private:
    gpu::GeBackend& backend_;
    CpuContext* ctx_;
    GeListState& list_;
};

void flush_sw_backend_to_vram(CpuContext* ctx, uint32_t prev_written) {
    if (g_active_backend != &g_default_sw_backend || !ctx || !ctx->mem) return;
    if (g_default_sw_backend.pixels_written() <= prev_written) return;
    if (g_default_sw_backend.renders_to_memory()) return; // already in the guest's buffer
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

void run_ge_slice(CpuContext* ctx, int32_t qid) {
    auto it = g_ge_lists.find(qid);
    if (it == g_ge_lists.end() || it->second.status == kListDone || it->second.status == kListCancelled ||
        !ctx || !ctx->mem || !g_active_backend) return;
    auto& st = it->second;
    if (gpu::reached_stall(st.parser.next_pc, st.stall_addr)) {
        st.status = kListStalled;
        return;
    }

    const uint32_t prev_written = g_default_sw_backend.pixels_written();
    auto reader = [mem = ctx->mem](uint32_t addr) { return mem->read_u32(addr); };
    if (g_active_backend == &g_default_sw_backend) {
        g_default_sw_backend.set_memory_reader(reader);
        g_default_sw_backend.set_host_memory([mem = ctx->mem](uint32_t addr, size_t size) -> uint8_t* {
            try {
                return mem->host_ptr(addr, size);
            } catch (const MemoryAccessError&) {
                return nullptr;
            }
        });
    }
    st.status = kListDrawing;
    TrackedGeBackend tracked(*g_active_backend, ctx, st);
    gpu::resume_ge_display_list(st.parser, st.stall_addr, reader, tracked);
    if (st.parser.finished) st.status = kListDone;
    else if (gpu::reached_stall(st.parser.next_pc, st.stall_addr)) st.status = kListStalled;
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX]   GE qid=%d pc->0x%08X finished=%d delta=%u total=%u prims=%u\n",
                     qid, st.parser.next_pc, st.parser.finished ? 1 : 0,
                     g_default_sw_backend.pixels_written() - prev_written,
                     g_default_sw_backend.pixels_written(),
                     g_default_sw_backend.prims_received());
    }
    flush_sw_backend_to_vram(ctx, prev_written);
    if (st.parser.finished) {
        if (const auto cb = g_ge_callbacks.find(st.callback); cb != g_ge_callbacks.end()) {
            const GeCallbacks handlers = cb->second;
            call_guest_interrupt(ctx, handlers.finish_func, st.finish_token, handlers.finish_arg, st.parser.next_pc);
        }
    }
}

// Rendering is synchronous. A stalled list keeps its place until its stall is updated.
void process_ge_queue(CpuContext* ctx) {
    // Signal and finish handlers may queue more lists; the outer call runs them.
    if (g_processing_lists || g_queue_paused) return;
    struct Guard {
        Guard() { g_processing_lists = true; }
        ~Guard() { g_processing_lists = false; }
    } guard;
    while (!g_pending_lists.empty()) {
        const int32_t qid = g_pending_lists.front();
        run_ge_slice(ctx, qid);
        const auto it = g_ge_lists.find(qid);
        if (it != g_ge_lists.end() && it->second.status != kListDone) break;
        g_pending_lists.pop_front();
    }
}

void enqueue_ge_list(CpuContext* ctx, bool at_head) {
    const uint32_t list_addr = ctx->r[4];
    const uint32_t stall_addr = ctx->r[5];
    if (!ctx->mem || !list_addr || (list_addr & 3u) || (stall_addr & 3u)) {
        ctx->r[2] = 0x80000103u;
        return;
    }
    const int32_t qid = g_next_list_id++;
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX] sceGeListEnQueue(qid=%d list=0x%08X, stall=0x%08X)\n",
                     qid, list_addr, stall_addr);
    }
    // Finished lists only matter for a late sceGeListSync; keep the recent ones.
    std::erase_if(g_ge_lists, [qid](const auto& entry) {
        return entry.first < qid - 64 && (entry.second.status == kListDone || entry.second.status == kListCancelled);
    });
    auto& list = g_ge_lists[qid];
    list.callback = static_cast<int32_t>(ctx->r[6]);
    list.parser.next_pc = list_addr;
    list.stall_addr = stall_addr;
    if (at_head && !g_pending_lists.empty()) g_pending_lists.insert(g_pending_lists.begin() + 1, qid);
    else g_pending_lists.push_back(qid);
    process_ge_queue(ctx);
    ctx->r[2] = static_cast<uint32_t>(qid);
    guest_reschedule();
}

void sceGeListEnQueue(CpuContext* ctx) { enqueue_ge_list(ctx, false); }
/// Mode 0 waits for the end, mode 1 only asks. Returns false with an error in $v0.
bool check_sync_mode(CpuContext* ctx, uint32_t mode) {
    ctx->r[2] = mode > 1 ? kInvalidMode : mode == 0 ? guest_wait_error() : 0u;
    if (ctx->r[2] != 0) return false;
    if (mode == 0) process_ge_queue(ctx);
    return true;
}
void sceGeListSync(CpuContext* ctx) {
    const auto it = g_ge_lists.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_ge_lists.end()) { ctx->r[2] = kInvalidId; return; }
    if (!check_sync_mode(ctx, ctx->r[5])) return;
    ctx->r[2] = static_cast<uint32_t>(it->second.status);
}
void sceGeDrawSync(CpuContext* ctx) {
    if (!check_sync_mode(ctx, ctx->r[4])) return;
    ctx->r[2] = g_pending_lists.empty() ? kListDone : g_ge_lists.at(g_pending_lists.front()).status;
}
void sceGeEdramGetAddr(CpuContext* ctx) { ctx->r[2] = VRAM_BASE; }
void sceGeEdramGetSize(CpuContext* ctx) { ctx->r[2] = VRAM_SIZE; }
void sceGeBreak(CpuContext* ctx) {
    const uint32_t reset_queue = ctx->r[4];
    if (reset_queue >= 2) { ctx->r[2] = kInvalidMode; return; }
    if (g_pending_lists.empty() || (!reset_queue && g_queue_paused)) { ctx->r[2] = kAlready; return; }
    if (reset_queue) {
        for (const int32_t id : g_pending_lists) g_ge_lists[id].status = kListCancelled;
        g_pending_lists.clear();
        g_queue_paused = false;
        ctx->r[2] = 0;
        return;
    }
    g_queue_paused = true;
    ctx->r[2] = static_cast<uint32_t>(g_pending_lists.front());
}
void sceGeContinue(CpuContext* ctx) {
    ctx->r[2] = 0;
    if (g_pending_lists.empty()) { g_queue_paused = false; return; }
    if (!g_queue_paused) { ctx->r[2] = kAlready; return; }
    g_queue_paused = false;
    process_ge_queue(ctx);
    ctx->r[2] = 0;
}
void sceGeGetListIdList(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], size = ctx->r[5], total = ctx->r[6];
    uint32_t stored = 0;
    for (const int32_t id : g_pending_lists) {
        if (!out || stored >= size) break;
        ctx->mem->write_u32(out + stored++ * 4u, static_cast<uint32_t>(id));
    }
    if (total) ctx->mem->write_u32(total, static_cast<uint32_t>(g_pending_lists.size()));
    ctx->r[2] = stored;
}
void sceGePutBreakpoint(CpuContext* ctx) {
    const uint32_t list = ctx->r[4], size = ctx->r[5];
    if (static_cast<int32_t>(size) > 8) { ctx->r[2] = 0x80000104u; return; }
    g_breakpoints.clear();
    for (uint32_t i = 0; i < size && list; ++i)
        g_breakpoints.push_back({ctx->mem->read_u32(list + i * 8u) & ~3u, ctx->mem->read_u32(list + i * 8u + 4u)});
    ctx->r[2] = 0;
}
void sceGeGetBreakpoint(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], size = ctx->r[5], total = ctx->r[6];
    uint32_t stored = 0;
    for (const auto& bp : g_breakpoints) {
        if (!out || stored >= size) break;
        ctx->mem->write_u32(out + stored * 8u, bp.addr);
        ctx->mem->write_u32(out + stored * 8u + 4u, bp.count);
        ++stored;
    }
    if (total) ctx->mem->write_u32(total, static_cast<uint32_t>(g_breakpoints.size()));
    ctx->r[2] = stored;
}
void sceGeListUpdateStallAddr(CpuContext* ctx) {
    const int32_t qid = static_cast<int32_t>(ctx->r[4]);
    const uint32_t stall = ctx->r[5];
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX] sceGeListUpdateStallAddr(qid=%d, stall=0x%08X)\n", qid, stall);
    }
    auto it = g_ge_lists.find(qid);
    if (it == g_ge_lists.end() || it->second.status == kListDone || it->second.status == kListCancelled) {
        ctx->r[2] = kInvalidId; return;
    }
    if (stall & 3u) { ctx->r[2] = 0x80000103u; return; }
    it->second.stall_addr = stall;
    process_ge_queue(ctx);
    ctx->r[2] = 0;
    guest_reschedule();
}
void sceGeSetCallback(CpuContext* ctx) {
    const uint32_t data = ctx->r[4];
    if (!ctx->mem || !data || (data & 3u)) { ctx->r[2] = 0x80000103u; return; }
    GeCallbacks cb;
    try {
        cb.signal_func = ctx->mem->read_u32(data);
        cb.signal_arg = ctx->mem->read_u32(data + 4);
        cb.finish_func = ctx->mem->read_u32(data + 8);
        cb.finish_arg = ctx->mem->read_u32(data + 12);
    } catch (const MemoryAccessError&) {
        ctx->r[2] = 0x80000103u;
        return;
    }
    const int32_t id = g_next_callback_id++;
    g_ge_callbacks[id] = cb;
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceGeUnsetCallback(CpuContext* ctx) {
    ctx->r[2] = g_ge_callbacks.erase(static_cast<int32_t>(ctx->r[4])) ? 0u : kInvalidId;
}
void sceGeGetCmd(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] < g_command_registers.size() ? g_command_registers[ctx->r[4]] : 0;
}
void sceGeGetMtx(CpuContext* ctx) {
    const uint32_t id = ctx->r[4], out = ctx->r[5];
    if (id >= kMtxCount) { ctx->r[2] = 0x80000102u; return; } // invalid index
    if (!ctx->mem || !out) { ctx->r[2] = 0x80000103u; return; }
    for (uint32_t i = 0; i < (id == kMtxProjection ? 16u : 12u); ++i) ctx->mem->write_u32(out + i * 4u, g_matrices[id][i]);
    ctx->r[2] = 0;
}
void sceGeListDeQueue(CpuContext* ctx) {
    const int32_t qid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_ge_lists.find(qid);
    if (it == g_ge_lists.end() || it->second.status == kListDone || it->second.status == kListCancelled) {
        ctx->r[2] = kInvalidId; return;
    }
    g_pending_lists.erase(std::remove(g_pending_lists.begin(), g_pending_lists.end(), qid), g_pending_lists.end());
    it->second.status = kListCancelled;
    process_ge_queue(ctx);
    ctx->r[2] = 0;
}
// Save the modeled command register bank in the first 256 words of the
// opaque 512-word PSP context. Reserved words are zero on save.
void ge_context(CpuContext* ctx, bool restore) {
    ctx->r[2] = 0x80000103u;
    if (!ctx->mem || !ctx->r[4] || (ctx->r[4] & 3u))
        return;
    try {
        const auto base = ctx->r[4];
        (void)ctx->mem->host_ptr(base, 512 * 4);
        for (uint32_t i = 0; i < g_command_registers.size(); ++i) {
            if (restore)
                g_command_registers[i] = ctx->mem->read_u32(base + i * 4);
            else
                ctx->mem->write_u32(base + i * 4, g_command_registers[i]);
        }
        if (!restore)
            for (uint32_t i = 256; i < 512; ++i)
                ctx->mem->write_u32(base + i * 4, 0);
        ctx->r[2] = 0;
    } catch (const MemoryAccessError&) {
        return;
    }
}
void sceGeSaveContext(CpuContext* ctx) {
    ge_context(ctx, false);
}
void sceGeRestoreContext(CpuContext* ctx) {
    ge_context(ctx, true);
}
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
void sceGeListEnQueueHead(CpuContext* ctx) { enqueue_ge_list(ctx, true); }

} // namespace

void update_ge_callback(int32_t id, uint32_t signal_func, uint32_t finish_func) {
    if (const auto it = g_ge_callbacks.find(id); it != g_ge_callbacks.end()) {
        it->second.signal_func = signal_func;
        it->second.finish_func = finish_func;
    }
}

void set_ge_backend(gpu::GeBackend* backend) {
    g_active_backend = backend ? backend : &g_default_sw_backend;
}

gpu::SoftwareGeBackend& default_ge_backend() { return g_default_sw_backend; }

void register_sce_ge(nid::NidRegistry& reg) {
    reg.register_handler("sceGe_driver", 0x9ACFF59Du, "sceGeGetListIdList", &sceGeGetListIdList);
    reg.register_handler("sceGe_driver", 0xAEC21518u, "sceGePutBreakpoint", &sceGePutBreakpoint);
    reg.register_handler("sceGe_driver", 0x7B481502u, "sceGeGetBreakpoint", &sceGeGetBreakpoint);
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

void register_sce_ge_driver_exports(nid::NidRegistry& reg) {
    // Kernel driver NIDs from PSPSDK's src/ge/sceGe_driver.S. These differ
    // from the user library's name hashes and from other firmware aliases.
    struct DriverExport { uint32_t nid; const char* name; nid::NidHandler handler; };
    const DriverExport exports[] = {
        {0x1F6752ADu, "sceGeEdramGetSize", &sceGeEdramGetSize},
        {0xE47E40E4u, "sceGeEdramGetAddr", &sceGeEdramGetAddr},
        {0xB77905EAu, "sceGeEdramSetAddrTranslation", &sceGeEdramSetAddrTranslation},
        {0xDC93CFEFu, "sceGeGetCmd", &sceGeGetCmd},
        {0xAB49E76Au, "sceGeListEnQueue", &sceGeListEnQueue},
        {0x1C0D95A6u, "sceGeListEnQueueHead", &sceGeListEnQueueHead},
        {0x5FB86AB0u, "sceGeListDeQueue", &sceGeListDeQueue},
        {0xE0D68148u, "sceGeListUpdateStallAddr", &sceGeListUpdateStallAddr},
        {0x03444EB4u, "sceGeListSync", &sceGeListSync},
        {0xB287BD61u, "sceGeDrawSync", &sceGeDrawSync},
    };
    for (const auto& entry : exports)
        reg.register_handler("sceGe_driver", entry.nid, entry.name, entry.handler, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceGe_driver", "sceGeDrawSync", &sceGeDrawSync,
                          {0x28F51074u, 0x58624E06u, 0xAC348640u, 0xBAB91657u, 0xD194EB8Cu,
                           0xDDB5D956u, 0xF490E8A0u, 0xFF66B09Au});
    reg.register_variants("sceGe_driver", "sceGeEdramGetAddr", &sceGeEdramGetAddr,
                          {0x0A9D78C5u, 0x3AC43ABDu, 0x40F72852u, 0x67A1FAB5u, 0x6F13CB16u,
                           0x84DF53A6u, 0x9919BBE3u, 0xC812D69Eu});
    reg.register_variants("sceGe_driver", "sceGeEdramGetSize", &sceGeEdramGetSize,
                          {0x5731D2C6u, 0x6663F1BDu, 0x670F15EDu, 0x8B2CE4CEu, 0xA2A7CB01u,
                           0xBA035FC8u, 0xF489E74Bu, 0xF5423CAAu});
    reg.register_variants("sceGe_driver", "sceGeEdramSetAddrTranslation",
                          &sceGeEdramSetAddrTranslation,
                          {0x60D5FA09u, 0x658A68F7u, 0x8F1E3AF7u, 0xAE983AF9u, 0xB97713A6u,
                           0xD6CCE983u, 0xD8E03A2Bu, 0xFF6E98FAu});
    reg.register_variants("sceGe_driver", "sceGeGetCmd", &sceGeGetCmd,
                          {0x2B37561Eu, 0x5D9A4FD0u, 0x69C787E1u, 0xA984777Cu, 0xAF86B4AEu,
                           0xC9C4D13Cu, 0xEA35519Fu, 0xED34CF92u});
    reg.register_variants("sceGe_driver", "sceGeListDeQueue", &sceGeListDeQueue,
                          {0x0BC8BCEDu, 0x33875173u, 0x70959D25u, 0x7845ABFCu, 0xB7B12709u,
                           0xCA1CAC6Fu, 0xED59B402u, 0xF5A03D9Bu});
    reg.register_variants("sceGe_driver", "sceGeListEnQueue", &sceGeListEnQueue,
                          {0x0C9C3686u, 0x10F91FD0u, 0x1F9C7FE1u, 0x4659CC7Cu, 0x7E2381D2u,
                           0x917EBCB4u, 0xD8A53104u, 0xDC09D302u});
    reg.register_variants("sceGe_driver", "sceGeListEnQueueHead", &sceGeListEnQueueHead,
                          {0x362B73C5u, 0x5511452Eu, 0x910228B9u, 0x9CBD5F11u, 0xBB302D0Bu,
                           0xC49D0BA4u, 0xD2BF1F07u, 0xEB355BCEu});
    reg.register_variants("sceGe_driver", "sceGeListSync", &sceGeListSync,
                          {0x0086946Eu, 0x23E9F5FAu, 0x264E8BEDu, 0x6849A0B0u, 0x7008C80Cu,
                           0xA402A161u, 0xCACD154Eu, 0xFEEC36F7u});
    reg.register_variants("sceGe_driver", "sceGeListUpdateStallAddr", &sceGeListUpdateStallAddr,
                          {0x2FA58122u, 0x56509208u, 0x65FA79F8u, 0x862248FDu, 0xB267CB88u,
                           0xB808FF1Fu, 0xC545B81Eu, 0xEF1B48C6u});
    reg.register_variants("sceGe_driver", "sceGeRestoreContext", &sceGeRestoreContext,
                          {0x4129CE0Eu, 0x5289FB40u, 0x76C850F0u, 0x87A22519u, 0x98FD5CA9u,
                           0xA946F63Bu, 0xB4E22A53u, 0xB988F615u});
    reg.register_variants("sceGe_driver", "sceGeSaveContext", &sceGeSaveContext,
                          {0x04B53579u, 0x0A8DDCC0u, 0x19D5EC6Eu, 0x36585054u, 0x791D06F8u,
                           0x882C0F2Au, 0xA7254F4Fu, 0xB866B7F4u});
}

} // namespace anypsp::prx
