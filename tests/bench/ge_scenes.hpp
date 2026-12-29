#pragma once

// Pictures to test and measure the software renderer with.
#include "gpu/software_rasterizer.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <random>

namespace anypsp_test {

using anypsp::GuestMemory;
using anypsp::MemoryAccessError;
using anypsp::gpu::GeCommand;
using anypsp::gpu::SoftwareGeBackend;

constexpr uint32_t kVertices = 0x08900000, kTextures = 0x08A00000, kPalette = 0x08800000;
constexpr uint32_t kThrough = 1u << 23;

class Scene {
public:
    explicit Scene(uint32_t seed) : random(seed) {
        ge.set_host_memory([this](uint32_t addr, size_t size) -> uint8_t* {
            try { return mem.host_ptr(addr, size); }
            catch (const MemoryAccessError&) { return nullptr; }
        });
        // Texture memory: smooth areas and noise.
        for (uint32_t i = 0; i < 0x100000; i += 4) {
            mem.write_u32(kTextures + i, i % 0x8000 < 0x4000 ? i * 0x01010101u : static_cast<uint32_t>(random()));
        }
        for (uint32_t i = 0; i < 1024; i += 4) mem.write_u32(kPalette + i, static_cast<uint32_t>(random()));
        set(0x9C, 0);
        set(0x9D, 512 | (0x04 << 16));
        set(0x9E, 0x110000);
        set(0x9F, 512 | (0x04 << 16));
        set(0xD2, 3);
        set(0xD4, 0);
        set(0xD5, 479 | (271 << 10));
        set(0x15, 0);
        set(0x16, 479 | (271 << 10));
        set_float(0x42, 240.0f);
        set_float(0x43, -136.0f);
        set_float(0x44, -30000.0f);
        set_float(0x45, 2048.0f);
        set_float(0x46, 2048.0f);
        set_float(0x47, 30000.0f);
        set(0x4C, (2048 - 240) * 16);
        set(0x4D, (2048 - 136) * 16);
        set(0xD6, 0);
        set(0xD7, 0xFFFF);
        set(0x1C, 1);
        set(0x50, 1);
        // Perspective: w = -z
        const float projection[16] = {1.2f, 0, 0, 0, 0, 2.1f, 0, 0, 0, 0, -1.02f, -1, 0, 0, -2.02f, 0};
        set(0x3E, 0);
        for (const float v : projection) set_float(0x3F, v);
    }

    void set(uint32_t opcode, uint32_t data) {
        GeCommand command;
        command.opcode = static_cast<uint8_t>(opcode);
        command.data = data & 0xFFFFFFu;
        ge.on_command(command);
    }
    void set_float(uint32_t opcode, float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, 4);
        set(opcode, bits >> 8);
    }
    /// `format` as in TEXFORMAT, sizes as powers of two.
    void texture(uint32_t offset, uint32_t format, uint32_t width, uint32_t height, bool linear) {
        const uint32_t addr = kTextures + offset;
        set(0xB0, kPalette & 0xFFFFFF);
        set(0xB1, (kPalette >> 8) & 0xFF0000);
        set(0xC5, 3 | (0xFF << 8));
        set(0xC4, 32);
        set(0xA0, addr & 0xFFFFFF);
        set(0xA8, (1u << width) | ((addr >> 8) & 0xFF0000));
        set(0xB8, width | (height << 8));
        set(0xC3, format);
        set(0xC6, linear ? 0x101 : 0);
        set(0xCB, 0);
        set(0x1E, 1);
    }
    /// u, v, color, x, y, z
    void vertex(float u, float v, uint32_t color, float x, float y, float z) {
        const float before[2] = {u, v}, after[3] = {x, y, z};
        mem.write_block(at, before, 8);
        mem.write_u32(at + 8, color);
        mem.write_block(at + 12, after, 12);
        at += 24;
    }
    void draw(uint32_t type, bool through) {
        const uint32_t count = (at - start) / 24;
        set(0x12, 3u | (7u << 2) | (3u << 7) | (through ? kThrough : 0u));
        ge.on_prim(type, count, start, 0);
        start = at;
        if (at > kVertices + 0xC0000) start = at = kVertices;
    }
    uint64_t checksum() {
        ge.on_finish();
        ge.flush();
        const uint8_t* vram = mem.host_ptr(0x04000000, 0x200000);
        uint64_t hash = 0xCBF29CE484222325u;
        for (size_t i = 0; i < 0x200000; i += 8) {
            uint64_t v = 0;
            std::memcpy(&v, vram + i, 8);
            hash = (hash ^ v) * 0x100000001B3u;
            hash ^= hash >> 32;
        }
        return hash;
    }
    uint32_t pick(uint32_t limit) { return static_cast<uint32_t>(random() % limit); }
    float between(float low, float high) {
        return low + (high - low) * static_cast<float>(random() % 65536) / 65536.0f;
    }
    void clear() {
        set(0xD3, 0x701);
        vertex(0, 0, 0xFF402010, 0, 0, 0);
        vertex(0, 0, 0xFF402010, 480, 272, 0);
        draw(6, true);
        set(0xD3, 0);
    }

    GuestMemory mem;
    SoftwareGeBackend ge;
    std::mt19937 random;
    uint32_t start = kVertices, at = kVertices;
};

/// Uses pictures that were just drawn as textures, also while drawing into the same picture.
inline void draw_reflections(Scene& s) {
    constexpr uint32_t kTargets[3] = {0, 0x88000, 0x1C0000};
    uint32_t format[3] = {3, 3, 3};
    s.clear();
    for (uint32_t i = 0; i < 24; ++i) {
        const uint32_t from = s.pick(3), to = s.pick(3);
        format[to] = i < 3 ? s.pick(4) : format[to];
        s.set(0x9C, kTargets[to]);
        s.set(0x9D, (to == 0 ? 512u : 256u) | (0x04 << 16));
        s.set(0xD2, format[to]);
        const uint32_t right = to == 0 ? 479u : 255u, bottom = to == 0 ? 271u : 127u;
        s.set(0xD5, right | (bottom << 10));
        if (i < 3 || s.pick(3) == 0) {
            s.texture(s.pick(16) * 0x4000, s.pick(6), 6, 6, s.pick(2) != 0);
        } else {
            s.set(0xA0, kTargets[from]);
            s.set(0xA8, (from == 0 ? 512u : 256u) | 0x040000u);
            s.set(0xB8, (4 + s.pick(5)) | ((4 + s.pick(4)) << 8));
            s.set(0xC3, format[from]);
            s.set(0xC6, s.pick(2) * 0x101);
            s.set(0xCB, 0);
        }
        s.set(0xC9, s.pick(4) | (s.pick(2) << 8));
        const float x = s.between(0, 200), y = s.between(0, 90);
        s.vertex(0, 0, 0xFF000000u | static_cast<uint32_t>(s.random()), x, y, 0);
        s.vertex(1, 1, 0xFF000000u | static_cast<uint32_t>(s.random()), x + s.between(20, 250), y + s.between(20, 150), 0);
        s.draw(6, true);
    }
}

/// Draws shapes of all kinds with random settings and returns the checksum of video memory.
inline uint64_t draw_random(Scene& s) {
    s.set(0xD2, s.pick(4));
    s.clear();
    for (uint32_t i = 0; i < 40; ++i) {
        if (s.pick(8) == 0) { // another target
            s.set(0x9C, s.pick(3) * 0x44000);
            s.set(0x9D, (s.pick(2) ? 512u : 256u) | (0x04 << 16));
            s.set(0xD2, s.pick(4));
        }
        if (s.pick(12) == 0) s.set(0x9E, s.pick(2) ? 0x110000 : 0x20000);
        if (s.pick(10) == 0) {
            s.set(0xD4, s.pick(100) | (s.pick(100) << 10));
            s.set(0xD5, (200 + s.pick(300)) | ((150 + s.pick(200)) << 10));
        }
        s.set(0x21, s.pick(2));
        s.set(0xDF, s.pick(11) | (s.pick(11) << 4) | (s.pick(6) << 8));
        s.set(0xE0, static_cast<uint32_t>(s.random()));
        s.set(0xE1, static_cast<uint32_t>(s.random()));
        s.set(0x23, s.pick(2));
        s.set(0xDE, s.pick(8));
        s.set(0xE7, s.pick(4) == 0);
        s.set(0x22, s.pick(3) == 0);
        s.set(0xDB, s.pick(8) | (s.pick(256) << 8) | 0xFF0000);
        s.set(0x24, s.pick(3) == 0);
        s.set(0xDC, s.pick(8) | (s.pick(256) << 8) | 0xFF0000);
        s.set(0xDD, s.pick(6) | (s.pick(6) << 8) | (s.pick(6) << 16));
        s.set(0x20, s.pick(4) == 0);
        for (uint32_t row = 0; row < 4; ++row) s.set(0xE2 + row, s.pick(65536));
        s.set(0x1F, s.pick(4) == 0);
        s.set(0xCF, static_cast<uint32_t>(s.random()));
        s.set_float(0xCD, 5.0f);
        s.set_float(0xCE, 0.2f);
        s.set(0x28, s.pick(8) == 0);
        s.set(0xE6, s.pick(16));
        s.set(0xE8, s.pick(8) == 0 ? static_cast<uint32_t>(s.random()) : 0);
        s.set(0x27, s.pick(12) == 0);
        s.set(0xD8, s.pick(4));
        s.set(0xDA, 0x000F0F);
        s.set(0x1D, s.pick(4) == 0);
        s.set(0x50, s.pick(3) != 0);
        s.set(0xD3, s.pick(12) == 0 ? 1 | (s.pick(8) << 8) : 0);
        if (s.pick(5) == 0) {
            s.set(0x1E, 0);
        } else {
            s.texture(s.pick(16) * 0x4000, s.pick(8) == 6 ? 4 : s.pick(11), 3 + s.pick(6), 3 + s.pick(6), s.pick(2) != 0);
            if (s.pick(8) == 0) { // reads what was drawn before
                s.set(0xA0, s.pick(4) * 0x22000);
                s.set(0xA8, 512 | (0x04 << 16));
                s.set(0xC3, s.pick(4));
            }
            s.set(0xC2, s.pick(2) | (s.pick(3) << 16));
            for (uint32_t level = 1; level < 3; ++level) {
                s.set(0xA0 + level, (kTextures + s.pick(16) * 0x4000) & 0xFFFFFF);
                s.set(0xA8 + level, 256 | ((kTextures >> 8) & 0xFF0000));
                s.set(0xB8 + level, 5 | (5 << 8));
            }
            const uint32_t minify = s.pick(8);
            s.set(0xC6, (minify == 2 || minify == 3 ? 0 : minify) | (s.pick(2) << 8));
            s.set(0xC7, s.pick(2) | (s.pick(2) << 8));
            s.set(0xC8, s.pick(3) | (s.pick(32) << 16));
            s.set(0xC9, s.pick(5) | (s.pick(2) << 8) | (s.pick(2) << 16));
            s.set(0xCA, static_cast<uint32_t>(s.random()));
        }
        const bool through = s.pick(2) != 0;
        const uint32_t type = s.pick(7), count = 2 + s.pick(30);
        const float size = s.pick(3) == 0 ? 300.0f : 40.0f;
        const float cx = s.between(0, 480), cy = s.between(0, 272);
        for (uint32_t v = 0; v < count; ++v) {
            const auto color = static_cast<uint32_t>(s.random());
            const float u = s.between(-1, 2), t = s.between(-1, 2);
            if (through) {
                float x = cx + s.between(-size, size), y = cy + s.between(-size, size);
                if (s.pick(2)) x = static_cast<float>(static_cast<int>(x)), y = static_cast<float>(static_cast<int>(y));
                s.vertex(u, t, color, x, y, s.between(0, 65535));
            } else {
                s.vertex(u, t, color, s.between(-4, 4), s.between(-3, 3), s.between(-9, 0.5f));
            }
        }
        s.draw(type, through);
        if (s.pick(15) == 0) { // block copy inside video memory
            s.set(0xB2, 0);
            s.set(0xB3, 512 | (0x04 << 16));
            s.set(0xB4, 0x88000);
            s.set(0xB5, 512 | (0x04 << 16));
            s.set(0xEB, s.pick(100) | (s.pick(100) << 10));
            s.set(0xEC, s.pick(100) | (s.pick(100) << 10));
            s.set(0xEE, (31 + s.pick(100)) | ((31 + s.pick(100)) << 10));
            s.set(0xEA, 1);
        }
    }
    return s.checksum();
}

} // namespace anypsp_test
