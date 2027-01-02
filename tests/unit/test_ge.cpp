// Display lists: the parser's jumps, calls and signals, the queue of sceGe, and drawing features
// that need more than a rectangle. The values were compared with recordings of a PSP.
#include "bench/ge_scenes.hpp"
#include "gpu/ge_parser.hpp"
#include "gpu/pixel_pipeline.hpp"
#include "gpu/shape_drawer.hpp"
#include "gpu/software_rasterizer.hpp"
#include "gpu/texture_check.hpp"
#include "gpu/worker_pool.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kList = 0x08900000u, kArgs = 0x08910000u, kContext = 0x08911000u;
constexpr uint32_t kVertices = 0x08920000u, kColor = 0x04088000u;
constexpr uint32_t kFinish = 0x0F000000u, kEnd = 0x0C000000u;

uint32_t signal(uint32_t behavior, uint32_t operand) { return 0x0E000000u | (behavior << 16) | (operand >> 16); }
uint32_t signal_end(uint32_t operand) { return kEnd | (operand & 0xFFFFu); }
uint32_t float_command(uint32_t command, float value) {
    return (command << 24) | (std::bit_cast<uint32_t>(value) >> 8);
}

struct Fixture {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    anypsp::gpu::SoftwareGeBackend ge;

    Fixture() {
        anypsp::prx::register_all_prx_modules(nids);
        ctx.mem = &mem;
        ctx.nids = &nids;
        ctx.r[29] = 0x08F00000u;
        ge.set_memory_reader([this](uint32_t addr) { return mem.read_u32(addr); });
        ge.set_host_memory([this](uint32_t addr, size_t size) -> uint8_t* {
            try {
                return mem.host_ptr(addr, size);
            } catch (const anypsp::MemoryAccessError&) {
                return nullptr;
            }
        });
    }
    uint32_t call(const char* library, const char* name, std::initializer_list<uint32_t> args = {}) {
        const auto* entry = nids.lookup(library, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented);
        if (!entry || !entry->implemented) return 0xDEADBEEFu;
        uint32_t reg = 4;
        for (const uint32_t arg : args) ctx.r[reg++] = arg;
        entry->handler(&ctx);
        return ctx.r[2];
    }
    uint32_t ge_call(const char* name, std::initializer_list<uint32_t> args = {}) {
        return call("sceGe_user", name, args);
    }
    void set_sdk(uint32_t version) { call("SysMemUserForUser", "sceKernelSetCompiledSdkVersion", {version}); }
    void write(uint32_t addr, const std::vector<uint32_t>& words) {
        mem.write_block(addr, words.data(), words.size() * 4u);
    }
    /// Runs the commands from kList on.
    anypsp::gpu::GeParserState run(const std::vector<uint32_t>& words, anypsp::gpu::GeBackend& backend) {
        write(kList, words);
        return anypsp::gpu::parse_ge_display_list(kList, 0, [this](uint32_t addr) { return mem.read_u32(addr); },
                                                  backend);
    }
};

/// The values a list gave to one register, in order.
std::vector<uint32_t> written(const anypsp::gpu::RecordingGeBackend& backend, uint8_t opcode) {
    std::vector<uint32_t> values;
    for (const auto& cmd : backend.commands)
        if (cmd.opcode == opcode) values.push_back(cmd.data);
    return values;
}

void test_calls(Fixture& f) {
    // Three nested calls: the GE does not take the third.
    f.write(kList + 0x100u, {0x5C000002u, 0x0A000200u, 0x5C000005u, 0x0B000000u});
    f.write(kList + 0x200u, {0x5C000003u, 0x0A000300u, 0x5C000004u, 0x0B000000u});
    f.write(kList + 0x300u, {0x5C0000FFu, 0x0B000000u});
    anypsp::gpu::RecordingGeBackend calls;
    f.run({0x5C000001u, 0x13000000u | (kList >> 8), 0x0A000100u, 0x5C000006u, kFinish, kEnd}, calls);
    EXPECT_TRUE(written(calls, 0x5C) == (std::vector<uint32_t>{1, 2, 3, 4, 5, 6}));

    // Signal calls keep the base address and have call levels of their own.
    const uint32_t target = kList + 0x400u;
    f.write(target, {0x100A0000u, 0x5C000002u, signal(0x12, 0), kEnd});
    anypsp::gpu::RecordingGeBackend absolute;
    const auto after = f.run({0x10080000u, signal(0x11, target), signal_end(target), 0x5C000003u, kFinish, kEnd}, absolute);
    EXPECT_TRUE(written(absolute, 0x5C) == (std::vector<uint32_t>{2, 3}));
    EXPECT_EQ(after.base_addr, 0x08000000u);
    EXPECT_EQ(written(absolute, 0x10).back(), 0x080000u); // the register reads as before the call

    // Relative to the signal, then to ORIGIN.
    anypsp::gpu::RecordingGeBackend relative;
    f.run({signal(0x13, 12), signal_end(12), 0x5C0000FFu, 0x5C000001u,
           0x14000000u, signal(0x15, 16), signal_end(16), 0x5C0000FFu, 0x5C000002u, kFinish, kEnd}, relative);
    EXPECT_TRUE(written(relative, 0x5C) == (std::vector<uint32_t>{1, 2}));
}

void test_signals(Fixture& f) {
    // SYNC lets the list run past the next FINISH.
    anypsp::gpu::RecordingGeBackend sync;
    const auto synced = f.run({signal(8, 0), kEnd, kFinish | 1u, kEnd, 0x5C000003u, kFinish | 2u, kEnd}, sync);
    EXPECT_EQ(sync.finish_count, 1u);
    EXPECT_EQ(synced.finish_token, 2u);
    EXPECT_EQ(written(sync, 0x5C).size(), size_t{1});

    // Signals for the program stop the list when its owner asks for that.
    f.write(kList, {signal(1, 0x12340000u), kEnd, 0x5C000001u, kFinish, kEnd});
    anypsp::gpu::RecordingGeBackend stopped;
    anypsp::gpu::GeParserState state;
    state.next_pc = kList;
    state.stop_at_signals = true;
    const auto read = [&](uint32_t addr) { return f.mem.read_u32(addr); };
    anypsp::gpu::resume_ge_display_list(state, 0, read, stopped);
    EXPECT_TRUE(state.signaled && !state.finished);
    EXPECT_EQ(state.cpu_signal, 0x011234u);
    EXPECT_EQ(state.next_pc, kList + 8u);
    anypsp::gpu::resume_ge_display_list(state, 0, read, stopped);
    EXPECT_TRUE(!state.signaled && state.finished);
}

void test_queue(Fixture& f) {
    const uint32_t none = 0xFFFFFFFFu;
    f.set_sdk(0);
    f.ge_call("sceGeBreak", {1, 0});
    EXPECT_EQ(f.ge_call("sceGeContinue"), 0u); // nothing to continue is no error
    EXPECT_EQ(f.ge_call("sceGeBreak", {2, 0}), 0x80000107u);
    EXPECT_EQ(f.ge_call("sceGeBreak", {0, 0x7FFFFFF0u}), 0x80000023u);
    f.write(kList, {0x5C000001u, kFinish, kEnd, 0, 0x5C000002u, kFinish, kEnd});

    // 64 lists fit. Only waiting ones can be taken out.
    std::vector<uint32_t> ids;
    for (int i = 0; i < 64; ++i) ids.push_back(f.ge_call("sceGeListEnQueue", {kList, kList, none, 0}));
    EXPECT_EQ(f.ge_call("sceGeListEnQueue", {kList, kList, none, 0}), 0x80000022u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {ids[0], 1}), 3u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {ids[1], 1}), 1u);
    EXPECT_EQ(f.ge_call("sceGeDrawSync", {1}), 3u);
    EXPECT_EQ(f.ge_call("sceGeListDeQueue", {ids[0]}), 0x80000021u);
    EXPECT_EQ(f.ge_call("sceGeListDeQueue", {ids[1]}), 0u);
    EXPECT_EQ(f.ge_call("sceGeListDeQueue", {ids[1]}), 0x80000100u);
    EXPECT_EQ(f.ge_call("sceGeListEnQueueHead", {kList, 0, none, 0}), 0x800001FEu); // the first one runs
    EXPECT_EQ(f.ge_call("sceGeBreak", {1, 0}), 0u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {ids[0], 1}), 0x80000100u);
    EXPECT_EQ(f.ge_call("sceGeDrawSync", {1}), 0u);

    // A broken list lets another one pass and goes on after it.
    const uint32_t first = f.ge_call("sceGeListEnQueue", {kList, kList, none, 0});
    EXPECT_EQ(f.ge_call("sceGeContinue"), 0xFFFFFFFFu); // it is not paused
    EXPECT_EQ(f.ge_call("sceGeBreak", {0, 0}), first);
    EXPECT_EQ(f.ge_call("sceGeBreak", {0, 0}), 0x80000021u);
    EXPECT_EQ(f.ge_call("sceGeListUpdateStallAddr", {first, 0}), 0u);
    const uint32_t second = f.ge_call("sceGeListEnQueueHead", {kList + 16u, kList + 16u, none, 0});
    EXPECT_EQ(f.ge_call("sceGeListSync", {first, 1}), 4u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {second, 1}), 4u);
    EXPECT_EQ(f.ge_call("sceGeContinue"), 0u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {second, 1}), 3u);
    EXPECT_EQ(f.ge_call("sceGeListUpdateStallAddr", {second, 0}), 0u);
    EXPECT_EQ(f.ge_call("sceGeGetCmd", {0x5C}), 0x5C000001u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {first, 1}), 0u);
    EXPECT_EQ(f.ge_call("sceGeListUpdateStallAddr", {first, 0}), 0x80000020u);
    EXPECT_EQ(f.ge_call("sceGeDrawSync", {0}), 0u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {first, 1}), 0x80000100u); // forgotten
    EXPECT_EQ(f.ge_call("sceGeGetCmd", {256}), 0x80000102u);

    // Newer programs cannot queue an address twice, by whatever mirror.
    f.set_sdk(0x02000010u);
    f.ge_call("sceGeListEnQueue", {kList, kList, none, 0});
    EXPECT_EQ(f.ge_call("sceGeListEnQueue", {kList | 0x40000000u, 0, none, 0}), 0x80000021u);
    EXPECT_EQ(f.ge_call("sceGeContinue"), 0x80000020u);
    f.ge_call("sceGeBreak", {1, 0});
    f.set_sdk(0);

    // A stall address does not reach the GE between a PAUSE signal and the next FINISH.
    f.write(kList, {signal(3, 0), kEnd, 0x5C000003u, kFinish, kEnd, 0x5C000004u, kFinish, kEnd});
    const uint32_t paused = f.ge_call("sceGeListEnQueue", {kList, kList + 8u, none, 0});
    EXPECT_EQ(f.ge_call("sceGeContinue"), 0x80000021u); // not there yet
    EXPECT_EQ(f.ge_call("sceGeListUpdateStallAddr", {paused, 0}), 0u);
    EXPECT_EQ(f.ge_call("sceGeListSync", {paused, 1}), 4u);
    EXPECT_EQ(f.ge_call("sceGeDrawSync", {1}), 2u);
    EXPECT_EQ(f.ge_call("sceGeContinue"), 0x80000021u); // still not
    EXPECT_EQ(f.ge_call("sceGeBreak", {1, 0}), 0u);

    // A signal nobody knows stops the GE for good.
    f.write(kList, {signal(0xEE, 0), kEnd, kFinish, kEnd});
    const uint32_t stuck = f.ge_call("sceGeListEnQueue", {kList, 0, none, 0});
    EXPECT_EQ(f.ge_call("sceGeListSync", {stuck, 1}), 2u);
    EXPECT_EQ(f.ge_call("sceGeBreak", {1, 0}), 0u);
}

void test_context(Fixture& f) {
    const uint32_t none = 0xFFFFFFFFu;
    // Size, context, stack depth and stacks. The registers return to their old values with the list's end.
    f.write(kArgs, {16, kContext, 256, 0});
    EXPECT_EQ(f.ge_call("sceGeListEnQueue", {kList, kList, none, kArgs}), 0x80000104u);
    f.write(kArgs, {16, kContext, 0, 0});
    f.write(kList, {0x17000000u, 0x3A000000u, 0x3B000011u, 0x10080000u, 0x01123450u, kFinish, kEnd});
    f.ge_call("sceGeListEnQueue", {kList, 0, none, 0});
    f.write(kList, {0x17000001u, 0x3A000000u, 0x3B000022u, 0x01FFFFF0u, 0, kFinish, kEnd});
    const uint32_t id = f.ge_call("sceGeListEnQueue", {kList, kList + 16u, none, kArgs});
    EXPECT_EQ(f.ge_call("sceGeGetCmd", {0x17}), 0x17000001u);
    EXPECT_EQ(f.mem.read_u32(kContext + 26u * 4u), 0x17000000u);
    EXPECT_EQ(f.mem.read_u32(kContext + 5u * 4u), 0x08123450u); // the vertex address in full
    EXPECT_EQ(f.ge_call("sceGeSaveContext", {kContext + 0x1000u}), 0xFFFFFFFFu); // the GE is busy
    EXPECT_EQ(f.ge_call("sceGeRestoreContext", {kContext}), 0x80000021u);
    EXPECT_EQ(f.ge_call("sceGeListUpdateStallAddr", {id, 0}), 0u);
    EXPECT_EQ(f.ge_call("sceGeGetCmd", {0x17}), 0x17000000u);
    EXPECT_EQ(f.ge_call("sceGeGetMtx", {8, kArgs + 64u}), 0u);
    EXPECT_EQ(f.mem.read_u32(kArgs + 64u), 0x11u);
    f.mem.write_u32(kContext + 0x1000u + 386u * 4u, 0xCCCCCCCCu);
    EXPECT_EQ(f.ge_call("sceGeSaveContext", {kContext + 0x1000u}), 0u);
    EXPECT_EQ(f.mem.read_u32(kContext + 0x1000u + 5u * 4u), 0x08123450u);
    EXPECT_EQ(f.mem.read_u32(kContext + 0x1000u + 386u * 4u), 0xCCCCCCCCu); // past the end of the context
    f.ge_call("sceGeDrawSync", {0});
}

const std::vector<uint32_t> kTarget = {
    0x9C088000u, 0x9D040200u, 0xD2000003u, // kColor, 512 wide, 8888
    0x9E110000u, 0x9F040200u, 0xD4000000u, 0xD5000000u | (271u << 10) | 479u,
    0x15000000u, 0x16000000u | (271u << 10) | 479u,
};
/// Coordinates from -1 to 1 cover the first 16x16 pixels.
const std::vector<uint32_t> kSmallView = {
    float_command(0x42, 8.0f), float_command(0x43, -8.0f), float_command(0x44, 0.0f), float_command(0x45, 2048.0f),
    float_command(0x46, 2048.0f), float_command(0x47, 0.0f), 0x4C000000u | (2040u << 4), 0x4D000000u | (2040u << 4),
    0x1C000001u,
};

std::vector<uint32_t> join(std::initializer_list<std::vector<uint32_t>> parts) {
    std::vector<uint32_t> all;
    for (const auto& part : parts) all.insert(all.end(), part.begin(), part.end());
    return all;
}

std::vector<uint32_t> identity_matrices() {
    std::vector<uint32_t> words;
    for (const auto& [command, columns] : {std::pair{0x3Au, 3u}, {0x3Cu, 3u}, {0x3Eu, 4u}}) {
        words.push_back(command << 24);
        for (uint32_t i = 0; i < 4u * columns; ++i)
            words.push_back(float_command(command + 1u, i % columns == i / columns ? 1.0f : 0.0f));
    }
    return words;
}

/// The GE lights a pixel where a line leaves the diamond around its center.
void test_line_pixels() {
    anypsp::gpu::DrawState state;
    state.target.columns = state.target.rows = 16;
    state.scissor_x1 = state.scissor_y1 = 15;
    state.surface_width = 16;
    const auto line = [&](float x0, float y0, float x1, float y1) {
        anypsp::gpu::ScreenVertex a, b;
        a.x = x0, a.y = y0, b.x = x1, b.y = y1;
        a.color = {0.0f, 0.0f, 0.0f, 255.0f};
        b.color = {160.0f, 0.0f, 0.0f, 255.0f};
        anypsp::gpu::Shape shape;
        std::vector<anypsp::gpu::LinePixel> pixels;
        if (anypsp::gpu::make_line(state, a, b, shape)) anypsp::gpu::line_pixels(shape, 0, 15, pixels);
        return pixels;
    };
    const auto across = line(1.5f, 2.5f, 5.5f, 2.5f); // it ends inside the last diamond
    EXPECT_EQ(across.size(), 4u);
    for (size_t i = 0; i < across.size(); ++i) {
        EXPECT_EQ(across[i].x, static_cast<int32_t>(i) + 1);
        EXPECT_EQ(across[i].y, 2);
        EXPECT_EQ(across[i].values[0], static_cast<float>(i) * 40.0f);
    }
    EXPECT_EQ(line(5.5f, 2.5f, 1.5f, 2.5f).size(), 4u); // the other way it leaves out the other end
    EXPECT_EQ(line(5.5f, 2.5f, 1.5f, 2.5f)[0].x + line(5.5f, 2.5f, 1.5f, 2.5f)[3].x, 7); // in any order: 2 to 5
    EXPECT_EQ(line(3.25f, 3.5f, 3.75f, 3.5f).size(), 0u); // never leaves the diamond
    EXPECT_EQ(line(3.5f, 3.5f, 4.0f, 3.5f).size(), 1u);   // its border is outside on the right
    EXPECT_EQ(line(2.0f, 2.0f, 2.0f, 2.0f).size(), 0u);

    state.regs[0x25] = 1; // smooth lines: the distance from the center becomes the alpha
    EXPECT_EQ(line(1.5f, 2.5f, 5.5f, 2.5f)[1].values[3], 128.0f);
    EXPECT_EQ(line(1.5f, 2.75f, 5.5f, 2.75f)[1].values[3], 64.0f);
}

/// Each step of the lights rounds like the GE.
/// Pixels past the width of a row are in the memory of the next one.
void test_wide_shapes() {
    anypsp_test::Scene s(1);
    s.set(0x9D, 64 | (0x04 << 16));
    s.vertex(0, 0, 0xFF0000FF, 60, 10, 0);
    s.vertex(1, 1, 0xFF0000FF, 70, 11, 0);
    s.draw(6, true);
    s.ge.on_finish();
    s.ge.flush();
    const auto pixel = [&](uint32_t x, uint32_t y) { return s.mem.read_u32(0x04000000u + (y * 64u + x) * 4u) & 0xFFFFFFu; }; // the rest is the stencil
    EXPECT_EQ(pixel(59, 10), 0u);
    EXPECT_EQ(pixel(60, 10), 0xFFu);
    EXPECT_EQ(pixel(63, 10), 0xFFu);
    EXPECT_EQ(pixel(0, 11), 0xFFu);
    EXPECT_EQ(pixel(5, 11), 0xFFu);
    EXPECT_EQ(pixel(6, 11), 0u);

    // 64 pixels of 32 bits have as many bytes as 128 of 16 bits. What is drawn later still has to win.
    s.ge.set_deferred(true);
    s.ge.set_threads(4);
    s.set(0xD2, 1);
    s.set(0x9D, 128 | (0x04 << 16));
    s.vertex(0, 0, 0xFFFFFFFF, 0, 0, 0);
    s.vertex(1, 1, 0xFFFFFFFF, 128, 200, 0);
    s.draw(6, true);
    s.set(0xD2, 3);
    s.set(0x9D, 64 | (0x04 << 16));
    s.vertex(0, 0, 0xFF0000FF, 64, 0, 0);
    s.vertex(1, 1, 0xFF0000FF, 128, 199, 0);
    s.draw(6, true);
    s.ge.on_finish();
    s.ge.flush();
    EXPECT_EQ(pixel(63, 0), 0xFF7FFFu);
    uint32_t wrong = 0;
    for (uint32_t i = 64; i < 64 * 200; ++i) wrong += pixel(i, 0) != 0xFFu;
    EXPECT_EQ(wrong, 0u);
}

void test_light_steps(Fixture& f) {
    struct Vertex { float nx, ny, nz, x, y, z; };
    const Vertex corners[3] = {{0, 0, 2, -1, -1, 0}, {0, 0, 2, 3, -1, 0}, {0, 0, 2, -1, 3, 0}}; // normals of any length
    f.mem.write_block(kVertices, corners, sizeof(corners));
    const auto color = [&](uint32_t type, float falloff) {
        f.run(join({kTarget, kSmallView, identity_matrices(),
                    {0x120001E0u, 0x10080000u, 0x01920000u, 0x17000001u, 0x18000001u, 0x5F000000u | type, float_command(0x63, 0.0f),
                     float_command(0x64, 0.0f), float_command(0x65, 1000.0f), float_command(0x7B, falloff), float_command(0x7C, 0.0f),
                     float_command(0x7D, 0.0f), 0x53000000u, 0x54000000u, 0x550000FFu, 0x56FFFFFFu, 0x5C000000u, 0x8F000000u, 0x90804020u,
                     0x04030003u, 0x17000000u, 0x18000000u, kFinish, kEnd}}), f.ge);
        return f.mem.read_u32(kColor + (4u * 512u + 4u) * 4u) & 0xFFFFFFu;
    };
    EXPECT_EQ(color(0u, 1.0f), 0x804020u);      // far away, straight above
    EXPECT_EQ(color(0x100u, 1.0f), 0x804020u);  // near
    EXPECT_EQ(color(0x100u, 2.0f), 0x402010u);  // half as bright
}

void test_curves_and_bounds(Fixture& f) {
    struct Vertex { uint32_t color; float x, y, z; };
    std::vector<Vertex> patch;
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column)
            patch.push_back({0xFF3366CCu, column / 1.5f - 1.0f, row / 1.5f - 1.0f, 0.0f});
    f.mem.write_block(kVertices, patch.data(), patch.size() * sizeof(Vertex));
    const std::vector<uint32_t> vertices = {0x1200019Cu, 0x10080000u, 0x01920000u}; // color 8888, float position
    for (const uint32_t curve : {0x05000404u, 0x060F0404u}) { // bezier, spline with open ends
        f.mem.write_u32(kColor + (8u * 512u + 8u) * 4u, 0u);
        const auto state = f.run(join({kTarget, kSmallView, identity_matrices(), vertices,
                                       {0x36000404u, 0x37000000u, curve, kFinish, kEnd}}), f.ge);
        EXPECT_EQ(f.mem.read_u32(kColor + (8u * 512u + 8u) * 4u) & 0xFFFFFFu, 0x3366CCu);
        EXPECT_EQ(f.mem.read_u32(kColor + (8u * 512u + 20u) * 4u), 0u);
        EXPECT_EQ(state.vaddr, kVertices + 16u * 16u); // the control points were used up
    }

    // A surface is culled like the triangle of its first control point, the one in the next row, and the one beside
    // the first. The front that the register for patches chooses only turns the normals around.
    const auto drawn = [&](uint32_t draw, uint32_t cull, uint32_t patch_front) {
        for (uint32_t y = 0; y < 16u; ++y)
            for (uint32_t x = 0; x < 16u; ++x) f.mem.write_u32(kColor + (y * 512u + x) * 4u, 0u);
        f.run(join({kTarget, kSmallView, identity_matrices(), vertices,
                    {0x36000404u, 0x37000000u, 0x1D000001u, 0x9B000000u | cull, 0x38000000u | patch_front, draw, 0x1D000000u, kFinish, kEnd}}), f.ge);
        uint32_t seen = 0;
        for (uint32_t y = 0; y < 16u; ++y)
            for (uint32_t x = 0; x < 16u; ++x) seen |= f.mem.read_u32(kColor + (y * 512u + x) * 4u);
        return seen != 0u;
    };
    const Vertex triangle[3] = {patch[0], patch[12], patch[3]};
    f.mem.write_block(kVertices, triangle, sizeof(triangle));
    const std::array<bool, 2> visible = {drawn(0x04030003u, 0u, 0u), drawn(0x04030003u, 1u, 0u)};
    EXPECT_TRUE(visible[0] != visible[1]);
    f.mem.write_block(kVertices, patch.data(), patch.size() * sizeof(Vertex));
    for (const uint32_t curve : {0x05000404u, 0x060F0404u})
        for (const uint32_t cull : {0u, 1u})
            for (const uint32_t front : {0u, 1u}) EXPECT_EQ(drawn(curve, cull, front), visible[cull]);

    // BJUMP skips a drawing whose bounding box is out of the picture.
    for (const float x : {0.0f, -3.0f}) {
        const float box[2][3] = {{x, 0.0f, 0.0f}, {x, 0.5f, 0.0f}};
        f.mem.write_block(kVertices, box, sizeof(box));
        auto list = join({kTarget, kSmallView, identity_matrices(), {0x12000180u, 0x10080000u, 0x01920000u, 0x07000002u}});
        const uint32_t skip_to = kList + (static_cast<uint32_t>(list.size()) + 2u) * 4u;
        list.insert(list.end(), {0x09000000u | (skip_to & 0xFFFFFFu), 0x5C000001u, kFinish, kEnd});
        const auto state = f.run(list, f.ge);
        EXPECT_EQ(state.commands_executed, static_cast<uint32_t>(list.size()) - (x == 0.0f ? 0u : 1u));
    }
}

void test_pixels(Fixture& f) {
    struct Vertex { uint32_t color; int16_t x, y, z, pad; };
    const Vertex corners[2] = {{0xFF808080u, 0, 0, 0, 0}, {0xFF808080u, 8, 8, 0, 0}};
    f.mem.write_block(kVertices, corners, sizeof(corners));
    const std::vector<uint32_t> rectangle = {0x1280011Cu, 0x10080000u, 0x01920000u, 0x04060002u, kFinish, kEnd};
    // Dithering adds +7 to the first and -8 to the second pixel before the color loses its low bits.
    f.run(join({kTarget, {0xD2000000u, 0x20000001u, 0xE2000087u}, rectangle}), f.ge);
    EXPECT_EQ(f.mem.read_u16(kColor) & 31u, 16u);
    EXPECT_EQ(f.mem.read_u16(kColor + 2u) & 31u, 15u);
    f.run({0x20000000u, kFinish, kEnd}, f.ge);

    // A row copied onto itself 16 bytes further on is read 64 bytes at a time.
    for (uint32_t i = 0; i < 512; ++i) f.mem.write_u8(kVertices + i, static_cast<uint8_t>(i < 16 ? i : 0xFF));
    const uint32_t low = kVertices & 0xFFFFFFu;
    const std::vector<uint32_t> copy = {0xB2000000u | low, 0xB3080100u, 0xB4000000u | (low + 16u), 0xB5080100u,
                                        0xEB000000u, 0xEC000000u, 0xEE00007Fu, 0xEA000000u, kFinish, kEnd};
    f.run(copy, f.ge);
    EXPECT_EQ(f.mem.read_u8(kVertices + 16u + 5u), 5u);
    EXPECT_EQ(f.mem.read_u8(kVertices + 32u + 5u), 0xFFu);

    // The mirrors of video memory: the second is a plain copy, the others reorder what they show.
    f.mem.write_u32(0x04000100u, 0x12345678u);
    EXPECT_EQ(f.mem.read_u32(0x04400100u), 0x12345678u);

    // They reorder memory only inside blocks, which the drawing threads rely on.
    for (const uint32_t width : {0u, 0x200u, 0x400u, 0x800u, 0x1000u}) {
        f.mem.set_vram_translation(width);
        const uint32_t block = f.mem.vram_mirror_block();
        uint32_t outside = 0;
        const uint8_t* start = f.mem.host_ptr(0x04000000u, 4);
        for (const uint32_t mirror : {0x04200000u, 0x04600000u}) {
            for (uint32_t at = 0; at < 0x40000u; at += 32u) {
                const auto real = static_cast<uint32_t>(f.mem.host_ptr(mirror + at, 4) - start);
                if (real / block != at / block) ++outside;
            }
        }
        EXPECT_EQ(outside, 0u);
    }
    f.mem.set_vram_translation(0x400u);
}

/// Shapes that wait and are drawn by several threads give the same picture as one after the other.
void test_threads() {
    for (uint32_t seed = 1; seed <= 60; ++seed) {
        anypsp_test::Scene at_once(seed), shared(seed);
        shared.ge.set_deferred(true);
        shared.ge.set_threads(4);
        EXPECT_EQ(anypsp_test::draw_random(at_once), anypsp_test::draw_random(shared));
        EXPECT_EQ(at_once.ge.pixels_written(), shared.ge.pixels_written());
    }

    // A decoded texture is used again only while its data and palette are the same.
    anypsp_test::Scene s(1);
    s.set(0x1E, 1);
    s.texture(0, 5, 4, 4, false);
    const auto first_texel = [&] {
        s.set(0xCB, 0);
        s.set(0xC4, 32);
        s.vertex(0, 0, 0xFFFFFFFF, 0, 0, 0);
        s.vertex(1, 1, 0xFFFFFFFF, 16, 16, 0);
        s.draw(6, true);
        return s.mem.read_u32(0x04000000u) & 0xFFFFFFu;
    };
    s.mem.write_u32(anypsp_test::kPalette, 0xFF112233u);
    s.mem.write_u32(anypsp_test::kPalette + 4, 0xFF445566u);
    s.mem.write_u8(anypsp_test::kTextures, 0);
    EXPECT_EQ(first_texel(), 0x112233u);
    s.mem.write_u8(anypsp_test::kTextures, 1);
    EXPECT_EQ(first_texel(), 0x445566u);
    s.mem.write_u32(anypsp_test::kPalette + 4, 0xFF778899u);
    EXPECT_EQ(first_texel(), 0x778899u);
    s.mem.write_u8(anypsp_test::kTextures, 0);
    EXPECT_EQ(first_texel(), 0x112233u);
}

/// Microseconds that a PSP at 222 MHz would need for full-screen pictures, compared with what was measured on one
/// (pspautotests gpu/timing), and for vertices (PSPBench, 333 MHz).
void test_drawing_time(Fixture& f) {
    const auto close = [](double value, double measured, double part) { return std::fabs(value - measured) <= measured * part; };
    constexpr uint32_t kTexture = 0x08A00000u;
    const auto picture = [&](uint32_t format, uint32_t target, uint32_t width, bool in_vram, uint32_t clear) {
        std::vector<uint16_t> corners;
        for (uint32_t x = 0; x < 480u; x += width) {
            const auto left = static_cast<uint16_t>(x), right = static_cast<uint16_t>(std::min(480u, x + width));
            corners.insert(corners.end(), {left, 0, left, 0, 0, right, 272, right, 272, 0});
        }
        f.mem.write_block(kVertices, corners.data(), corners.size() * 2u);
        const uint32_t texture = in_vram ? 0x04110000u : kTexture;
        std::vector<uint32_t> list{0x9C000000u, 0x9D040200u, 0x9E198000u, 0x9F040200u, 0xD2000000u | target, 0xD4000000u,
                                   0xD5000000u | (271u << 10) | 479u, 0xD3000000u | clear, clear != 0u ? 0x1E000000u : 0x1E000001u,
                                   0xA0000000u | (texture & 0xFFFFFFu), 0xA8000200u | ((texture >> 8) & 0xF0000u),
                                   0xB8000909u, 0xC2000000u, 0xC3000000u | format, 0xC6000000u, 0xCB000000u,
                                   0x12000000u | 2u | (2u << 7) | (1u << 23), 0x10080000u,
                                   0x01000000u | (kVertices & 0xFFFFFFu)};
        for (uint32_t x = 0; x < 480u; x += width) list.push_back(0x04060002u);
        list.insert(list.end(), {kFinish, kEnd});
        f.ge.take_time();
        f.run(list, f.ge);
        return f.ge.take_time() * 1.5 / 1000.0;
    };
    EXPECT_TRUE(close(picture(3, 3, 32, false, 0), 8650.0, 0.05));
    EXPECT_TRUE(close(picture(3, 3, 480, false, 0), 65700.0, 0.05));
    EXPECT_TRUE(close(picture(0, 0, 32, false, 0), 4560.0, 0.05));
    EXPECT_TRUE(close(picture(0, 0, 480, true, 0), 5000.0, 0.05));
    EXPECT_TRUE(close(picture(0, 0, 480, false, 0x101), 490.0, 0.05));
    EXPECT_TRUE(close(picture(3, 3, 480, false, 0x101), 690.0, 0.05));
    EXPECT_TRUE(close(picture(3, 3, 480, false, 0x501), 1020.0, 0.05));

    const auto vertices = [&](uint32_t type, uint32_t count, const std::vector<uint32_t>& state = {}) {
        std::vector<uint32_t> list{0x17000000u, 0x1E000000u, 0xD3000000u, 0x12000000u | type, 0x10080000u,
                                   0x01000000u | (kTexture & 0xFFFFFFu)};
        list.insert(list.end(), state.begin(), state.end());
        list.insert(list.end(), {0x04040000u | count, kFinish, kEnd}); // all at the same place: nothing to fill
        f.ge.take_time();
        f.run(list, f.ge);
        return count / (f.ge.take_time() / 1000.0); // million a second
    };
    constexpr uint32_t kShort = 2u << 7, kFloat = 3u << 7;
    EXPECT_TRUE(close(vertices(kShort, 20000), 33.0, 0.02));
    EXPECT_TRUE(close(vertices(kFloat, 20000), 31.1, 0.05));
    EXPECT_TRUE(close(vertices(kFloat | 3u | (3u << 5), 20000), 15.7, 0.03));
    EXPECT_TRUE(close(vertices(kShort | (1u << 9), 20000), 16.1, 0.25));             // one bone
    EXPECT_TRUE(close(vertices(kShort | (1u << 9) | (3u << 14), 20000), 5.3, 0.1)); // four
    const double sun = 1000.0 / vertices(kShort, 20000, {0x17000001u, 0x18000001u, 0x5F000000u}) -
                       1000.0 / vertices(kShort, 20000);
    EXPECT_TRUE(close(sun, 17.0, 0.05));

    // Full-screen copies from main memory to video memory at 222 MHz.
    f.ge.take_time();
    f.run({0xB2000000u | (kTexture & 0xFFFFFFu), 0xB3080200u, 0xB4000000u, 0xB5040200u, 0xEB000000u, 0xEC000000u,
           0xEE000000u | (271u << 10) | 479u, 0xEA000001u, kFinish, kEnd}, f.ge);
    EXPECT_TRUE(close(f.ge.take_time() * 1.5 / 1000.0, 1.695 + 272.0 * 30.0 * 0.355, 0.02));
}

/// Shapes wait for each other, until somebody looks at video memory.
void test_waiting_shapes(Fixture& f) {
    f.ge_call("sceGeBreak", {1, 0});
    const uint32_t through = (7u << 2) | (2u << 7) | (1u << 23); // color, 16-bit position
    // Two corners of a square of 16 pixels, each a color and three numbers of 16 bits.
    f.write(kVertices, {0xFF0000FFu, 0u, 0u, 0xFF0000FFu, 0x00100010u, 0u, 0xFF00FF00u, 0u, 0u, 0xFF00FF00u, 0x00100010u, 0u});
    const uint32_t square = 0x04060002u;
    f.write(kList, {0x9C000000u | (kColor & 0xFFFFFFu), 0x9D040200u, 0xD2000003u, 0xD4000000u, 0xD5000000u | (271u << 10) | 479u,
                    0x12000000u | through, 0x10080000u, 0x01000000u | (kVertices & 0xFFFFFFu), square, square, kFinish, kEnd});
    f.mem.write_u32(kColor, 0);
    const uint32_t id = f.ge_call("sceGeListEnQueue", {kList, kList + 9u * 4u, 0xFFFFFFFFu, 0});
    EXPECT_EQ(f.mem.read_u32(kColor) & 0xFFFFFFu, 0x0000FFu);
    EXPECT_EQ(f.mem.read_u32(kColor + 16u * 4u), 0u);
    EXPECT_EQ(f.ge_call("sceGeListUpdateStallAddr", {id, 0}), 0u);
    EXPECT_EQ(f.mem.read_u32(kColor + 15u * 4u) & 0xFFFFFFu, 0x00FF00u);
    f.ge_call("sceGeBreak", {1, 0});
}

/// Layers at the same depth cover each other completely, even when they are cut into triangles differently.
void test_equal_depth(Fixture& f) {
    f.ge_call("sceGeBreak", {1, 0});
    const uint32_t through = (7u << 2) | (2u << 7) | (1u << 23);
    constexpr uint32_t kDepth = 51111u; // not a number that a float divides well
    constexpr uint32_t kRed = 0xFF0000FFu, kGreen = 0xFF00FF00u;
    const auto corner = [](uint32_t color, uint32_t x, uint32_t y) { return std::vector<uint32_t>{color, x | (y << 16), kDepth}; };
    f.write(kVertices, join({corner(kRed, 0, 0), corner(kRed, 470, 0), corner(kRed, 0, 270),
                             corner(kGreen, 0, 0), corner(kGreen, 333, 0), corner(kGreen, 0, 191)}));
    const uint32_t triangle = 0x04030003u;
    f.write(kList, {0x9C000000u | (kColor & 0xFFFFFFu), 0x9D040200u, 0x9E110000u, 0x9F040200u, 0xD2000003u, 0xD4000000u,
                    0xD5000000u | (271u << 10) | 479u, 0xDE000001u, 0x23000001u, 0xE7000000u, 0x12000000u | through,
                    0x10080000u, 0x01000000u | (kVertices & 0xFFFFFFu), triangle, 0xDE000005u, triangle,
                    0x23000000u, kFinish, kEnd});
    f.ge_call("sceGeListEnQueue", {kList, 0, 0xFFFFFFFFu, 0});
    uint32_t red = 0, green = 0;
    for (uint32_t y = 0; y < 90u; ++y) {
        for (uint32_t x = 0; x < 160u; ++x) {
            const uint32_t color = f.mem.read_u32(kColor + (y * 512u + x) * 4u) & 0xFFFFFFu;
            red += color == 0x0000FFu ? 1u : 0u;
            green += color == 0x00FF00u ? 1u : 0u;
        }
    }
    EXPECT_EQ(red, 0u);
    EXPECT_EQ(green, 160u * 90u);
    f.ge_call("sceGeBreak", {1, 0});
}

/// Programs also copy pictures over what the card has, for example those of a video, at any time after
/// the last one was shown.
void test_copied_pictures() {
    std::string problem;
    const auto drawer = anypsp::gpu::make_shape_drawer(problem);
    if (!drawer) return; // no graphics card here
    std::vector<uint8_t> vram(anypsp::gpu::ShapeDrawer::kVramSize);
    if (drawer->set_quality(1, false, vram.data()) != 1u) return;
    std::vector<uint32_t> shown;
    for (const uint8_t value : std::array<uint8_t, 3>{0x20, 0x90, 0x50}) {
        std::fill(vram.begin(), vram.begin() + 0x4000, value);
        EXPECT_TRUE(drawer->read_picture({0, 256, 3, 64, 8}, vram.data(), shown));
        EXPECT_EQ(shown.size(), 64u * 8u);
        EXPECT_EQ(shown.front() & 0xFFFFFFu, value * 0x010101u);
        EXPECT_EQ(shown.back() & 0xFFFFFFu, value * 0x010101u);
    }
}

/// A file of compiled shaders that is damaged or cannot be written changes nothing.
void test_shader_file() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "anypsp_shader_test", file = folder / "shaders.bin";
    std::filesystem::create_directories(folder);
    std::ofstream(file, std::ios::binary) << "these are forty bytes but not any shaders";
    std::string problem;
    if (!anypsp::gpu::make_shape_drawer(problem, file)) return; // no graphics card here
    EXPECT_TRUE(problem.empty());
    EXPECT_TRUE(anypsp::gpu::make_shape_drawer(problem, folder / "no such folder" / "shaders.bin") != nullptr);
    std::error_code error;
    std::filesystem::remove(file, error);
    std::filesystem::remove(folder, error);
}

/// The screenshot key also compares the textures on the card with what was sent there.
void test_texture_check() {
    using namespace anypsp::gpu;
    TextureCheck check;
    EXPECT_EQ(texture_report(check), std::string("no textures on the graphics card\n"));
    check.compared = 12;
    EXPECT_EQ(texture_report(check), std::string("12 textures on the graphics card, none is damaged\n"));
    const auto original = std::make_shared<MipLevel>();
    original->width = 64;
    original->height = 16;
    original->rgba.assign(64u * 16u, 7u);
    auto found = original->rgba;
    EXPECT_TRUE(!compare_texture(found, original, 4096, check));
    for (size_t i = 0; i < found.size(); ++i) found[i] += (i / 256u) % 2u == 0u ? 1u : 0u;
    EXPECT_TRUE(compare_texture(found, original, 4096, check));
    EXPECT_EQ(texture_report(check), std::string("14 textures on the graphics card, 1 damaged\n"
                                                 "  1: 64 x 16 at 4096, 512 of 1024 texels, blocks of 256: #.#.\n"));

    std::string problem;
    const auto drawer = make_shape_drawer(problem);
    if (!drawer) return; // test_looks() says why
    std::vector<uint8_t> vram(ShapeDrawer::kVramSize);
    if (drawer->set_quality(1, false, vram.data()) != 1u) return;
    EXPECT_EQ(drawer->check_textures().compared, 0u);
    DrawState state;
    state.target = {vram.data(), nullptr, 64u * 4u, 0u, 3u, 64, 16};
    state.scissor_x1 = 63;
    state.scissor_y1 = 15;
    state.through = state.textured = true;
    state.mips[0] = original;
    state.mip_count = 1;
    state.prepare();
    ScreenVertex corner{}, other{};
    other.x = 64.0f;
    other.y = 16.0f;
    Shape shape;
    EXPECT_TRUE(make_sprite(state, corner, other, shape));
    shape.state = &state;
    EXPECT_TRUE(drawer->draw(&shape, 1, 0, vram.data()));
    const TextureCheck good = drawer->check_textures();
    EXPECT_EQ(good.compared, 1u);
    EXPECT_TRUE(good.damaged.empty());
    original->rgba[300] ^= 1u; // now the card has something else
    const TextureCheck bad = drawer->check_textures();
    EXPECT_EQ(bad.compared, 1u);
    EXPECT_EQ(bad.damaged.size(), 1u);
    if (!bad.damaged.empty()) EXPECT_EQ(bad.damaged[0].found[300], 7u);
}

/// What the user can choose to look better than on a PSP.
void test_looks() {
    std::string problem;
    const auto drawer = anypsp::gpu::make_shape_drawer(problem);
    if (!drawer) {
        std::cout << "Without the graphics card: " << problem << "\n";
        return;
    }
    constexpr uint32_t kWidth = 64, kHeight = 32;
    std::vector<uint8_t> vram(anypsp::gpu::ShapeDrawer::kVramSize);
    if (drawer->set_quality(1, false, vram.data()) != 1u) return;
    const auto show = [&](const auto& light, bool edges, uint32_t crispness) {
        for (uint32_t y = 0; y < kHeight; ++y) {
            for (uint32_t x = 0; x < kWidth; ++x) std::fill_n(vram.begin() + (y * kWidth + x) * 4u, 4, static_cast<uint8_t>(light(x, y)));
        }
        std::vector<uint32_t> out;
        drawer->set_look({edges, crispness, 1, 0, 0, 0});
        EXPECT_TRUE(drawer->read_picture({0, kWidth * 4u, 3, kWidth, kHeight}, vram.data(), out));
        std::vector<int> red(kWidth * kHeight);
        for (size_t i = 0; i < std::min(out.size(), red.size()); ++i) red[i] = static_cast<int>(out[i] & 255u);
        return red;
    };
    const auto at = [](const std::vector<int>& picture, uint32_t x, uint32_t y) { return picture[y * kWidth + x]; };

    // A line that goes down one pixel every eight becomes a slope: it gets lighter toward the end of a step.
    const auto stairs = [](uint32_t x, uint32_t y) { return y * 8u < x ? 200u : 0u; };
    EXPECT_EQ(at(show(stairs, false, 0), 33, 4), 200);
    const auto smooth = show(stairs, true, 0);
    EXPECT_TRUE(at(smooth, 33, 4) < 140 && at(smooth, 33, 4) > 90);
    EXPECT_TRUE(at(smooth, 33, 4) < at(smooth, 34, 4) && at(smooth, 34, 4) < at(smooth, 36, 4));
    EXPECT_TRUE(at(smooth, 32, 4) > 60 && at(smooth, 32, 4) < 110);
    // Nothing else changes, also not a straight border.
    EXPECT_EQ(at(smooth, 33, 1), 200);
    EXPECT_EQ(at(smooth, 33, 20), 0);
    const auto wall = [](uint32_t x, uint32_t) { return x < 20u ? 0u : 200u; };
    EXPECT_TRUE(show(wall, true, 0) == show(wall, false, 0));

    // Crisp: a soft border gets steeper, but not lighter or darker than it was.
    const auto soft = [](uint32_t x, uint32_t) { return x < 20u ? 100u : (x == 20u ? 108u : (x == 21u ? 130u : (x == 22u ? 152u : 160u))); };
    const auto before = show(soft, false, 0), crisp = show(soft, false, 100);
    EXPECT_TRUE(at(crisp, 20, 9) < at(before, 20, 9) && at(crisp, 22, 9) > at(before, 22, 9));
    EXPECT_EQ(*std::min_element(crisp.begin(), crisp.end()), 100);
    EXPECT_EQ(*std::max_element(crisp.begin(), crisp.end()), 160);
    EXPECT_EQ(at(crisp, 5, 9), 100);

    // Enlarged by 4: a slope of one to one has its middle where it belongs, with few pixels between dark and light.
    show([](uint32_t x, uint32_t y) { return x > y ? 200u : 0u; }, false, 0);
    std::vector<uint32_t> large;
    drawer->set_look({false, 0, 1, 0, kWidth * 4u, kHeight * 4u});
    EXPECT_TRUE(drawer->read_picture({0, kWidth * 4u, 3, kWidth, kHeight}, vram.data(), large));
    EXPECT_EQ(large.size(), size_t{kWidth} * kHeight * 16u);
    if (large.size() != size_t{kWidth} * kHeight * 16u) return;
    uint32_t between = 0;
    for (uint32_t y = 40; y < 80; ++y) {
        uint32_t first = 0;
        for (uint32_t x = 0; x < kWidth * 4u; ++x) {
            const uint32_t red = large[y * kWidth * 4u + x] & 255u;
            if (red >= 100u && first == 0u) first = x;
            if (red > 20u && red < 180u) ++between;
        }
        EXPECT_TRUE(first >= y + 1u && first <= y + 3u); // the line is half a pixel right of the diagonal
    }
    EXPECT_TRUE(between < 40u * 5u);
    // Not made smaller.
    drawer->set_look({false, 0, 1, 0, kWidth / 2u, kHeight / 2u});
    EXPECT_TRUE(drawer->read_picture({0, kWidth * 4u, 3, kWidth, kHeight}, vram.data(), large));
    EXPECT_EQ(large.size(), size_t{kWidth} * kHeight);
}

/// Eight texels of a texture share a pixel. A PSP looks at one place, clear_textures at all of them.
void test_clear_textures() {
    std::string problem;
    auto drawer = anypsp::gpu::make_shape_drawer(problem);
    if (!drawer) return; // test_looks() says why
    auto* const card = drawer.get();
    Fixture f;
    f.ge.set_drawer(std::move(drawer));
    std::vector<uint32_t> texels(64u * 64u, 0xFF000000u);
    for (size_t i = 0; i < texels.size(); ++i) {
        if (i % 8u == 1u || i % 8u == 2u) texels[i] = 0xFFFFFFFFu;
    }
    f.write(anypsp_test::kTextures, texels);
    // Texture coordinates, then the place: eight pixels of the picture show the whole width of the texture.
    const auto corner = [](float u, float v, float x, float y) {
        return std::vector<uint32_t>{std::bit_cast<uint32_t>(u), std::bit_cast<uint32_t>(v), std::bit_cast<uint32_t>(x),
                                     std::bit_cast<uint32_t>(y), std::bit_cast<uint32_t>(0.5f)};
    };
    f.write(kVertices, join({corner(0, 0, 0, 0), corner(2, 0, 16, 0), corner(0, 2, 0, 128)}));
    std::vector<uint32_t> list = {0x9C000000u | (kColor & 0xFFFFFFu), 0x9D040200u, 0xD2000003u, 0xD4000000u,
                                  0xD5000000u | (271u << 10) | 479u, 0x1E000001u, 0xA0000000u | (anypsp_test::kTextures & 0xFFFFFFu),
                                  0xA8000000u | ((anypsp_test::kTextures >> 8) & 0xF0000u) | 64u, 0xB8000606u, 0xC2000000u, 0xC3000003u,
                                  0xC7000000u, 0xC9000003u, 0xCB000000u, 0x4C000000u, 0x4D000000u};
    const auto add = [&](uint32_t command, std::initializer_list<float> values) {
        for (const float value : values) list.push_back(float_command(command, value));
    };
    for (const uint32_t part : {0x42u, 0x43u, 0x44u, 0x48u, 0x49u}) add(part, {1.0f}); // sizes of the view and the texture
    for (const uint32_t part : {0x45u, 0x46u, 0x47u, 0x4Au, 0x4Bu}) add(part, {0.0f});
    list = join({list, identity_matrices()});
    const auto red_at = [&](uint32_t looks, uint32_t filter) {
        card->set_look({false, 0, looks, 0, 0, 0});
        f.run(join({list, {0xC6000000u | filter, 0x12000000u | 3u | (3u << 7), 0x10080000u, 0x01000000u | (kVertices & 0xFFFFFFu),
                           0x04030003u, kFinish, kEnd}}), f.ge);
        f.ge.flush();
        return f.mem.read_u32(kColor + (20u * 512u + 5u) * 4u) & 255u;
    };
    EXPECT_EQ(red_at(1, 0x101u), 0u);
    const uint32_t clear = red_at(16, 0x101u);
    EXPECT_TRUE(clear > 50u && clear < 78u); // two of eight are white
    EXPECT_EQ(red_at(16, 0x000u), red_at(1, 0x000u)); // the program wants single texels
}

/// A texture of 128 x 8 texels with rows that are too short for it, as the film grain of a game. It goes on in the
/// following memory. Each 16 bytes have one color.
void test_short_rows() {
    for (const uint32_t width : {4u, 32u, 60u, 64u}) {
        for (const bool swizzled : {false, true}) {
            Fixture f;
            std::vector<uint32_t> indices(4u * 64u), palette(16);
            for (size_t i = 0; i < indices.size(); ++i) indices[i] = static_cast<uint32_t>(i / 4u % 15u + 1u) * 0x11111111u;
            for (uint32_t i = 0; i < 16u; ++i) palette[i] = i;
            f.write(anypsp_test::kTextures, indices);
            f.write(anypsp_test::kTextures + 0x8000u, palette);
            f.write(kVertices, {0u, 0u, 0x00800000u, 0x00800008u, 8u}); // 128 x 8 texels on as many pixels
            const uint32_t palette_at = anypsp_test::kTextures + 0x8000u;
            f.run(join({kTarget, {0x1E000001u, 0xA0000000u | (anypsp_test::kTextures & 0xFFFFFFu),
                                  0xA8000000u | ((anypsp_test::kTextures >> 8) & 0xF0000u) | width, 0xB8000307u,
                                  0xC2000000u | (swizzled ? 1u : 0u), 0xC3000004u, 0xC500FF03u, 0xB0000000u | (palette_at & 0xFFFFFFu),
                                  0xB1000000u | ((palette_at >> 8) & 0xF0000u), 0xC4000002u, 0xC6000000u, 0xC7000101u, 0xC9000103u,
                                  0xCB000000u, 0x12800102u, 0x10080000u, 0x01000000u | (kVertices & 0xFFFFFFu), 0x04060002u, kFinish,
                                  kEnd}}), f.ge);
            f.ge.flush();
            const uint32_t blocks = std::max(1u, width / 32u); // of 16 bytes in a row
            for (const uint32_t y : {0u, 5u}) {
                for (uint32_t x = 16; x < 128u; x += 32u) {
                    const uint32_t part = swizzled ? x / 32u * 8u + y : y * blocks + x / 32u;
                    EXPECT_EQ(f.mem.read_u32(kColor + (y * 512u + x) * 4u) & 0xFFFFFFu, part % 15u + 1u);
                }
            }
        }
    }
}

/// The textures of a program as files, and a finer picture in the place of one.
void test_texture_files() {
#ifdef _WIN32
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "anypsp_test_textures";
    fs::remove_all(folder);
    const auto pictures_in = [](const fs::path& where) {
        std::vector<fs::path> all;
        for (const auto& file : fs::directory_iterator(where)) all.push_back(file.path());
        return all;
    };
    std::vector<uint32_t> texels(8u * 8u, 0xFF0000FFu);
    texels[1] = 0x40302010u; // clear in part
    for (const bool with_card : {false, true}) {
        Fixture f;
        anypsp::gpu::ShapeDrawer* card = nullptr;
        if (with_card) {
            std::string problem;
            auto drawer = anypsp::gpu::make_shape_drawer(problem);
            if (!drawer) break;
            card = drawer.get();
            f.ge.set_drawer(std::move(drawer));
        }
        f.write(anypsp_test::kTextures, texels);
        // A rectangle of 8 pixels: u, v, x, y, z of 16 bits.
        f.write(kVertices, {0u, 0u, 0x00080000u, 0x00080008u, 8u});
        const auto list = join({kTarget, {0x1E000001u, 0xA0000000u | (anypsp_test::kTextures & 0xFFFFFFu),
                                          0xA8000000u | ((anypsp_test::kTextures >> 8) & 0xF0000u) | 8u, 0xB8000303u, 0xC2000000u, 0xC3000003u,
                                          0xC6000000u, 0xC7000101u, 0xC9000103u, 0xCB000000u, 0x12800102u, 0x10080000u,
                                          0x01000000u | (kVertices & 0xFFFFFFu), 0x04060002u, kFinish, kEnd}});
        const auto draw = [&](bool save) {
            auto files = std::make_unique<anypsp::gpu::TextureFiles>(folder, save);
            auto* const reader = files.get();
            f.ge.set_texture_files(std::move(files));
            f.run(list, f.ge);
            // A file is read while the game goes on with its own texture.
            f.ge.flush();
            if (!card) EXPECT_EQ(f.mem.read_u32(kColor + (3u * 512u + 5u) * 4u) & 0xFFFFFFu, 0x0000FFu);
            reader->wait();
            f.run(list, f.ge);
            if (!card) f.ge.flush();
        };
        const auto pixel = [&](uint32_t x) {
            f.ge.flush();
            return f.mem.read_u32(kColor + (3u * 512u + x) * 4u) & 0xFFFFFFu;
        };
        fs::remove_all(folder);
        draw(true);
        EXPECT_EQ(pixel(5), 0x0000FFu);
        const auto saved = pictures_in(folder / "saved");
        EXPECT_EQ(saved.size(), 1u);
        if (saved.size() != 1u) break;
        anypsp::gpu::TextureImage image;
        EXPECT_TRUE(anypsp::gpu::read_picture(saved[0], image));
        EXPECT_TRUE(image.width == 8u && image.height == 8u && image.rgba == texels);

        // What was saved is not used, only what somebody puts beside it. Twice the size: green and blue columns.
        image = {16, 16, std::vector<uint32_t>(256)};
        for (size_t i = 0; i < image.rgba.size(); ++i) image.rgba[i] = i % 2u == 0u ? 0xFF00FF00u : 0xFFFF0000u;
        EXPECT_TRUE(anypsp::gpu::write_png(saved[0], image));
        draw(false);
        EXPECT_EQ(pixel(5), 0x0000FFu);
        fs::create_directories(folder / "pack");
        fs::copy_file(saved[0], folder / "pack" / saved[0].filename());
        if (card) {
            std::vector<uint8_t> vram(anypsp::gpu::ShapeDrawer::kVramSize);
            f.mem.read_block(0x04000000u, vram.data(), vram.size());
            EXPECT_EQ(card->set_quality(2, false, vram.data()), 2u);
            draw(false);
            uint32_t scale = 2;
            const uint8_t* memory = nullptr;
            std::vector<uint32_t> shown;
            EXPECT_TRUE(f.ge.finished_drawer(scale, false, memory) == card && scale == 2u);
            EXPECT_TRUE(card->read_picture({kColor - 0x04000000u, 2048, 3, 8, 8}, memory, shown));
            EXPECT_EQ(shown.size(), 256u);
            if (shown.size() == 256u) EXPECT_TRUE(shown[16 * 5 + 6] == 0xFF00FF00u && shown[16 * 5 + 7] == 0xFFFF0000u);
        } else {
            draw(false);
            EXPECT_TRUE(pixel(5) == 0x00FF00u || pixel(5) == 0xFF0000u);
        }
        // The same as a DDS file with one green block (BC1). A PNG file with the same name goes first.
        const fs::path png = folder / "pack" / saved[0].filename();
        const fs::path dds = fs::path(png).replace_extension(".DDS");
        std::vector<uint32_t> block(32 + 2 * 4);
        block[0] = 0x20534444u; // "DDS "
        block[1] = 124u;
        block[2] = 0x1007u; // size and format are given
        block[3] = block[4] = 8u;
        block[19] = 32u;
        block[20] = 4u;
        block[21] = 0x31545844u; // "DXT1"
        block[27] = 0x1000u;
        for (size_t i = 32; i < block.size(); i += 2) block[i] = 0x07E007E0u; // two colors of 16 bits, then which one
        std::ofstream(dds, std::ios::binary).write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(block.size() * 4u));
        image = {8, 8, std::vector<uint32_t>(64, 0xFFFF0000u)};
        EXPECT_TRUE(anypsp::gpu::write_png(png, image));
        draw(false);
        EXPECT_EQ(pixel(5), 0xFF0000u);
        fs::remove(png);
        draw(false);
        EXPECT_EQ(pixel(5), 0x00FF00u);
        fs::remove(dds);
        // Not a size that fits: the program's own texture.
        image = {12, 12, std::vector<uint32_t>(144, 0xFF00FF00u)};
        EXPECT_TRUE(anypsp::gpu::write_png(folder / "pack" / saved[0].filename(), image));
        draw(false);
        EXPECT_EQ(pixel(5), 0x0000FFu);
    }
    fs::remove_all(folder);
#endif
}

/// Many programs draw a scene aside and then paint it on the screen, in strips. It has to stay as sharp as it was drawn.
void test_sharp_copies() {
    std::string problem;
    auto drawer = anypsp::gpu::make_shape_drawer(problem);
    if (!drawer) return; // test_looks() says why
    auto* const card = drawer.get();
    Fixture f;
    f.ge.set_drawer(std::move(drawer));
    std::vector<uint8_t> vram(anypsp::gpu::ShapeDrawer::kVramSize);
    f.mem.read_block(0x04000000u, vram.data(), vram.size());
    EXPECT_EQ(card->set_quality(2, false, vram.data()), 2u);
    const auto corner = [](float x, float y) {
        return std::vector<uint32_t>{0xFFFFFFFFu, std::bit_cast<uint32_t>(x), std::bit_cast<uint32_t>(y), 0u};
    };
    f.write(kVertices, join({corner(-1.0f, -1.0f), corner(1.0f, -0.7f), corner(-0.6f, 1.0f)}));
    // The left and the right half: u, v, x, y, z of 16 bits for two corners each.
    constexpr uint32_t kStrips = kVertices + 0x1000u;
    f.write(kStrips, {0u, 0u, 0x00080000u, 0x00080010u, 0x10u, 8u, 8u, 0x00100000u, 0x00100010u, 0x10u});
    const std::vector<uint32_t> texture = {0x9C000000u, 0x1E000001u, 0xA0000000u | (kColor & 0xFFFFFFu), 0xA8000000u | ((kColor >> 8) & 0xF0000u) | 512u,
                                           0xB8000404u, 0xC2000000u, 0xC3000003u, 0xC6000000u, 0xC7000101u, 0xC9000103u, 0xCB000000u,
                                           0x12800102u, 0x10080000u};
    f.run(join({kTarget, kSmallView, identity_matrices(),
                {0x12000000u | (7u << 2) | (3u << 7), 0x10080000u, 0x01000000u | (kVertices & 0xFFFFFFu), 0x04030003u}, texture,
                {0x01000000u | (kStrips & 0xFFFFFFu), 0x04060002u, kFinish, kEnd}}), f.ge);
    f.ge.flush(); // now memory has the scene too, but only with the pixels of a PSP
    f.run(join({texture, {0x01000000u | ((kStrips + 20u) & 0xFFFFFFu), 0x04060002u, kFinish, kEnd}}), f.ge);
    uint32_t scale = 2;
    const uint8_t* memory = nullptr;
    std::vector<uint32_t> scene, screen;
    EXPECT_TRUE(f.ge.finished_drawer(scale, false, memory) == card && scale == 2u);
    EXPECT_TRUE(card->read_picture({kColor - 0x04000000u, 2048, 3, 16, 16}, memory, scene));
    EXPECT_TRUE(card->read_picture({0, 2048, 3, 16, 16}, memory, screen));
    EXPECT_TRUE(scene.size() == 1024u && scene == screen);
    uint32_t finer = 0;
    for (size_t i = 0; i + 1u < scene.size(); i += 2u) finer += scene[i] != scene[i + 1u] ? 1u : 0u;
    EXPECT_TRUE(finer > 4u);
}

/// A white floor that ends at a white wall: only the corner between them gets darker, and nothing that comes on top.
void test_shaded_corners() {
    std::string problem;
    auto drawer = anypsp::gpu::make_shape_drawer(problem);
    if (!drawer) return; // test_looks() says why
    auto* const card = drawer.get();
    Fixture f;
    f.ge.set_drawer(std::move(drawer));
    const auto corner = [](float x, float y, float z) {
        return std::vector<uint32_t>{0xFFFFFFFFu, std::bit_cast<uint32_t>(x), std::bit_cast<uint32_t>(y), std::bit_cast<uint32_t>(z)};
    };
    f.write(kVertices, join({corner(-9, -1, -2), corner(9, -1, -2), corner(-9, -1, -8), corner(9, -1, -2), corner(9, -1, -8), corner(-9, -1, -8),
                             corner(-9, -1, -8), corner(9, -1, -8), corner(-9, 9, -8), corner(9, -1, -8), corner(9, 9, -8), corner(-9, 9, -8)}));
    constexpr uint32_t kFlat = kVertices + 0x1000u;
    // Two rectangles on the screen, black for the whole picture and gray for something on top: color, x, y, z of 16 bits.
    f.write(kFlat, {0xFF000000u, 0u, 0u, 0xFF000000u, 480u | (272u << 16), 0u,
                    0xFF808080u, 200u | (150u << 16), 0u, 0xFF808080u, 210u | (160u << 16), 0u});
    const float near = 1.0f, far = 100.0f;
    std::vector<uint32_t> matrices = identity_matrices();
    matrices.push_back(0x3E000000u);
    for (const float value : {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, -(far + near) / (far - near), -1.0f,
                              0.0f, 0.0f, -2.0f * far * near / (far - near), 0.0f}) {
        matrices.push_back(float_command(0x3F, value));
    }
    const std::vector<uint32_t> view = {float_command(0x42, 240.0f), float_command(0x43, -136.0f), float_command(0x44, -32767.0f),
                                        float_command(0x45, 2048.0f), float_command(0x46, 2048.0f), float_command(0x47, 32767.0f),
                                        0x4C000000u | (1808u << 4), 0x4D000000u | (1912u << 4), 0x1C000001u};
    const uint32_t flat = 0x12000000u | (7u << 2) | (2u << 7) | (1u << 23), solid = 0x12000000u | (7u << 2) | (3u << 7);
    const auto list = join({kTarget, view, matrices,
                            {flat, 0x10080000u, 0x01000000u | (kFlat & 0xFFFFFFu), 0xD3000701u, 0x04060002u, 0xD3000000u,
                             solid, 0x01000000u | (kVertices & 0xFFFFFFu), 0x23000001u, 0xDE000007u, 0xE7000000u, 0x0403000Cu,
                             flat, 0x01000000u | ((kFlat + 24u) & 0xFFFFFFu), 0x23000000u, 0x04060002u, kFinish, kEnd}});
    for (const uint32_t strength : {0u, 100u}) {
        card->set_look({false, 0, 1, strength, 0, 0});
        f.run(list, f.ge);
        f.ge.flush();
        const auto red = [&](uint32_t x, uint32_t y) { return f.mem.read_u32(kColor + (y * 512u + x) * 4u) & 255u; };
        // The corner is at row 136 + 136 / 8.
        EXPECT_EQ(red(300, 190), 255u);
        EXPECT_EQ(red(300, 60), 255u);
        EXPECT_EQ(red(205, 155), 0x80u);
        for (const uint32_t y : {151u, 154u}) {
            if (strength == 0u) EXPECT_EQ(red(300, y), 255u);
            else EXPECT_TRUE(red(300, y) < (y == 151u ? 215u : 240u) && red(300, y) > 100u);
        }
    }
    // With a light behind the wall, the floor is in its shadow. The dark side of the wall and what comes on top stay as they are.
    const auto lit = [&](float y, float z, uint32_t type) {
        return join({{0x17000001u, 0x18000001u, 0x5F000000u | (type << 8), float_command(0x63, 0.0f), float_command(0x64, y),
                      float_command(0x65, z), 0x90FFFFFFu, 0x54FFFFFFu}, list});
    };
    card->set_look({false, 0, 1, 0, 0, 0, 100});
    const auto floor_after = [&](const std::vector<uint32_t>& commands) {
        f.run(commands, f.ge);
        f.ge.flush();
        const auto red = [&](uint32_t x, uint32_t y) { return f.mem.read_u32(kColor + (y * 512u + x) * 4u) & 255u; };
        EXPECT_EQ(red(300, 60), 255u);
        EXPECT_EQ(red(205, 155), 0x80u);
        return red(300, 158);
    };
    EXPECT_EQ(floor_after(list), 255u); // no light, no shadow
    EXPECT_EQ(floor_after(lit(0.5f, -1.0f, 1)), 255u); // a lamp, not the sun
    const uint32_t shadow = floor_after(lit(0.5f, -1.0f, 0));
    EXPECT_TRUE(shadow > 80u && shadow < 150u);
    f.run({0x17000000u, 0x18000000u, 0x5F000000u, kFinish, kEnd}, f.ge);
    EXPECT_EQ(floor_after(list), shadow); // the same sun, while nothing in the picture needs it
    EXPECT_EQ(floor_after(lit(0.5f, 1.0f, 0)), 255u); // from behind the eye
    f.run({0x17000000u, 0x18000000u, kFinish, kEnd}, f.ge);

    // Two walls with a dark gap from column 210 to 270: white ones shine into it, gray ones do not.
    card->set_look({false, 0, 1, 0, 0, 0, 0, 100});
    for (const uint32_t color : {0xFFFFFFFFu, 0xFF808080u}) {
        const auto wall_at = [&](float left, float right) {
            auto corners = join({corner(left, -4, -8), corner(right, -4, -8), corner(left, 4, -8), corner(right, -4, -8),
                                 corner(right, 4, -8), corner(left, 4, -8)});
            for (size_t i = 0; i < corners.size(); i += 4u) corners[i] = color;
            return corners;
        };
        f.write(kVertices, join({wall_at(-9, -1), wall_at(1, 9)}));
        f.run(list, f.ge);
        f.ge.flush();
        const auto red = [&](uint32_t x, uint32_t y) { return f.mem.read_u32(kColor + (y * 512u + x) * 4u) & 255u; };
        EXPECT_EQ(red(100, 136), color & 255u);
        EXPECT_EQ(red(205, 155), 0x80u); // comes on top
        EXPECT_EQ(red(240, 30), 0u);     // far from both
        if (color == 0xFFFFFFFFu) EXPECT_TRUE(red(214, 100) > 30u && red(214, 100) < 120u && red(225, 100) < red(214, 100));
        else EXPECT_EQ(red(214, 100), 0u);
    }

    // Far away the depth has few steps. A slanted wall must not get stripes from them.
    card->set_look({false, 0, 1, 100, 0, 0, 100});
    f.write(kVertices, join({corner(-60, -60, -40), corner(60, -60, -160), corner(-60, 60, -40), corner(60, -60, -160), corner(60, 60, -160),
                             corner(-60, 60, -40)}));
    auto wall = list;
    std::replace(wall.begin(), wall.end(), 0x0403000Cu, 0x04030006u);
    // This light goes along the wall, almost.
    f.run(join({{0x17000001u, 0x18000001u, float_command(0x63, 0.75f), float_command(0x64, 0.3f), float_command(0x65, -0.55f),
                 0x90FFFFFFu, 0x54FFFFFFu}, wall}), f.ge);
    f.ge.flush();
    uint32_t darker = 0;
    for (uint32_t y = 100; y < 140; ++y) {
        for (uint32_t x = 60; x < 300; ++x) darker += (f.mem.read_u32(kColor + (y * 512u + x) * 4u) & 255u) < 254u ? 1u : 0u;
    }
    EXPECT_EQ(darker, 0u);
}

/// A card on which nothing is ever really drawn. It counts how often the CPU has to wait for it.
class CountingDrawer final : public anypsp::gpu::ShapeDrawer {
public:
    explicit CountingDrawer(uint32_t& waits) : m_waits(waits) {}
    bool draw(const anypsp::gpu::Shape*, size_t, uint32_t, const uint8_t*) override {
        m_news.assign(kVramSize / kBlock, true);
        return true;
    }
    void read_back(uint32_t start, uint32_t end, uint8_t* vram) override {
        bool waits = false;
        for (uint32_t block = start / kBlock; block * kBlock < std::min(end, kVramSize); ++block) {
            if (!m_news[block]) continue;
            std::fill_n(vram + block * kBlock, kBlock, static_cast<uint8_t>(block + 1u));
            m_news[block] = false;
            waits = true;
        }
        m_waits += waits ? 1u : 0u;
    }
    std::shared_ptr<const anypsp::gpu::MipLevel> copy_texture(const Picture&, const uint8_t*) override { return nullptr; }
    void read_textures() override {}
    anypsp::gpu::TextureCheck check_textures() override { return {}; }
    bool has_news(uint32_t start, uint32_t end) const override {
        return std::find(m_news.begin() + start / kBlock, m_news.begin() + (std::min(end, kVramSize) + kBlock - 1u) / kBlock, true) !=
               m_news.begin() + (std::min(end, kVramSize) + kBlock - 1u) / kBlock;
    }
    void memory_changed(uint32_t start, uint32_t end) override { m_told += end - start; }
    uint32_t told() const { return m_told; }
    uint32_t set_quality(uint32_t, bool, uint8_t*) override { return 1; }
    void set_look(const Look&) override {}
    bool read_picture(const Picture&, const uint8_t*, std::vector<uint32_t>&, uint32_t*) override { return false; }
    bool show_picture(const WindowPlace&, const Picture&, const uint32_t*, const uint8_t*) override { return false; }

private:
    static constexpr uint32_t kBlock = 4096;
    std::vector<bool> m_news = std::vector<bool>(kVramSize / kBlock);
    uint32_t m_told = 0;
    uint32_t& m_waits;
};

/// Copying a whole picture inside of video memory waits for the card once for each side, not for every few rows.
void test_copy_waits_once() {
    Fixture f;
    uint32_t waits = 0;
    f.ge.set_drawer(std::make_unique<CountingDrawer>(waits));
    struct Vertex { uint32_t color; int16_t x, y, z, pad; };
    const Vertex corners[2] = {{0xFF0000FFu, 0, 0, 0, 0}, {0xFF0000FFu, 480, 272, 0, 0}};
    f.mem.write_block(kVertices, corners, sizeof(corners));
    // Draws a rectangle, then copies 480 x 272 pixels of 32 bits from 0x04000000 to 0x04088000.
    f.run({0x9C000000u, 0x9D040200u, 0xD2000003u, 0xD4000000u, 0xD5043DDFu, 0x15000000u, 0x16043DDFu,
           0x1280011Cu, 0x10080000u, 0x01920000u, 0x04060002u,
           0xB2000000u, 0xB3040200u, 0xB4088000u, 0xB5040200u, 0xEB000000u, 0xEC000000u, 0xEE043DDFu, 0xEA000001u, kFinish, kEnd}, f.ge);
    EXPECT_TRUE(waits >= 1u && waits <= 2u);
    EXPECT_EQ(f.mem.read_u8(0x04088000u), 1u); // what the card had there
    EXPECT_EQ(f.mem.read_u8(0x04088000u + 271u * 2048u), 136u);
}

/// A program that writes next to a picture does not wait for the card, and the card hears which blocks may have changed.
void test_video_memory_watch() {
    Fixture f;
    uint32_t waits = 0;
    auto drawer = std::make_unique<CountingDrawer>(waits);
    CountingDrawer& card = *drawer;
    f.ge.set_drawer(std::move(drawer));
    struct Vertex { uint32_t color; int16_t x, y, z, pad; };
    const Vertex corners[2] = {{0xFF0000FFu, 0, 0, 0, 0}, {0xFF0000FFu, 480, 16, 0, 0}};
    f.mem.write_block(kVertices, corners, sizeof(corners));
    f.ge.set_deferred(true);
    // 16 rows of 2048 bytes at 0x04000000.
    f.run({0x9C000000u, 0x9D040200u, 0xD2000003u, 0xD4000000u, 0xD5043DDFu, 0x15000000u, 0x16043DDFu,
           0x1280011Cu, 0x10080000u, 0x01920000u, 0x04060002u}, f.ge);
    EXPECT_TRUE(f.ge.is_waiting());
    uint32_t asked = 0;
    const auto watch = [&](uint32_t start, uint32_t size) {
        ++asked;
        return f.ge.touch_memory(start, size);
    };
    f.mem.watch_video_memory(watch);
    const uint32_t told = card.told();
    f.mem.write_u32(0x04100000u, 5);
    f.mem.write_u32(0x44100FFCu, 6);
    EXPECT_EQ(asked, 1u);
    EXPECT_EQ(card.told(), told + 4096u);
    f.mem.write_block(0x04101FFEu, corners, 4); // in two blocks
    f.mem.write_u32(0x04502000u, 7);            // the mirror with the same order
    EXPECT_EQ(asked, 2u);
    EXPECT_EQ(card.told(), told + 3u * 4096u);
    EXPECT_TRUE(waits == 0u && f.ge.is_waiting());
    f.mem.watch_video_memory(watch); // after the next display list
    f.mem.write_u32(0x04100000u, 5);
    EXPECT_EQ(asked, 3u);
    EXPECT_EQ(f.mem.read_u8(0x04001000u), 2u); // what the card drew
    EXPECT_TRUE(waits == 1u && !f.ge.is_waiting());
    f.mem.read_u32(0x04300000u); // a mirror with another order
    EXPECT_EQ(asked, 5u);
    f.mem.read_u32(0x04180000u);
    EXPECT_EQ(asked, 5u);
    f.mem.watch_video_memory(nullptr); // the fixture ends the card before the memory
}

} // namespace

/// The drawing threads end whether they are at work, looking for some, or asleep.
static void worker_pool_tests() {
    std::atomic<uint32_t> done{0};
    constexpr uint32_t kRounds = 500, kPieces = 16;
    for (uint32_t round = 0; round < kRounds; ++round) {
        anypsp::gpu::WorkerPool pool(4);
        if (round % 5 == 0) std::this_thread::sleep_for(std::chrono::microseconds(round * 4));
        pool.run(kPieces, [&](uint32_t) { ++done; });
        if (round % 7 == 0) std::this_thread::sleep_for(std::chrono::microseconds(round * 4));
    }
    EXPECT_EQ(done.load(), kRounds * kPieces);
}

void run_ge_tests() {
    worker_pool_tests();
    test_copied_pictures();
    test_looks();
    test_texture_check();
    test_clear_textures();
    test_sharp_copies();
    test_shaded_corners();
    test_texture_files();
    test_short_rows();
    test_copy_waits_once();
    test_video_memory_watch();
    test_threads();
    test_shader_file();
    test_wide_shapes();
    Fixture f;
    test_calls(f);
    test_signals(f);
    test_queue(f);
    test_context(f);
    test_curves_and_bounds(f);
    test_line_pixels();
    test_light_steps(f);
    test_pixels(f);
    test_drawing_time(f);
    test_waiting_shapes(f);
    test_equal_depth(f);
}
