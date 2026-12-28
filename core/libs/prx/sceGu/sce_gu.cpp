// The sceGu/sceGum graphics library that paf.prx exports to the VSH modules.
//
// Clean-room: written against the public PSPSDK libgu/libgum API. Like the
// original it only records GE command lists in guest memory and hands them to
// sceGe_user, so drawing goes through the same GE backend as any other list.
#include "libs/prx/guest_call.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceGe/sce_ge.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace anypsp::prx {
namespace {

constexpr uint32_t kGeListEnQueue = 0xAB49E76Au;
constexpr uint32_t kGeListUpdateStallAddr = 0xE0D68148u;
constexpr uint32_t kGeListSync = 0x03444EB4u;
constexpr uint32_t kGeDrawSync = 0xB287BD61u;
constexpr uint32_t kGeSetCallback = 0xA4FC06A4u;
constexpr uint32_t kGeUnsetCallback = 0x05DB22CEu;
constexpr uint32_t kDisplaySetFrameBuf = 0x289D82FEu;
constexpr uint32_t kDisplaySetMode = 0x0E20F177u;

constexpr uint32_t kInvalidArgument = 0x80000107u;

enum Mode : uint32_t { kDirect, kCall, kSend, kCallCached, kSendCached, kModeCount };
enum State : uint32_t { kScissorTest = 2, kPatchFace = 20, kFragment2x = 21, kStateCount = 22 };

struct Recorder {
    uint32_t start = 0;
    uint32_t current = 0;
    bool active = false;
    uint32_t parent = kDirect;
    // State the library needs to combine several calls into one GE command.
    bool scissor = false;
    uint32_t scissor_start = 0, scissor_end = 0;
    int32_t near_plane = 0, far_plane = 1, depth_offset = 0;
    uint32_t fragment_2x = 0, tex_function = 0, tex_proj_mode = 0, tex_map_mode = 0;
    uint32_t draw_format = 1;
    uint32_t clear_color = 0, clear_stencil = 0, clear_depth = 0xFFFF;
    uint32_t sprite_sw = 0, sprite_sh = 0, sprite_dw = 0, sprite_dh = 0;
};

using Matrix = std::array<float, 16>;
constexpr Matrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

struct Gu {
    std::array<Recorder, kModeCount> lists{};
    uint32_t mode = kDirect;
    bool first_start = false;
    bool call_signal = false;
    uint32_t display_on = 0;
    uint32_t states = 0;
    uint32_t list_id[2] = {};
    uint32_t callback_id = 0xFFFFFFFFu;
    uint32_t signal_func = 0, finish_func = 0;
    uint32_t psm = 1, frame_width = 512, frame = 0, display = 0, depth = 0, depth_width = 0;
    uint32_t width = 480, height = 272;
};

struct Gum {
    std::array<std::array<Matrix, 32>, 4> stack;
    std::array<uint32_t, 4> depth{};
    std::array<bool, 4> dirty{};
    uint32_t mode = 0;
    Gum() {
        for (auto& s : stack) s.fill(kIdentity);
    }
    Matrix& top() { return stack[mode][depth[mode]]; }
};

Gu g_gu;
Gum g_gum;

Recorder& rec() { return g_gu.lists[g_gu.mode]; }

void emit(CpuContext* ctx, uint32_t cmd, uint32_t arg) {
    Recorder& r = rec();
    ctx->mem->write_u32(r.current, (cmd << 24) | (arg & 0x00FFFFFFu));
    r.current += 4;
}
void emit_f(CpuContext* ctx, uint32_t cmd, float value) { emit(ctx, cmd, std::bit_cast<uint32_t>(value) >> 8); }
/// BASE + a command that takes the low 24 bits of the same address.
void emit_address(CpuContext* ctx, uint32_t cmd, uint32_t addr) {
    emit(ctx, 0x10, (addr >> 8) & 0xF0000u);
    emit(ctx, cmd, addr);
}
/// A buffer pointer and its width; the width word carries the pointer's top byte.
void emit_buffer(CpuContext* ctx, uint32_t cmd, uint32_t addr, uint32_t width) {
    emit(ctx, cmd, addr);
    emit(ctx, cmd + 1, ((addr & 0xFF000000u) >> 8) | width);
}
float read_f(CpuContext* ctx, uint32_t addr) { return std::bit_cast<float>(ctx->mem->read_u32(addr)); }

bool recording(CpuContext* ctx) { return ctx->mem && rec().current != 0; }

uint32_t update_stall(CpuContext* ctx) {
    if (g_gu.mode != kDirect) return 0;
    const uint32_t res =
        call_export(ctx, "sceGe_user", kGeListUpdateStallAddr, {g_gu.list_id[0], rec().current});
    return static_cast<int32_t>(res) < 0 ? res : 0;
}

/// Reserves list space the GE jumps over, for vertices and the like.
uint32_t list_memory(CpuContext* ctx, uint32_t size) {
    Recorder& r = rec();
    const uint32_t data = r.current + 8;
    const uint32_t next = data + ((size + 3u) & ~3u);
    emit_address(ctx, 0x08, next);
    r.current = next;
    return data;
}

void draw(CpuContext* ctx, uint32_t vtype, uint32_t indices, uint32_t vertices, uint32_t cmd, uint32_t arg) {
    if (vtype) emit(ctx, 0x12, vtype);
    if (indices) emit_address(ctx, 0x02, indices);
    if (vertices) emit_address(ctx, 0x01, vertices);
    emit(ctx, cmd, arg);
}

void set_scissor(CpuContext* ctx, uint32_t start, uint32_t end) {
    emit(ctx, 0xD4, start);
    emit(ctx, 0xD5, end);
    emit(ctx, 0x15, 0);
    emit(ctx, 0x16, end);
}

void set_state(CpuContext* ctx, uint32_t state, bool on) {
    // GE enable command of each GU state, 0 for the two composite ones.
    static constexpr uint8_t kCommands[kStateCount] = {
        0x22, 0x23, 0,    0x24, 0x21, 0x1D, 0x20, 0x1F, 0x1C, 0x1E, 0x17,
        0x18, 0x19, 0x1A, 0x1B, 0x25, 0x26, 0x27, 0x28, 0x51, 0x38, 0};
    if (state >= kStateCount) return;
    Recorder& r = rec();
    if (kCommands[state]) {
        emit(ctx, kCommands[state], on);
    } else if (state == kScissorTest) {
        r.scissor = on;
        if (on) set_scissor(ctx, r.scissor_start, r.scissor_end);
        else set_scissor(ctx, 0, ((g_gu.height - 1) << 10) | (g_gu.width - 1));
    } else {
        r.fragment_2x = on ? 0x10000u : 0u;
        emit(ctx, 0xC9, r.fragment_2x | r.tex_function);
    }
    if (on) g_gu.states |= 1u << state;
    else g_gu.states &= ~(1u << state);
}

void set_draw_buffer(CpuContext* ctx, uint32_t psm, uint32_t addr, uint32_t width) {
    rec().draw_format = psm;
    emit(ctx, 0xD2, psm);
    emit_buffer(ctx, 0x9C, addr, width);
}

void show_frame(CpuContext* ctx, uint32_t sync) {
    call_export(ctx, "sceDisplay", kDisplaySetFrameBuf,
                {VRAM_BASE + g_gu.display, g_gu.frame_width, g_gu.psm, sync});
}

void write_depth_range(CpuContext* ctx) {
    const Recorder& r = rec();
    const float z = (static_cast<float>(r.near_plane) + static_cast<float>(r.far_plane)) * 0.5f;
    emit_f(ctx, 0x44, z - static_cast<float>(r.near_plane));
    emit_f(ctx, 0x47, z + static_cast<float>(r.depth_offset));
    emit(ctx, 0xD6, static_cast<uint32_t>(std::min(r.near_plane, r.far_plane)));
    emit(ctx, 0xD7, static_cast<uint32_t>(std::max(r.near_plane, r.far_plane)));
}

void set_matrix(CpuContext* ctx, uint32_t type, const Matrix& m) {
    // projection, view, model, texture: the "matrix number" command; data follows it.
    static constexpr uint8_t kCommands[4] = {0x3E, 0x3C, 0x3A, 0x40};
    if (type >= 4) return;
    emit(ctx, kCommands[type], 0);
    for (uint32_t i = 0; i < 16; ++i)
        if (type == 0 || i % 4 != 3) emit_f(ctx, kCommands[type] + 1u, m[i]);
}

void set_dither(CpuContext* ctx, const std::array<int32_t, 16>& m) {
    for (uint32_t row = 0; row < 4; ++row) {
        uint32_t arg = 0;
        for (uint32_t col = 0; col < 4; ++col) arg |= (static_cast<uint32_t>(m[row * 4 + col]) & 15u) << (col * 4);
        emit(ctx, 0xE2 + row, arg);
    }
}

// --- lists ---------------------------------------------------------------

void gu_init(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = kInvalidArgument; return; }
    g_gu = Gu{};
    // sceGeSetCallback reads a small struct; borrow it from below the stack.
    const uint32_t data = (ctx->r[29] - 32u) & ~15u;
    for (uint32_t i = 0; i < 4; ++i) ctx->mem->write_u32(data + i * 4, 0);
    const uint32_t id = call_export(ctx, "sceGe_user", kGeSetCallback, {data});
    if (static_cast<int32_t>(id) < 0) { ctx->r[2] = id; return; }
    g_gu.callback_id = id;

    // Zero every GE state register, as the library's start-up list does.
    static constexpr uint8_t kRanges[][2] = {{0x00, 0x02}, {0x10, 0x10}, {0x12, 0x13}, {0x15, 0x28}, {0x2A, 0x33},
                                             {0x36, 0x38}, {0x3A, 0x4D}, {0x50, 0x51}, {0x53, 0x58}, {0x5B, 0xB5},
                                             {0xB8, 0xD0}, {0xD2, 0xE9}, {0xEB, 0xEC}, {0xEE, 0xEE}, {0x0F, 0x0F},
                                             {0x0C, 0x0C}};
    const uint32_t list = (ctx->r[29] - 1200u) & ~15u;
    uint32_t at = list;
    for (const auto& [first, last] : kRanges)
        for (uint32_t cmd = first; cmd <= last; ++cmd, at += 4) ctx->mem->write_u32(at, cmd << 24);
    const uint32_t sp = ctx->r[29];
    ctx->r[29] = list - 16;
    g_gu.list_id[0] = call_export(ctx, "sceGe_user", kGeListEnQueue, {list, 0, id, 0});
    call_export(ctx, "sceGe_user", kGeListSync, {g_gu.list_id[0], 0});
    ctx->r[29] = sp;
    g_gu.first_start = true;
    ctx->r[2] = 0;
}

void gu_term(CpuContext* ctx) {
    call_export(ctx, "sceGe_user", kGeUnsetCallback, {g_gu.callback_id});
    g_gu.callback_id = 0xFFFFFFFFu;
}

void gu_start(CpuContext* ctx) {
    const uint32_t mode = ctx->r[4], buffer = ctx->r[5];
    if (!ctx->mem || mode >= kModeCount || !buffer) { ctx->r[2] = kInvalidArgument; return; }
    Recorder& r = g_gu.lists[mode];
    if (r.active) { ctx->r[2] = 0xFFFFFFFFu; return; }
    const uint32_t list = mode >= kCallCached ? buffer & ~0x40000000u : buffer | 0x40000000u;
    if (mode == kDirect) {
        const uint32_t id = call_export(ctx, "sceGe_user", kGeListEnQueue, {list, list, g_gu.callback_id, 0});
        if (static_cast<int32_t>(id) < 0) { ctx->r[2] = id; return; }
        g_gu.list_id[0] = id;
    }
    r.start = r.current = list;
    r.active = true;
    r.draw_format = g_gu.psm;
    r.parent = g_gu.mode;
    g_gu.mode = mode;
    if (g_gu.first_start) {
        g_gu.first_start = false;
        set_dither(ctx, {-4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2});
        emit(ctx, 0x36, (16u << 8) | 16u);
        emit(ctx, 0x53, 7);
        emit_f(ctx, 0x5B, 1.0f);
        emit_f(ctx, 0x48, 1.0f);
        emit_f(ctx, 0x49, 1.0f);
    }
    if (mode == kDirect && g_gu.frame_width) set_draw_buffer(ctx, g_gu.psm, g_gu.frame, g_gu.frame_width);
    ctx->r[2] = 0;
}

void finish(CpuContext* ctx, uint32_t id) {
    Recorder& r = rec();
    if (!recording(ctx) || !r.active) { ctx->r[2] = kInvalidArgument; return; }
    const bool call = g_gu.mode == kCall || g_gu.mode == kCallCached;
    if (!call) {
        emit(ctx, 0x0F, id & 0xFFFFu);
        emit(ctx, 0x0C, 0);
        const uint32_t res = update_stall(ctx);
        if (res) { ctx->r[2] = res; return; }
    } else if (g_gu.call_signal) {
        emit(ctx, 0x0E, 0x12u << 16);
        emit(ctx, 0x0C, 0);
    } else {
        emit(ctx, 0x0B, 0);
    }
    ctx->r[2] = r.current - r.start;
    r.active = false;
    g_gu.mode = r.parent;
}
void gu_finish(CpuContext* ctx) { finish(ctx, 0); ctx->r[3] = 0; }
void gu_finish_id(CpuContext* ctx) { finish(ctx, ctx->r[4]); ctx->r[3] = 0; }

void gu_sync(CpuContext* ctx) {
    const uint32_t mode = ctx->r[4], what = ctx->r[5];
    if (mode == 0) call_export(ctx, "sceGe_user", kGeDrawSync, {what});
    else if (mode == 3 || mode == 4) call_export(ctx, "sceGe_user", kGeListSync, {g_gu.list_id[mode - 3], what});
    else ctx->r[2] = 0; // signal and done are not waited for
}

void gu_call_list(CpuContext* ctx) {
    if (!recording(ctx)) { ctx->r[2] = kInvalidArgument; return; }
    const uint32_t list = ctx->r[4];
    if (g_gu.call_signal) {
        emit(ctx, 0x0E, (0x11u << 16) | (list >> 16));
        emit(ctx, 0x0C, list & 0xFFFFu);
    } else {
        emit_address(ctx, 0x0A, list);
    }
    ctx->r[2] = update_stall(ctx);
}
void gu_call_mode(CpuContext* ctx) { g_gu.call_signal = ctx->r[4] == 1; }

void gu_set_callback(CpuContext* ctx) {
    ctx->r[2] = 0;
    const uint32_t which = ctx->r[4];
    if (which != 1 && which != 4) return;
    uint32_t& slot = which == 1 ? g_gu.signal_func : g_gu.finish_func;
    ctx->r[2] = slot;
    slot = ctx->r[5];
    update_ge_callback(static_cast<int32_t>(g_gu.callback_id), g_gu.signal_func, g_gu.finish_func);
}

// --- frame and depth buffers ---------------------------------------------

void gu_display(CpuContext* ctx) {
    const uint32_t previous = g_gu.display_on;
    g_gu.display_on = ctx->r[4];
    if (g_gu.display_on == 1) show_frame(ctx, 1);
    else call_export(ctx, "sceDisplay", kDisplaySetFrameBuf, {0, 0, 0, 1});
    ctx->r[2] = previous;
}
void gu_swap_buffers(CpuContext* ctx) {
    std::swap(g_gu.display, g_gu.frame);
    if (g_gu.display_on == 1) show_frame(ctx, 0);
    ctx->r[2] = g_gu.frame;
}
void gu_disp_buffer(CpuContext* ctx) {
    g_gu.width = ctx->r[4];
    g_gu.height = ctx->r[5];
    g_gu.display = ctx->r[6];
    g_gu.frame_width = ctx->r[7];
    call_export(ctx, "sceDisplay", kDisplaySetMode, {0, g_gu.width, g_gu.height});
    if (g_gu.display_on == 1) show_frame(ctx, 1);
}
void gu_draw_buffer(CpuContext* ctx) {
    if (!recording(ctx)) return;
    g_gu.psm = ctx->r[4];
    g_gu.frame = ctx->r[5];
    g_gu.frame_width = ctx->r[6];
    if (!g_gu.depth && g_gu.height) g_gu.depth = g_gu.frame + ((g_gu.height * g_gu.frame_width) << 2);
    if (!g_gu.depth_width) g_gu.depth_width = g_gu.frame_width;
    set_draw_buffer(ctx, g_gu.psm, g_gu.frame, g_gu.frame_width);
    emit_buffer(ctx, 0x9E, g_gu.depth, g_gu.depth_width);
}
void gu_draw_buffer_list(CpuContext* ctx) {
    if (recording(ctx)) set_draw_buffer(ctx, ctx->r[4], ctx->r[5], ctx->r[6]);
}
void gu_depth_buffer(CpuContext* ctx) {
    if (!recording(ctx)) return;
    g_gu.depth = ctx->r[4];
    g_gu.depth_width = ctx->r[5];
    emit_buffer(ctx, 0x9E, g_gu.depth, g_gu.depth_width);
}

void gu_clear_color(CpuContext* ctx) { rec().clear_color = ctx->r[4]; }
void gu_clear_depth(CpuContext* ctx) { rec().clear_depth = ctx->r[4]; }
void gu_clear_stencil(CpuContext* ctx) { rec().clear_stencil = ctx->r[4]; }

void gu_clear(CpuContext* ctx) {
    if (!recording(ctx)) return;
    const uint32_t flags = ctx->r[4];
    const Recorder& r = rec();
    uint32_t width = g_gu.width, height = g_gu.height;
    if (r.scissor) {
        width = (r.scissor_end & 1023u) + 1u;
        height = (r.scissor_end >> 10) + 1u;
    }
    uint32_t color = r.clear_color & 0xFFFFFFu;
    if (r.draw_format == 1) color |= r.clear_stencil << 31;
    else if (r.draw_format == 2) color |= r.clear_stencil << 28;
    else if (r.draw_format == 3) color |= r.clear_stencil << 24;
    // The fast clear splits the screen into strips; the result is the same.
    const uint32_t block = flags & 16u ? (r.draw_format == 3 ? 32u : 64u) : width;
    const uint32_t count = flags & 16u ? ((width + block - 1) / block) * 2 : 2;
    const uint32_t vertices = list_memory(ctx, count * 12);
    for (uint32_t i = 0; i < count; ++i) {
        ctx->mem->write_u32(vertices + i * 12, color);
        ctx->mem->write_u32(vertices + i * 12 + 4, ((i & 1u ? height : 0u) << 16) | (((i + 1) >> 1) * block));
        ctx->mem->write_u32(vertices + i * 12 + 8, r.clear_depth & 0xFFFFu);
    }
    emit(ctx, 0xD3, ((flags & 7u) << 8) | 1u);
    draw(ctx, (7u << 2) | (2u << 7) | (1u << 23), 0, vertices, 0x04, (6u << 16) | count);
    update_stall(ctx);
    emit(ctx, 0xD3, 0);
}

// --- render state ----------------------------------------------------------

void gu_enable(CpuContext* ctx) { if (recording(ctx)) set_state(ctx, ctx->r[4], true); }
void gu_disable(CpuContext* ctx) { if (recording(ctx)) set_state(ctx, ctx->r[4], false); }

void gu_scissor(CpuContext* ctx) {
    if (!recording(ctx)) return;
    Recorder& r = rec();
    const uint32_t x = ctx->r[4], y = ctx->r[5];
    r.scissor_start = (y << 10) | x;
    r.scissor_end = ((y + ctx->r[7] - 1) << 10) | (x + ctx->r[6] - 1);
    if (r.scissor) set_scissor(ctx, r.scissor_start, r.scissor_end);
}
void gu_viewport(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit_f(ctx, 0x42, static_cast<float>(static_cast<int32_t>(ctx->r[6])) * 0.5f);
    emit_f(ctx, 0x43, static_cast<float>(static_cast<int32_t>(ctx->r[7])) * -0.5f);
    emit_f(ctx, 0x45, static_cast<float>(static_cast<int32_t>(ctx->r[4])));
    emit_f(ctx, 0x46, static_cast<float>(static_cast<int32_t>(ctx->r[5])));
}
void gu_offset(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit(ctx, 0x4C, ctx->r[4] << 4);
    emit(ctx, 0x4D, ctx->r[5] << 4);
}
void gu_depth_range(CpuContext* ctx) {
    if (!recording(ctx)) return;
    rec().near_plane = static_cast<int32_t>(ctx->r[4]);
    rec().far_plane = static_cast<int32_t>(ctx->r[5]);
    write_depth_range(ctx);
}
void gu_depth_offset(CpuContext* ctx) {
    if (!recording(ctx)) return;
    rec().depth_offset = static_cast<int32_t>(ctx->r[4]);
    write_depth_range(ctx);
}
void gu_depth_func(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0xDE, ctx->r[4]); }
void gu_depth_mask(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0xE7, ctx->r[4]); }
void gu_shade_model(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0x50, ctx->r[4]); }
void gu_front_face(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0x9B, ctx->r[4] ? 0 : 1); }
void gu_alpha_func(CpuContext* ctx) {
    if (recording(ctx)) emit(ctx, 0xDB, ctx->r[4] | ((ctx->r[5] & 255u) << 8) | ((ctx->r[6] & 255u) << 16));
}
void gu_blend_func(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit(ctx, 0xDF, ctx->r[5] | (ctx->r[6] << 4) | (ctx->r[4] << 8));
    emit(ctx, 0xE0, ctx->r[7]);
    emit(ctx, 0xE1, ctx->r[8]);
}
void gu_pixel_mask(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit(ctx, 0xE8, ctx->r[4]);
    emit(ctx, 0xE9, ctx->r[4] >> 24);
}
void gu_set_dither(CpuContext* ctx) {
    if (!recording(ctx) || !ctx->r[4]) return;
    std::array<int32_t, 16> m{};
    for (uint32_t i = 0; i < 16; ++i) m[i] = static_cast<int32_t>(ctx->mem->read_u32(ctx->r[4] + i * 4));
    set_dither(ctx, m);
}
void gu_ambient(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit(ctx, 0x5C, ctx->r[4]);
    emit(ctx, 0x5D, ctx->r[4] >> 24);
}
void gu_color(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit(ctx, 0x55, ctx->r[4]);
    emit(ctx, 0x58, ctx->r[4] >> 24);
    emit(ctx, 0x56, ctx->r[4]);
    emit(ctx, 0x57, ctx->r[4]);
}
void gu_light(CpuContext* ctx) {
    const uint32_t light = ctx->r[4], components = ctx->r[6], position = ctx->r[7];
    if (!recording(ctx) || light > 3 || !position) return;
    for (uint32_t i = 0; i < 3; ++i) emit_f(ctx, 0x63 + light * 3 + i, read_f(ctx, position + i * 4));
    emit(ctx, 0x5F + light, ((ctx->r[5] & 3u) << 8) | (components == 8 ? 2u : components == 6 ? 1u : 0u));
}
void gu_light_color(CpuContext* ctx) {
    const uint32_t light = ctx->r[4], component = ctx->r[5], color = ctx->r[6];
    if (!recording(ctx) || light > 3) return;
    if (component & 1u) emit(ctx, 0x8F + light * 3, color);
    if (component & 2u) emit(ctx, 0x90 + light * 3, color);
    if (component & 4u) emit(ctx, 0x91 + light * 3, color);
}

// --- textures ----------------------------------------------------------------

void gu_tex_mode(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit(ctx, 0xC2, (ctx->r[5] << 16) | (ctx->r[6] << 8) | ctx->r[7]);
    emit(ctx, 0xC3, ctx->r[4]);
    emit(ctx, 0xCB, 0);
}
void gu_tex_image(CpuContext* ctx) {
    const uint32_t level = ctx->r[4], width = ctx->r[5], height = ctx->r[6], addr = ctx->r[8];
    if (!recording(ctx) || level > 7 || !width || !height) return;
    emit(ctx, 0xA0 + level, addr);
    emit(ctx, 0xA8 + level, ((addr >> 8) & 0x0F0000u) | ctx->r[7]);
    emit(ctx, 0xB8 + level,
         ((31u - static_cast<uint32_t>(std::countl_zero(height))) << 8) | (31u - static_cast<uint32_t>(std::countl_zero(width))));
    emit(ctx, 0xCB, 0);
}
void gu_tex_func(CpuContext* ctx) {
    if (!recording(ctx)) return;
    rec().tex_function = ctx->r[4] | (ctx->r[5] << 8);
    emit(ctx, 0xC9, rec().tex_function | rec().fragment_2x);
}
void gu_tex_map_mode(CpuContext* ctx) {
    if (!recording(ctx)) return;
    rec().tex_map_mode = ctx->r[4] & 3u;
    emit(ctx, 0xC0, rec().tex_proj_mode | rec().tex_map_mode);
    emit(ctx, 0xC1, ((ctx->r[6] & 3u) << 8) | (ctx->r[5] & 3u));
}
void gu_tex_proj_map_mode(CpuContext* ctx) {
    if (!recording(ctx)) return;
    rec().tex_proj_mode = (ctx->r[4] & 3u) << 8;
    emit(ctx, 0xC0, rec().tex_proj_mode | rec().tex_map_mode);
}
void gu_tex_wrap(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0xC7, ctx->r[4] | (ctx->r[5] << 8)); }
void gu_tex_filter(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0xC6, ctx->r[4] | (ctx->r[5] << 8)); }
void gu_tex_env_color(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0xCA, ctx->r[4]); }
void gu_tex_flush(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0xCB, 0); }
void gu_tex_scale(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit_f(ctx, 0x48, ctx->f[12]);
    emit_f(ctx, 0x49, ctx->f[13]);
}
void gu_tex_offset(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit_f(ctx, 0x4A, ctx->f[12]);
    emit_f(ctx, 0x4B, ctx->f[13]);
}
void gu_clut_mode(CpuContext* ctx) {
    if (recording(ctx)) emit(ctx, 0xC5, ctx->r[4] | (ctx->r[5] << 2) | (ctx->r[6] << 8) | (ctx->r[7] << 16));
}
void gu_clut_load(CpuContext* ctx) {
    if (!recording(ctx)) return;
    emit(ctx, 0xB0, ctx->r[5]);
    emit(ctx, 0xB1, (ctx->r[5] >> 8) & 0xF0000u);
    emit(ctx, 0xC4, ctx->r[4]);
}
void gu_copy_image(CpuContext* ctx) {
    if (!recording(ctx)) return;
    std::array<uint32_t, 11> a{};
    for (uint32_t i = 0; i < a.size(); ++i) a[i] = guest_arg(ctx, i);
    const auto [psm, sx, sy, width, height, src_width, src, dx, dy, dst_width, dst] = a;
    emit_buffer(ctx, 0xB2, src, src_width);
    emit(ctx, 0xEB, (sy << 10) | sx);
    emit_buffer(ctx, 0xB4, dst, dst_width);
    emit(ctx, 0xEC, (dy << 10) | dx);
    emit(ctx, 0xEE, ((height - 1) << 10) | (width - 1));
    emit(ctx, 0xEA, psm == 3);
}

// --- drawing ---------------------------------------------------------------

void draw_array(CpuContext* ctx) {
    if (!recording(ctx)) return;
    draw(ctx, ctx->r[5], ctx->r[7], ctx->r[8], 0x04, (ctx->r[4] << 16) | ctx->r[6]);
    update_stall(ctx);
}
void draw_bezier(CpuContext* ctx) {
    if (!recording(ctx)) return;
    draw(ctx, ctx->r[4], ctx->r[7], ctx->r[8], 0x05, (ctx->r[6] << 8) | ctx->r[5]);
    update_stall(ctx);
}
void draw_spline(CpuContext* ctx) {
    if (!recording(ctx)) return;
    draw(ctx, ctx->r[4], ctx->r[9], ctx->r[10], 0x06,
         (ctx->r[8] << 18) | (ctx->r[7] << 16) | (ctx->r[6] << 8) | ctx->r[5]);
    update_stall(ctx);
}
void gu_draw_array(CpuContext* ctx) { draw_array(ctx); ctx->r[2] = rec().current; }
void gu_draw_bezier(CpuContext* ctx) { draw_bezier(ctx); ctx->r[2] = rec().current; }
void gu_patch_divide(CpuContext* ctx) { if (recording(ctx)) emit(ctx, 0x36, (ctx->r[5] << 8) | ctx->r[4]); }
void gu_patch_prim(CpuContext* ctx) {
    if (!recording(ctx)) return;
    if (ctx->r[4] == 0) emit(ctx, 0x37, 2);      // points
    else if (ctx->r[4] == 2) emit(ctx, 0x37, 1); // line strip
    else if (ctx->r[4] == 4) emit(ctx, 0x37, 0); // triangle strip
}
void gu_sprite_mode(CpuContext* ctx) {
    Recorder& r = rec();
    r.sprite_sw = ctx->r[4];
    r.sprite_sh = ctx->r[5];
    r.sprite_dw = ctx->r[6];
    r.sprite_dh = ctx->r[7];
}
void gu_draw_sprite(CpuContext* ctx) {
    const Recorder& r = rec();
    if (!recording(ctx) || !r.sprite_sw) return;
    const uint32_t x = ctx->r[4], y = ctx->r[5], z = ctx->r[6], u = ctx->r[7], v = ctx->r[8];
    const uint32_t flip = ctx->r[9], rotate = ctx->r[10];
    const uint32_t flip_u = flip & 1u, flip_v = (flip >> 1) & 1u;
    const uint32_t back_x = rotate == 2 || rotate == 3, back_y = rotate == 1 || rotate == 2;
    const uint32_t data = list_memory(ctx, 20);
    for (uint32_t i = 0; i < 2; ++i) {
        const uint32_t at = data + i * 10;
        ctx->mem->write_u16(at, static_cast<uint16_t>(u + ((i ^ flip_u) ? r.sprite_sw : 0)));
        ctx->mem->write_u16(at + 2, static_cast<uint16_t>(v + ((i ^ flip_v) ? r.sprite_sh : 0)));
        ctx->mem->write_u16(at + 4, static_cast<uint16_t>(x + ((i ^ back_x) ? r.sprite_dw : 0)));
        ctx->mem->write_u16(at + 6, static_cast<uint16_t>(y + ((i ^ back_y) ? r.sprite_dh : 0)));
        ctx->mem->write_u16(at + 8, static_cast<uint16_t>(z));
    }
    draw(ctx, 2u | (2u << 7) | (1u << 23), 0, data, 0x04, (6u << 16) | 2u);
    update_stall(ctx);
}

void gu_set_matrix(CpuContext* ctx) {
    if (!recording(ctx) || !ctx->r[5]) return;
    Matrix m;
    for (uint32_t i = 0; i < 16; ++i) m[i] = read_f(ctx, ctx->r[5] + i * 4);
    set_matrix(ctx, ctx->r[4], m);
}

// --- sceGum: the matrix stacks ---------------------------------------------

/// top = top * m, with column vectors stored column by column.
void multiply(const Matrix& m) {
    Matrix& a = g_gum.top();
    Matrix out{};
    for (uint32_t col = 0; col < 4; ++col)
        for (uint32_t row = 0; row < 4; ++row)
            for (uint32_t k = 0; k < 4; ++k) out[col * 4 + row] += a[k * 4 + row] * m[col * 4 + k];
    a = out;
    g_gum.dirty[g_gum.mode] = true;
}
void rotate(float angle, uint32_t from, uint32_t to) {
    Matrix m = kIdentity;
    m[from * 4 + from] = m[to * 4 + to] = std::cos(angle);
    m[from * 4 + to] = std::sin(angle);
    m[to * 4 + from] = -std::sin(angle);
    multiply(m);
}
void gum_matrix_mode(CpuContext* ctx) { if (ctx->r[4] < 4) g_gum.mode = ctx->r[4]; }
void gum_load_identity(CpuContext* ctx) {
    g_gum.top() = kIdentity;
    g_gum.dirty[g_gum.mode] = true;
    (void)ctx;
}
void gum_push_matrix(CpuContext* ctx) {
    auto& depth = g_gum.depth[g_gum.mode];
    if (depth + 1 < g_gum.stack[0].size()) {
        g_gum.stack[g_gum.mode][depth + 1] = g_gum.top();
        ++depth;
    }
    (void)ctx;
}
void gum_pop_matrix(CpuContext* ctx) {
    if (g_gum.depth[g_gum.mode]) --g_gum.depth[g_gum.mode];
    g_gum.dirty[g_gum.mode] = true;
    (void)ctx;
}
void gum_rotate_x(CpuContext* ctx) { rotate(ctx->f[12], 1, 2); }
void gum_rotate_y(CpuContext* ctx) { rotate(ctx->f[12], 2, 0); }
void gum_rotate_z(CpuContext* ctx) { rotate(ctx->f[12], 0, 1); }
void gum_translate(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) return;
    Matrix m = kIdentity;
    for (uint32_t i = 0; i < 3; ++i) m[12 + i] = read_f(ctx, ctx->r[4] + i * 4);
    multiply(m);
}
void gum_scale(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) return;
    Matrix m = kIdentity;
    for (uint32_t i = 0; i < 3; ++i) m[i * 5] = read_f(ctx, ctx->r[4] + i * 4);
    multiply(m);
}
void gum_perspective(CpuContext* ctx) {
    const float half = ctx->f[12] * 0.5f * (3.14159265f / 180.0f);
    const float cot = std::cos(half) / std::sin(half);
    const float near = ctx->f[14], far = ctx->f[15];
    Matrix m{};
    m[0] = cot / ctx->f[13];
    m[5] = cot;
    m[10] = (far + near) / (near - far);
    m[11] = -1.0f;
    m[14] = 2.0f * far * near / (near - far);
    multiply(m);
}
void update_matrices(CpuContext* ctx) {
    if (!recording(ctx)) return;
    for (uint32_t i = 0; i < 4; ++i) {
        if (!g_gum.dirty[i]) continue;
        set_matrix(ctx, i, g_gum.stack[i][g_gum.depth[i]]);
        g_gum.dirty[i] = false;
    }
}
void gum_update_matrix(CpuContext* ctx) { update_matrices(ctx); ctx->r[2] = rec().current; }
void gum_draw_array(CpuContext* ctx) { update_matrices(ctx); draw_array(ctx); }
void gum_draw_spline(CpuContext* ctx) { update_matrices(ctx); draw_spline(ctx); }

} // namespace

void register_sce_gu(nid::NidRegistry& reg) {
    reg.register_handler("scePaf", 0x0D8E3793u, "sceGuInit", &gu_init);
    reg.register_handler("scePaf", 0x0DC7D4C5u, "sceGuTerm", &gu_term);
    reg.register_handler("scePaf", 0x209D987Bu, "sceGuStart", &gu_start);
    reg.register_handler("scePaf", 0x213B51FFu, "sceGuFinish", &gu_finish);
    reg.register_handler("scePaf", 0x161F9852u, "sceGuFinishId", &gu_finish_id);
    reg.register_handler("scePaf", 0x1EF9E0A9u, "sceGuSync", &gu_sync);
    reg.register_handler("scePaf", 0x01D27D7Bu, "sceGuCallList", &gu_call_list);
    reg.register_handler("scePaf", 0x9EE1B5C3u, "sceGuCallMode", &gu_call_mode);
    reg.register_handler("scePaf", 0x055EFFBEu, "sceGuSetCallback", &gu_set_callback);
    reg.register_handler("scePaf", 0x042D7129u, "sceGuDisplay", &gu_display);
    reg.register_handler("scePaf", 0x05B30F45u, "sceGuSwapBuffers", &gu_swap_buffers);
    reg.register_handler("scePaf", 0x00E19093u, "sceGuDispBuffer", &gu_disp_buffer);
    reg.register_handler("scePaf", 0x0D3BE493u, "sceGuDrawBuffer", &gu_draw_buffer);
    reg.register_handler("scePaf", 0x0DA3DCAEu, "sceGuDrawBufferList", &gu_draw_buffer_list);
    reg.register_handler("scePaf", 0x04C7B431u, "sceGuDepthBuffer", &gu_depth_buffer);
    reg.register_handler("scePaf", 0x06269220u, "sceGuClearColor", &gu_clear_color);
    reg.register_handler("scePaf", 0x1A39D80Cu, "sceGuClearDepth", &gu_clear_depth);
    reg.register_handler("scePaf", 0x005FB00Bu, "sceGuClearStencil", &gu_clear_stencil);
    reg.register_handler("scePaf", 0x1B08E34Bu, "sceGuClear", &gu_clear);
    reg.register_handler("scePaf", 0x256D0F97u, "sceGuEnable", &gu_enable);
    reg.register_handler("scePaf", 0x0B43CC7Bu, "sceGuDisable", &gu_disable);
    reg.register_handler("scePaf", 0x116205ADu, "sceGuScissor", &gu_scissor);
    reg.register_handler("scePaf", 0x07653323u, "sceGuViewport", &gu_viewport);
    reg.register_handler("scePaf", 0x175A3F9Du, "sceGuOffset", &gu_offset);
    reg.register_handler("scePaf", 0x1AD30493u, "sceGuDepthRange", &gu_depth_range);
    reg.register_handler("scePaf", 0x23E88D78u, "sceGuDepthOffset", &gu_depth_offset);
    reg.register_handler("scePaf", 0x072FD0A8u, "sceGuDepthFunc", &gu_depth_func);
    reg.register_handler("scePaf", 0x143B97B6u, "sceGuDepthMask", &gu_depth_mask);
    reg.register_handler("scePaf", 0x1B82408Au, "sceGuShadeModel", &gu_shade_model);
    reg.register_handler("scePaf", 0x01623AFEu, "sceGuFrontFace", &gu_front_face);
    reg.register_handler("scePaf", 0x14077B01u, "sceGuAlphaFunc", &gu_alpha_func);
    reg.register_handler("scePaf", 0x14C88458u, "sceGuBlendFunc", &gu_blend_func);
    reg.register_handler("scePaf", 0x1200E42Bu, "sceGuPixelMask", &gu_pixel_mask);
    reg.register_handler("scePaf", 0x0911ABCDu, "sceGuSetDither", &gu_set_dither);
    reg.register_handler("scePaf", 0x0823CBBAu, "sceGuAmbient", &gu_ambient);
    reg.register_handler("scePaf", 0x0CAD9E8Du, "sceGuColor", &gu_color);
    reg.register_handler("scePaf", 0x0C3EE545u, "sceGuLight", &gu_light);
    reg.register_handler("scePaf", 0x069F8C44u, "sceGuLightColor", &gu_light_color);
    reg.register_handler("scePaf", 0x25D3CAE1u, "sceGuTexMode", &gu_tex_mode);
    reg.register_handler("scePaf", 0x09072490u, "sceGuTexImage", &gu_tex_image);
    reg.register_handler("scePaf", 0x00B597FFu, "sceGuTexFunc", &gu_tex_func);
    reg.register_handler("scePaf", 0x1CDF862Eu, "sceGuTexMapMode", &gu_tex_map_mode);
    reg.register_handler("scePaf", 0x058A3A8Cu, "sceGuTexProjMapMode", &gu_tex_proj_map_mode);
    reg.register_handler("scePaf", 0x3259CEB6u, "sceGuTexWrap", &gu_tex_wrap);
    reg.register_handler("scePaf", 0x122AD9C8u, "sceGuTexFilter", &gu_tex_filter);
    reg.register_handler("scePaf", 0x01E77F7Bu, "sceGuTexEnvColor", &gu_tex_env_color);
    reg.register_handler("scePaf", 0x354CD01Au, "sceGuTexFlush", &gu_tex_flush);
    reg.register_handler("scePaf", 0x057C8E4Cu, "sceGuTexScale", &gu_tex_scale);
    reg.register_handler("scePaf", 0x04D10037u, "sceGuTexOffset", &gu_tex_offset);
    reg.register_handler("scePaf", 0x050A7EB0u, "sceGuClutMode", &gu_clut_mode);
    reg.register_handler("scePaf", 0x22C3A3DBu, "sceGuClutLoad", &gu_clut_load);
    reg.register_handler("scePaf", 0x03A5F19Eu, "sceGuCopyImage", &gu_copy_image);
    reg.register_handler("scePaf", 0x1EC56618u, "sceGuDrawArray", &gu_draw_array);
    reg.register_handler("scePaf", 0x20C15264u, "sceGuDrawBezier", &gu_draw_bezier);
    reg.register_handler("scePaf", 0x0AACD758u, "sceGuPatchDivide", &gu_patch_divide);
    reg.register_handler("scePaf", 0x07756601u, "sceGuPatchPrim", &gu_patch_prim);
    reg.register_handler("scePaf", 0x063853EBu, "sceGuSpriteMode", &gu_sprite_mode);
    reg.register_handler("scePaf", 0x052B67B0u, "sceGuDrawSprite", &gu_draw_sprite);
    reg.register_handler("scePaf", 0x056AD535u, "sceGuSetMatrix", &gu_set_matrix);
    reg.register_handler("scePaf", 0x026C11CDu, "sceGumMatrixMode", &gum_matrix_mode);
    reg.register_handler("scePaf", 0x032CBF6Eu, "sceGumLoadIdentity", &gum_load_identity);
    reg.register_handler("scePaf", 0x37458005u, "sceGumPushMatrix", &gum_push_matrix);
    reg.register_handler("scePaf", 0x040095CAu, "sceGumPopMatrix", &gum_pop_matrix);
    reg.register_handler("scePaf", 0x109EBF40u, "sceGumRotateX", &gum_rotate_x);
    reg.register_handler("scePaf", 0x03B2B8C3u, "sceGumRotateY", &gum_rotate_y);
    reg.register_handler("scePaf", 0x06CEC59Au, "sceGumRotateZ", &gum_rotate_z);
    reg.register_handler("scePaf", 0x03405024u, "sceGumTranslate", &gum_translate);
    reg.register_handler("scePaf", 0x138C6E08u, "sceGumScale", &gum_scale);
    reg.register_handler("scePaf", 0x05391F69u, "sceGumPerspective", &gum_perspective);
    reg.register_handler("scePaf", 0x0F2FD12Bu, "sceGumUpdateMatrix", &gum_update_matrix);
    reg.register_handler("scePaf", 0x0AC29BBCu, "sceGumDrawArray", &gum_draw_array);
    reg.register_handler("scePaf", 0x282D9C9Bu, "sceGumDrawSpline", &gum_draw_spline);
}

} // namespace anypsp::prx
