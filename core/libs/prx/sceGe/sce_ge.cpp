#include "libs/prx/sceGe/sce_ge.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "gpu/ge_parser.hpp"
#include "gpu/shape_drawer.hpp"
#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/run_report.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

enum class ListState { None, Queued, Running, Paused, Completed };

struct GeList {
    ListState state = ListState::None;
    uint32_t serial = 0; // tells apart the lists that used this slot
    uint32_t start = 0;  // where it begins, or where sceGeBreak stopped it
    uint32_t stall = 0;
    int32_t callback = 0;
    uint32_t context = 0; // PspGeContext to save before the list and restore after it
    uint32_t stacks = 0;
    uint32_t stack_count = 0;
    bool started = false;
    bool pause_requested = false; // a PAUSE signal, which takes effect at the next FINISH
    uint32_t pause_value = 0;
    gpu::GeParserState position; // while the GE does not work on it
    bool position_interrupt = false;
    uint32_t completions = 0; // of the slot, for threads in sceGeListSync
};

// Handlers registered through sceGeSetCallback (PspGeCallbackData).
struct GeCallbacks {
    uint32_t signal_func = 0;
    uint32_t signal_arg = 0;
    uint32_t finish_func = 0;
    uint32_t finish_arg = 0;
};

// What sceGeListSync and sceGeDrawSync report.
constexpr uint32_t kSyncDone = 0;
constexpr uint32_t kSyncQueued = 1;
constexpr uint32_t kSyncDrawing = 2;
constexpr uint32_t kSyncStalled = 3;
constexpr uint32_t kSyncPaused = 4;

constexpr uint32_t kInvalidId = 0x80000100u;
constexpr uint32_t kInvalidValue = 0x800001feu;
constexpr uint32_t kAlready = 0x80000020u;
constexpr uint32_t kBusy = 0x80000021u;
constexpr uint32_t kOutOfMemory = 0x80000022u;
constexpr uint32_t kPrivilegeRequired = 0x80000023u;
constexpr uint32_t kInvalidIndex = 0x80000102u;
constexpr uint32_t kInvalidPointer = 0x80000103u;
constexpr uint32_t kInvalidSize = 0x80000104u;
constexpr uint32_t kInvalidMode = 0x80000107u;
constexpr uint32_t kFailed = 0xFFFFFFFFu;

// Programs for a newer SDK get stricter checks, and handlers that learn the list position.
constexpr uint32_t kSdkStrictQueue = 0x02000000u;
constexpr uint32_t kSdkOldSignals = 0x02000010u; // the last one with the old handlers
bool old_signals() { return compiled_sdk_version() <= kSdkOldSignals; }

gpu::SoftwareGeBackend g_default_sw_backend(480, 272);
gpu::GeBackend* g_active_backend = &g_default_sw_backend;

/// The GE itself. Its registers survive from one list to the next.
struct GeHardware {
    gpu::GeParserState parser;
    uint32_t position = 0; // address of the next command, 0 after a break
    uint32_t stall = 0;
    bool running = false;    // also while it waits at the stall address
    bool interrupt = false;  // stopped at a signal or the end of a list
    bool unfinished = false; // there is more to draw at the next opportunity, see run_ge()
    bool waits_for_program = false; // a list that goes round in circles
    uint32_t commands = 0;   // of this stretch of work
    double begin = 0.0;      // and its time
    double needed = 0.0;
    uint32_t thread = 0;     // the one that hands over work, and its priority
    int32_t priority = 0;
    uint64_t pause_until = 0;
    // Drawing is done at once, but the program learns of it when a PSP would be done. As in host_now_us().
    double busy_until = 0.0;
    double interrupt_time = 0.0;
};
GeHardware g_ge;

constexpr size_t kListCount = 64;
constexpr uint32_t kDefaultStacks = 32;
constexpr uint32_t kMaxStacks = 256;
std::array<GeList, kListCount> g_lists{};
std::deque<int32_t> g_queue; // the first one is on the GE
std::deque<int32_t> g_free_lists;
uint32_t g_list_serial = 0;
uint32_t g_queue_drained = 0; // times the last list has ended, for threads in sceGeDrawSync
bool g_handling_interrupt = false;
double g_unwaited_work = 0.0; // microseconds that the GE of a PSP needed since a thread last waited for it

int32_t list_id(int32_t slot) { return slot + 1; }

GeList* find_list(uint32_t id) {
    if (id - 1u >= kListCount || g_lists[id - 1u].state == ListState::None) return nullptr;
    return &g_lists[id - 1u];
}

void free_all_lists() {
    g_queue.clear();
    g_free_lists.clear();
    for (size_t i = 0; i < kListCount; ++i) {
        g_lists[i].state = ListState::None;
        g_free_lists.push_back(static_cast<int32_t>(i));
    }
}

/// The GE has nothing to do any more. Its registers stay.
void stop_ge() {
    g_ge.running = g_ge.interrupt = g_ge.unfinished = g_ge.waits_for_program = false;
    g_ge.position = g_ge.stall = 0;
    g_ge.busy_until = g_ge.interrupt_time = 0.0;
}

/// A call to the PSP's system takes some time, in which short lists end: recordings show those done as soon as the
/// call returns. How much was not measured, only that a list with every command once (counted as 4 to 7 us) is done by then and 256 vertices of a
/// bounding box (9 us) are not.
constexpr double kCallTime = 7.0;

/// A signal or the end of a list that the GE of a PSP has reached by now.
bool interrupt_is_due() {
    return g_ge.interrupt &&
           (!guest_runtime_active() || static_cast<double>(host_now_us()) + kCallTime >= g_ge.interrupt_time);
}

/// True while the GE has a list to work on, be it that it waits for more commands.
bool ge_is_busy() { return g_ge.running || (g_ge.interrupt && !interrupt_is_due()); }

std::unordered_map<int32_t, GeCallbacks> g_ge_callbacks;
int32_t g_next_callback_id = 0;
std::array<uint32_t, 256> g_command_registers{};

// Matrix contents as the GE keeps them: 24-bit floats, in the order of the
// sceGeGetMtx indices (8 bones, world, view, projection, texture generation).
constexpr uint32_t kMtxWorld = 8, kMtxView = 9, kMtxProjection = 10, kMtxTexGen = 11, kMtxCount = 12;
std::array<std::array<uint32_t, 16>, kMtxCount> g_matrices{};

uint32_t g_matrix_position[5]{}; // bone, world, view, projection, texture generation

void track_matrix(uint32_t opcode, uint32_t data) {
    uint32_t bank;
    switch (opcode & ~1u) {
    case 0x2A: bank = 0; break;
    case 0x3A: bank = 1; break;
    case 0x3C: bank = 2; break;
    case 0x3E: bank = 3; break;
    case 0x40: bank = 4; break;
    default: return;
    }
    if ((opcode & 1u) == 0) { g_matrix_position[bank] = data & 0x7Fu; return; }
    const uint32_t at = g_matrix_position[bank]++;
    const uint32_t size = bank == 3 ? 16u : 12u;
    if (bank == 0) {
        if (at < 96) g_matrices[at / 12][at % 12] = data;
    } else if ((at & 15u) < size) {
        g_matrices[kMtxWorld + bank - 1][at & 15u] = data;
    }
}

struct GeBreakpoint { uint32_t addr, count; };
std::vector<GeBreakpoint> g_breakpoints; // kept for the debugger interface; lists do not stop at them

/// Commands that the renderer does not carry out: 0x25 smooths edges, 0x26 leaves out patches that
/// face away, and the meaning of the others is not documented.
bool is_ignored_command(uint8_t opcode) {
    switch (opcode) {
    case 0x03: case 0x0D: case 0x25: case 0x26: case 0x29: case 0x34: case 0x35: case 0x39: case 0x4E:
    case 0x4F: case 0x52: case 0x59: case 0x5A: case 0xB6: case 0xB7: case 0xCC: case 0xD1: case 0xED:
    case 0xEF: case 0xFA: case 0xFB: case 0xFC: case 0xFD: case 0xFE: return true;
    default: return false;
    }
}

class TrackedGeBackend final : public gpu::GeBackend {
public:
    explicit TrackedGeBackend(gpu::GeBackend& backend) : backend_(backend) {}
    void on_command(const gpu::GeCommand& cmd) override {
        g_command_registers[cmd.opcode] = (static_cast<uint32_t>(cmd.opcode) << 24) | cmd.data;
        track_matrix(cmd.opcode, cmd.data);
        // Programs set all registers to 0 at their start, which asks for nothing.
        if (cmd.data != 0u && is_ignored_command(cmd.opcode)) count_ignored_ge_command(cmd.opcode);
        backend_.on_command(cmd);
    }
    void on_prim(uint32_t type, uint32_t count, uint32_t vaddr, uint32_t iaddr) override {
        backend_.on_prim(type, count, vaddr, iaddr);
    }
    void on_curve(bool spline, uint32_t data, uint32_t vaddr, uint32_t iaddr) override {
        backend_.on_curve(spline, data, vaddr, iaddr);
    }
    bool on_bounding_box(uint32_t count, uint32_t vaddr, uint32_t iaddr) override {
        return backend_.on_bounding_box(count, vaddr, iaddr);
    }
    void on_finish() override { backend_.on_finish(); }
    void flush() override { backend_.flush(); }
private:
    gpu::GeBackend& backend_;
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

/// True when the GE has nothing left to do before the stall address of `list`.
bool at_stall(const GeList& list) {
    if (g_ge.interrupt) return false; // it has passed the last command
    return g_ge.position == 0 ? list.stall == 0 : gpu::reached_stall(g_ge.position, list.stall);
}

/// Works out when a PSP would be done with what the GE has just done.
void count_ge_time() {
    g_ge.needed += g_default_sw_backend.take_time() / 1000.0 * (333.0 / static_cast<double>(pll_clock_mhz()));
    if (g_ge.waits_for_program) { // which does not make the GE late
        g_ge.busy_until = static_cast<double>(host_now_us());
        return;
    }
    if (g_ge.unfinished) return;
    const double begin = g_ge.begin, needed = g_ge.needed;
    g_ge.busy_until = std::max(begin, g_ge.busy_until) + needed;
    g_unwaited_work += needed;
    // The end of a list is announced when everything is drawn, but a signal when it is read. The GE
    // reads up to this far ahead (measured by PSPBench at 333 MHz).
    constexpr double kReadsAhead = 1350.0;
    g_ge.interrupt_time = g_ge.parser.signaled ? std::max(begin, g_ge.busy_until - kReadsAhead) : g_ge.busy_until;
}

/// Lets the GE work until it stalls or needs the CPU. The GE of a PSP works beside the processor, here it
/// takes the time of the program. So a long list is drawn in turns: see may_draw() for whose. Threads that
/// play sound often have less than 6 ms.
void run_ge(CpuContext* ctx) {
    if (!g_ge.running || g_ge.interrupt || !ctx || !ctx->mem || !g_active_backend) return;
    // More than any list for one picture. Only a list that waits for the program in a loop gets there.
    constexpr uint32_t kMostCommands = 1u << 22, kMoreCommands = 1u << 14, kAtOnce = 32;
    constexpr uint64_t kTurn = 400; // microseconds
    const uint64_t begin = host_now_us();
    if (!g_ge.unfinished || g_ge.waits_for_program) {
        g_ge.begin = static_cast<double>(begin);
        g_ge.needed = 0.0;
        g_ge.commands = 0;
    }
    const uint32_t prev_written = g_default_sw_backend.pixels_written();
    auto reader = [mem = ctx->mem](uint32_t addr) { return mem->read_u32(addr); };
    if (g_active_backend == &g_default_sw_backend) {
        static const GuestMemory* memory = nullptr;
        static uint32_t data_version = 0;
        static const bool chosen = std::getenv("ANYPSP_DRAW") != nullptr;
        if (chosen && !memory) draw_with_graphics_card(false);
        g_default_sw_backend.set_deferred(true);
        g_default_sw_backend.set_depth_block(ctx->mem->vram_mirror_block());
        g_default_sw_backend.set_depth_width(ctx->mem->vram_translation());
        if (std::exchange(memory, ctx->mem) != ctx->mem) {
            g_default_sw_backend.set_memory_reader(reader);
            g_default_sw_backend.set_host_memory(
                [mem = ctx->mem](uint32_t addr, size_t size) { return mem->device_ptr_if_there(addr, size); });
        }
        const uint32_t version = ctx->mem->data_version();
        g_default_sw_backend.check_textures(std::exchange(data_version, version) != version);
    }
    TrackedGeBackend tracked(*g_active_backend);
    gpu::GeParserState& parser = g_ge.parser;
    parser.stop_at_signals = true;
    const uint32_t most = g_ge.waits_for_program ? kMoreCommands : kMostCommands;
    bool more = true;
    do {
        gpu::resume_ge_display_list(parser, g_ge.stall, reader, tracked, kAtOnce);
        g_ge.commands += kAtOnce;
        more = !parser.finished && !parser.signaled && !gpu::reached_stall(parser.next_pc, g_ge.stall);
    } while (more && g_ge.commands < most && (!guest_runtime_active() || host_now_us() < begin + kTurn));
    // Most programs hand over every shape on its own. They are only drawn when the list is over or
    // when somebody looks at video memory.
    const bool can_wait = g_active_backend == &g_default_sw_backend && g_default_sw_backend.renders_to_memory();
    if (!can_wait) tracked.flush();
    else if (g_default_sw_backend.is_waiting()) {
        ctx->mem->set_video_memory_pending([] { g_default_sw_backend.flush(); });
    } else {
        g_default_sw_backend.flush(); // only tells the card that programs may write now
    }
    g_ge.position = parser.next_pc;
    g_ge.interrupt = parser.finished || parser.signaled;
    g_ge.running = !g_ge.interrupt;
    g_ge.unfinished = more;
    g_ge.waits_for_program = more && (g_ge.waits_for_program || g_ge.commands >= most);
    count_ge_time();
    const uint64_t end = host_now_us();
    g_ge.pause_until = end + (end - begin);
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX]   GE pc->0x%08X finished=%d signal=%d delta=%u total=%u prims=%u\n",
                     parser.next_pc, parser.finished ? 1 : 0, parser.signaled ? 1 : 0,
                     g_default_sw_backend.pixels_written() - prev_written,
                     g_default_sw_backend.pixels_written(),
                     g_default_sw_backend.prims_received());
    }
    flush_sw_backend_to_vram(ctx, prev_written);
}

// PspGeContext, as far as it is known: words 5 to 7 hold the vertex, index and offset addresses,
// and the state commands follow from word 17 on. Here the matrices come after those, each as its
// position command and its data.
constexpr uint32_t kContextAddresses = 5, kContextCommands = 17;
constexpr std::pair<uint32_t, uint32_t> kStateCommands[] = {
    {0x00, 0x02}, {0x10, 0x10}, {0x12, 0x28}, {0x2C, 0x33}, {0x36, 0x38}, {0x42, 0x4D}, {0x50, 0x51},
    {0x53, 0x58}, {0x5B, 0xB5}, {0xB8, 0xC3}, {0xC5, 0xD0}, {0xD2, 0xE9}, {0xEB, 0xEC}, {0xEE, 0xEE},
    {0xF0, 0xF6}, {0xF8, 0xF9},
};
struct MatrixBank { uint32_t command, first, count, size; };
constexpr MatrixBank kMatrixBanks[] = {
    {0x2A, 0, 8, 12}, {0x3A, kMtxWorld, 1, 12}, {0x3C, kMtxView, 1, 12}, {0x3E, kMtxProjection, 1, 16},
    {0x40, kMtxTexGen, 1, 12},
};

bool save_context(CpuContext* ctx, uint32_t address) {
    std::vector<uint32_t> words(kContextCommands, 0u);
    words[kContextAddresses] = g_ge.parser.vaddr;
    words[kContextAddresses + 1] = g_ge.parser.iaddr;
    words[kContextAddresses + 2] = g_ge.parser.offset_addr;
    const auto add = [&](uint32_t command) {
        words.push_back((command << 24) | (g_command_registers[command] & 0x00FFFFFFu));
    };
    for (const auto& [first, last] : kStateCommands)
        for (uint32_t command = first; command <= last; ++command) add(command);
    for (const MatrixBank& bank : kMatrixBanks) {
        add(bank.command);
        for (uint32_t i = 0; i < bank.count * bank.size; ++i)
            words.push_back(((bank.command + 1u) << 24) | g_matrices[bank.first + i / bank.size][i % bank.size]);
    }
    try {
        ctx->mem->write_block(address, words.data(), words.size() * 4u);
    } catch (const MemoryAccessError&) {
        return false;
    }
    return true;
}

bool restore_context(CpuContext* ctx, uint32_t address) {
    uint32_t size = kContextCommands;
    for (const auto& [first, last] : kStateCommands) size += last - first + 1u;
    const uint32_t matrices = size;
    for (const MatrixBank& bank : kMatrixBanks) size += 1u + bank.count * bank.size;
    std::vector<uint32_t> saved(size);
    try {
        ctx->mem->read_block(address, saved.data(), saved.size() * 4u);
    } catch (const MemoryAccessError&) {
        return false;
    }
    // Sending the commands again sets every copy of the state.
    std::vector<uint32_t> commands(saved.begin() + kContextCommands, saved.begin() + matrices);
    for (uint32_t at = matrices; const MatrixBank& bank : kMatrixBanks) {
        const uint32_t count = bank.count * bank.size;
        commands.push_back(bank.command << 24);
        commands.insert(commands.end(), saved.begin() + at + 1u, saved.begin() + at + 1u + count);
        commands.push_back(saved[at]);
        at += 1u + count;
    }
    constexpr uint32_t kStart = 0x100u; // any address but 0, which means no stall
    TrackedGeBackend tracked(*g_active_backend);
    gpu::GeParserState parser = g_ge.parser;
    parser.next_pc = kStart;
    parser.finished = false;
    gpu::resume_ge_display_list(parser, kStart + static_cast<uint32_t>(commands.size()) * 4u,
                                [&](uint32_t at) { return commands[(at - kStart) / 4u]; }, tracked);
    g_default_sw_backend.take_time(); // the driver did this, not the list
    parser.next_pc = g_ge.parser.next_pc;
    parser.finished = g_ge.parser.finished;
    parser.vaddr = saved[kContextAddresses];
    parser.iaddr = saved[kContextAddresses + 1];
    parser.offset_addr = saved[kContextAddresses + 2];
    g_ge.parser = std::move(parser);
    return true;
}

/// Puts the first list of the queue on the GE, from its start or from where it was paused.
void start_list(CpuContext* ctx, GeList& list) {
    list.state = ListState::Running;
    gpu::GeParserState& parser = g_ge.parser;
    if (!list.started) {
        list.started = true;
        if (list.context != 0) save_context(ctx, list.context);
        parser.next_pc = list.start;
        parser.offset_addr = 0;
        parser.call_stack.clear();
        parser.signal_stack.clear();
        parser.max_signal_calls = list.stacks != 0 ? list.stack_count : kDefaultStacks;
        parser.signal = {};
        parser.signaled = parser.finished = parser.skip_finish = false;
        g_ge.interrupt = false;
    } else {
        const gpu::GeParserState& from = list.position;
        parser.next_pc = from.next_pc;
        parser.base_addr = from.base_addr;
        parser.offset_addr = from.offset_addr;
        parser.call_stack = from.call_stack;
        parser.signal_stack = from.signal_stack;
        parser.max_signal_calls = from.max_signal_calls;
        parser.signal = from.signal;
        parser.cpu_signal = from.cpu_signal;
        parser.signaled = from.signaled;
        parser.finished = from.finished;
        parser.skip_finish = from.skip_finish;
        parser.finish_token = from.finish_token;
        g_ge.interrupt = list.position_interrupt;
    }
    g_ge.position = parser.next_pc;
    g_ge.stall = list.stall;
    g_ge.unfinished = g_ge.waits_for_program = false;
    g_ge.running = !g_ge.interrupt;
    run_ge(ctx);
}

/// Keeps where the GE stands in a list that will be continued.
void pause_list(GeList& list) {
    list.state = ListState::Paused;
    list.position = g_ge.parser;
    list.position_interrupt = g_ge.interrupt;
}

/// Remembers which thread draws.
void note_drawing_thread() {
    if (!guest_runtime_active() || guest_in_interrupt()) return;
    g_ge.thread = current_thread_id();
    g_ge.priority = current_thread_priority();
}

void enqueue_ge_list(CpuContext* ctx, bool at_head) {
    note_drawing_thread();
    const uint32_t start = ctx->r[4], stall = ctx->r[5], args = ctx->r[7];
    if (!ctx->mem || !start || ((start | stall | args) & 3u)) { ctx->r[2] = kInvalidPointer; return; }
    GeList list;
    list.start = start;
    list.stall = stall;
    list.callback = static_cast<int32_t>(ctx->r[6]);
    if (args != 0) {
        // PspGeListArgs: size, context and, with 16 bytes or more, the stack for calls through signals.
        try {
            const uint32_t size = ctx->mem->read_u32(args);
            list.context = ctx->mem->read_u32(args + 4u);
            if (size >= 16u) {
                list.stack_count = ctx->mem->read_u32(args + 8u);
                list.stacks = ctx->mem->read_u32(args + 12u);
            }
        } catch (const MemoryAccessError&) {
            ctx->r[2] = kInvalidPointer;
            return;
        }
        if (list.stack_count >= kMaxStacks) { ctx->r[2] = kInvalidSize; return; }
        if (list.context & 3u) { ctx->r[2] = kInvalidPointer; return; }
    }
    if (compiled_sdk_version() >= kSdkStrictQueue) {
        for (const int32_t slot : g_queue) {
            const GeList& other = g_lists[slot];
            const bool same_start = ((other.start ^ start) & 0x0FFFFFFFu) == 0;
            const bool same_stack = other.started && list.stacks != 0 && other.stacks == list.stacks;
            if (same_start || same_stack) { ctx->r[2] = kBusy; return; }
        }
    }
    if (g_queue.empty() && g_free_lists.empty()) free_all_lists(); // the first call
    if (g_free_lists.empty()) { ctx->r[2] = kOutOfMemory; return; }
    if (at_head && !g_queue.empty() && (g_lists[g_queue.front()].state != ListState::Paused || ge_is_busy())) {
        ctx->r[2] = kInvalidValue; // only a paused list lets another one pass
        return;
    }
    const int32_t slot = g_free_lists.front();
    g_free_lists.pop_front();
    GeList& queued = g_lists[slot];
    list.serial = ++g_list_serial;
    list.completions = queued.completions;
    queued = std::move(list);
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX] sceGeListEnQueue(qid=%d list=0x%08X, stall=0x%08X)\n",
                     list_id(slot), start, stall);
    }
    if (at_head) {
        // It waits for sceGeContinue in place of the list that was paused.
        if (!g_queue.empty()) g_lists[g_queue.front()].state = ListState::Queued;
        queued.state = ListState::Paused;
        g_queue.push_front(slot);
    } else {
        queued.state = ListState::Queued;
        g_queue.push_back(slot);
        if (g_queue.size() == 1) start_list(ctx, queued);
    }
    run_ge_interrupts(ctx);
    ctx->r[2] = static_cast<uint32_t>(list_id(slot));
    guest_reschedule();
}

void sceGeListEnQueue(CpuContext* ctx) { enqueue_ge_list(ctx, false); }

uint32_t list_status(const GeList& list) {
    switch (list.state) {
    case ListState::Queued: return list.started ? kSyncPaused : kSyncQueued;
    case ListState::Running: return at_stall(list) ? kSyncStalled : kSyncDrawing;
    case ListState::Paused: return kSyncPaused;
    case ListState::Completed: return kSyncDone;
    default: return kInvalidId;
    }
}

uint32_t queue_status() {
    for (const int32_t slot : g_queue) {
        const GeList& list = g_lists[slot];
        if (list.state != ListState::Completed) return at_stall(list) ? kSyncStalled : kSyncDrawing;
    }
    return kSyncDone;
}

/// Continues a list that needs more than one turn.
void poll_ge(CpuContext* ctx) {
    if (g_ge.unfinished) run_ge(ctx);
    run_ge_interrupts(ctx);
}

// Waiting threads take part in the end of a list, even if sceGeBreak removes theirs before.
// $a0 is the queue of guest_wait_for: threads in sceGeDrawSync are served first.
constexpr uint32_t kDrawWaiters = 0xFFFFFFFEu, kListWaiters = 0xFFFFFFFFu;
void draw_wait_try(CpuContext* ctx) {
    ctx->r[2] = g_queue_drained == ctx->r[5] ? kGuestWouldBlock : 0u;
}
void list_wait_try(CpuContext* ctx) {
    ctx->r[2] = g_lists[ctx->r[6]].completions == ctx->r[5] ? kGuestWouldBlock : 0u;
}

/// A program that waits for work of the GE gives other threads a turn. On this computer the work may be over by
/// then, because the program took longer to get here than on a PSP.
void wait_for_work(CpuContext* ctx) {
    constexpr uint64_t kTurn = 20;
    if (std::exchange(g_unwaited_work, 0.0) > kCallTime && guest_runtime_active())
        guest_wait_until(ctx, host_now_us() + kTurn);
}

void sceGeListSync(CpuContext* ctx) {
    const uint32_t mode = ctx->r[5];
    poll_ge(ctx);
    const GeList* list = find_list(ctx->r[4]);
    if (!list) { ctx->r[2] = kInvalidId; return; }
    if (mode > 1) { ctx->r[2] = kInvalidMode; return; }
    if (mode == 0) {
        if (const uint32_t error = guest_wait_error()) { ctx->r[2] = error; return; }
        if (list->state != ListState::Completed && guest_runtime_active()) {
            g_unwaited_work = 0.0;
            ctx->r[4] = kListWaiters;
            ctx->r[5] = list->completions;
            ctx->r[6] = static_cast<uint32_t>(list - g_lists.data());
            guest_wait_for(ctx, &list_wait_try);
            return;
        }
        wait_for_work(ctx);
        ctx->r[2] = kSyncDone;
        if (guest_runtime_active()) return;
    }
    ctx->r[2] = list_status(*list);
}

void sceGeDrawSync(CpuContext* ctx) {
    note_drawing_thread();
    const uint32_t mode = ctx->r[4];
    poll_ge(ctx);
    if (mode > 1) { ctx->r[2] = kInvalidMode; return; }
    if (mode == 1) { ctx->r[2] = queue_status(); return; }
    if (const uint32_t error = guest_wait_error()) { ctx->r[2] = error; return; }
    if (!g_queue.empty()) {
        if (!guest_runtime_active()) { ctx->r[2] = queue_status(); return; }
        g_unwaited_work = 0.0;
        ctx->r[4] = kDrawWaiters;
        ctx->r[5] = g_queue_drained;
        guest_wait_for(ctx, &draw_wait_try);
        if (ctx->r[2] != 0) return;
    } else {
        wait_for_work(ctx);
    }
    for (GeList& list : g_lists)
        if (list.state == ListState::Completed) list.state = ListState::None;
    ctx->r[2] = 0;
}
void sceGeEdramGetAddr(CpuContext* ctx) { ctx->r[2] = VRAM_BASE; }
void sceGeEdramGetSize(CpuContext* ctx) { ctx->r[2] = VRAM_SIZE; }
void sceGeBreak(CpuContext* ctx) {
    const uint32_t mode = ctx->r[4], param = ctx->r[5];
    if (mode > 1) { ctx->r[2] = kInvalidMode; return; }
    if ((param | (param + 16u)) & 0x80000000u) { ctx->r[2] = kPrivilegeRequired; return; }
    if (g_queue.empty()) { ctx->r[2] = kAlready; return; }
    ctx->r[2] = 0;
    if (mode == 1) {
        free_all_lists();
        stop_ge();
        return;
    }
    GeList& list = g_lists[g_queue.front()];
    if (list.state == ListState::Paused) { ctx->r[2] = kBusy; return; }
    if (list.state != ListState::Running) { ctx->r[2] = kAlready; return; }
    pause_list(list);
    list.start = g_ge.parser.next_pc;
    stop_ge();
    ctx->r[2] = static_cast<uint32_t>(list_id(g_queue.front()));
}
void sceGeContinue(CpuContext* ctx) {
    ctx->r[2] = 0;
    if (g_queue.empty()) return;
    GeList& list = g_lists[g_queue.front()];
    if (list.state != ListState::Paused) {
        ctx->r[2] = compiled_sdk_version() >= kSdkStrictQueue ? kAlready : kFailed;
        return;
    }
    if (ge_is_busy()) { ctx->r[2] = kBusy; return; } // still on its way to the FINISH after a PAUSE signal
    start_list(ctx, list);
    run_ge_interrupts(ctx);
    ctx->r[2] = 0;
    guest_reschedule();
}
void sceGeGetListIdList(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], size = ctx->r[5], total = ctx->r[6];
    uint32_t stored = 0;
    for (const int32_t slot : g_queue) {
        if (!out || stored >= size) break;
        ctx->mem->write_u32(out + stored++ * 4u, static_cast<uint32_t>(list_id(slot)));
    }
    if (total) ctx->mem->write_u32(total, static_cast<uint32_t>(g_queue.size()));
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
    GeList* list = find_list(ctx->r[4]);
    if (!list) { ctx->r[2] = kInvalidId; return; }
    if (stall & 3u) { ctx->r[2] = kInvalidPointer; return; }
    if (list->state == ListState::Completed) { ctx->r[2] = kAlready; return; }
    list->stall = stall;
    note_drawing_thread();
    // The address of a paused list does not reach the GE, not even during the handler of a signal
    // or between a PAUSE signal and the next FINISH.
    if (list->state == ListState::Running) {
        g_ge.stall = stall;
        run_ge(ctx);
        run_ge_interrupts(ctx);
    }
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
    ctx->r[2] = ctx->r[4] < g_command_registers.size() ? g_command_registers[ctx->r[4]] : kInvalidIndex;
}
void sceGeGetMtx(CpuContext* ctx) {
    const uint32_t id = ctx->r[4], out = ctx->r[5];
    if (id >= kMtxCount) { ctx->r[2] = 0x80000102u; return; } // invalid index
    if (!ctx->mem || !out) { ctx->r[2] = 0x80000103u; return; }
    for (uint32_t i = 0; i < (id == kMtxProjection ? 16u : 12u); ++i) ctx->mem->write_u32(out + i * 4u, g_matrices[id][i]);
    ctx->r[2] = 0;
}
void sceGeListDeQueue(CpuContext* ctx) {
    GeList* list = find_list(ctx->r[4]);
    if (!list) { ctx->r[2] = kInvalidId; return; }
    if (list->started) { ctx->r[2] = kBusy; return; }
    const auto slot = static_cast<int32_t>(list - g_lists.data());
    std::erase(g_queue, slot);
    list->state = ListState::None;
    g_free_lists.push_back(slot);
    ctx->r[2] = 0;
}
void sceGeSaveContext(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || (ctx->r[4] & 3u)) { ctx->r[2] = kInvalidPointer; return; }
    ctx->r[2] = ge_is_busy() ? kFailed : save_context(ctx, ctx->r[4]) ? 0u : kInvalidPointer;
}
void sceGeRestoreContext(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || (ctx->r[4] & 3u)) { ctx->r[2] = kInvalidPointer; return; }
    ctx->r[2] = ge_is_busy() ? kBusy : restore_context(ctx, ctx->r[4]) ? 0u : kInvalidPointer;
}
void sceGeEdramSetAddrTranslation(CpuContext* ctx) {
    const uint32_t width = ctx->r[4];
    const bool valid = width == 0u || (width >= 0x200u && width <= 0x1000u && (width & (width - 1u)) == 0u);
    if (!valid) { ctx->r[2] = kInvalidValue; return; }
    ctx->r[2] = ctx->mem->set_vram_translation(width);
}
/// Depth of the calls made through signals. The contents of an entry are not modeled.
void sceGeGetStack(CpuContext* ctx) {
    const auto index = static_cast<int32_t>(ctx->r[4]);
    const uint32_t out = ctx->r[5];
    ctx->r[2] = 0;
    if (g_queue.empty()) return;
    const auto depth = static_cast<int32_t>(g_ge.parser.signal_stack.size());
    if (index >= depth) { ctx->r[2] = kInvalidIndex; return; }
    if (index >= 0 && ctx->mem && out != 0) {
        for (uint32_t i = 0; i < 8; ++i) ctx->mem->write_u32(out + i * 4u, 0);
    }
    ctx->r[2] = static_cast<uint32_t>(depth);
}
void sceGeListEnQueueHead(CpuContext* ctx) { enqueue_ge_list(ctx, true); }

} // namespace

/// Whether the GE may draw now, in the time of the running thread.
static bool may_draw(bool idle) {
    if (!g_ge.unfinished) return false;
    if (idle || ge_draws_for_thread()) return true;
    // Not in the time of threads that go before the one that draws. Others share theirs.
    if (g_ge.thread != 0u && current_thread_priority() < g_ge.priority) return false;
    return host_now_us() >= g_ge.pause_until;
}

bool ge_draws_for_thread() {
    return g_ge.unfinished && !g_ge.waits_for_program && g_ge.thread != 0u && g_ge.thread == current_thread_id();
}

bool ge_interrupt_pending(bool idle) { return may_draw(idle) || interrupt_is_due(); }

std::optional<uint64_t> next_ge_interrupt_time() {
    if (g_ge.unfinished && cpu_interrupts_enabled()) return host_now_us();
    if (!g_ge.interrupt || !cpu_interrupts_enabled()) return std::nullopt;
    return static_cast<uint64_t>(std::ceil(g_ge.interrupt_time));
}

/// Handles a signal or the end of a list, and starts the next one.
static void handle_ge_interrupt(CpuContext* ctx) {
    g_ge.interrupt = false;
    if (g_queue.empty()) return;
    const int32_t slot = g_queue.front();
    GeList& list = g_lists[slot];
    const uint32_t serial = list.serial;
    gpu::GeParserState& parser = g_ge.parser;
    // Handlers may break or continue lists.
    const auto still_first = [&] { return !g_queue.empty() && g_queue.front() == slot && list.serial == serial; };
    const uint32_t stopped_at = parser.next_pc;
    const auto call_handler = [&](bool finish, uint32_t value) {
        const auto cb = g_ge_callbacks.find(list.callback);
        if (cb == g_ge_callbacks.end()) return;
        const GeCallbacks handlers = cb->second;
        call_guest_interrupt(ctx, finish ? handlers.finish_func : handlers.signal_func, value,
                             finish ? handlers.finish_arg : handlers.signal_arg,
                             old_signals() ? 0u : stopped_at);
    };
    const auto resume = [&] {
        parser.signaled = parser.finished = false;
        g_ge.running = true;
        run_ge(ctx);
    };

    if (parser.signaled) {
        const uint32_t value = parser.cpu_signal & 0xFFFFu;
        switch ((parser.cpu_signal >> 16) & 0xFFu) {
        case 1: { // the GE waits for the handler
            if (old_signals()) list.state = ListState::Paused;
            call_handler(false, value);
            if (!still_first() || g_ge.running) break;
            if (old_signals()) list.state = ListState::Running;
            // Programs of SDK 1.x lose a stall address set by the handler. The SDK sample `signals`
            // declares no SDK version and relies on it, so it is kept for such programs.
            if (compiled_sdk_version() == 0) g_ge.stall = list.stall;
            if (list.state == ListState::Running) resume();
            break;
        }
        case 2: // it does not wait
            resume();
            call_handler(false, value);
            break;
        case 3: // it stops at the next FINISH, where the handler is called
            list.pause_requested = true;
            list.pause_value = value;
            list.state = ListState::Paused;
            resume();
            break;
        default: // nothing starts the GE again
            break;
        }
        return;
    }
    if (list.pause_requested) {
        list.pause_requested = false;
        parser.finished = false;
        pause_list(list);
        call_handler(false, list.pause_value);
        return;
    }

    list.state = ListState::Completed;
    call_handler(true, parser.finish_token);
    if (!still_first()) return;
    if (list.context != 0) restore_context(ctx, list.context);
    g_queue.pop_front();
    g_free_lists.push_back(slot);
    ++list.completions;
    if (g_queue.empty()) {
        ++g_queue_drained;
    } else if (GeList& next = g_lists[g_queue.front()]; next.state == ListState::Queued) {
        start_list(ctx, next);
    }
}

void run_ge_interrupts(CpuContext* ctx) {
    if (g_handling_interrupt || guest_in_interrupt() || !cpu_interrupts_enabled()) return;
    struct Guard {
        Guard() { g_handling_interrupt = true; }
        ~Guard() { g_handling_interrupt = false; }
    } guard;
    if (g_ge.unfinished) run_ge(ctx);
    while (interrupt_is_due()) handle_ge_interrupt(ctx);
}

void reset_ge() {
    g_default_sw_backend.flush();
    free_all_lists();
    stop_ge();
    g_ge = {};
    g_ge_callbacks.clear();
    g_next_callback_id = 0;
    g_command_registers.fill(0);
    g_matrices = {};
    g_unwaited_work = 0.0;
}

void update_ge_callback(int32_t id, uint32_t signal_func, uint32_t finish_func) {
    if (const auto it = g_ge_callbacks.find(id); it != g_ge_callbacks.end()) {
        it->second.signal_func = signal_func;
        it->second.finish_func = finish_func;
    }
}

void set_ge_backend(gpu::GeBackend* backend) {
    g_active_backend = backend ? backend : &g_default_sw_backend;
}

void draw_with_graphics_card(bool wanted, const std::filesystem::path& shaders) {
    if (const char* choice = std::getenv("ANYPSP_DRAW")) wanted = std::string_view(choice) == "card";
    if (wanted == g_default_sw_backend.has_drawer()) return;
    std::string problem;
    g_default_sw_backend.set_drawer(wanted ? gpu::make_shape_drawer(problem, shaders) : nullptr);
    if (!problem.empty()) std::fprintf(stderr, "[AnyPSP] The CPU draws: %s\n", problem.c_str());
}

gpu::ShapeDrawer* finished_drawer(uint32_t& scale, bool smooth, const uint8_t*& vram) {
    return g_active_backend == &g_default_sw_backend ? g_default_sw_backend.finished_drawer(scale, smooth, vram) : nullptr;
}

void use_texture_files(const std::filesystem::path& folder, bool save) {
    std::error_code error;
    if (!save && !std::filesystem::is_directory(folder, error)) return;
    g_default_sw_backend.set_texture_files(std::make_unique<gpu::TextureFiles>(folder, save));
}

gpu::SoftwareGeBackend& default_ge_backend() {
    g_default_sw_backend.flush();
    return g_default_sw_backend;
}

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
