#include "gpu/ge_timing.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace anypsp::gpu {
namespace {

// Nanoseconds at 333 MHz. pspautotests measured at 222 MHz, where everything takes half as long again.
constexpr double kFrom222 = 2.0 / 3.0;
constexpr double kPerCommand = 8.0; // a matrix, 13 commands, takes 0.1 us
constexpr double kPerDraw = 200.0;
constexpr double kTextureMemory = 8192.0; // bytes

bool in_vram(uint32_t address) { return (address & 0x0F000000u) == 0x04000000u; }

double transfer_time(const GeTiming::Registers& regs) {
    const bool wide = (regs[0xEA] & 1u) != 0u;
    const uint32_t bytes = wide ? 4u : 2u;
    const auto start = [&](uint32_t low, uint32_t position) {
        const uint32_t base = (regs[low] & 0xFFFFF0u) | ((regs[low + 1u] << 8) & 0x0F000000u);
        const uint32_t x = regs[position] & 0x3FFu, y = (regs[position] >> 10) & 0x3FFu;
        return base + (y * (regs[low + 1u] & 0xFFF8u) + x) * bytes;
    };
    const uint32_t from = start(0xB2, 0xEB), to = start(0xB4, 0xEC);
    const uint32_t row = ((regs[0xEE] & 0x3FFu) + 1u) * bytes, rows = ((regs[0xEE] >> 10) & 0x3FFu) + 1u;
    // A time for each copy, and one for each group of up to four blocks of 16 bytes in a row.
    struct Rate { double copy, group; };
    static constexpr Rate kRates[2][2] = {{{1320.0, 507.0}, {1695.0, 355.0}}, {{885.0, 215.0}, {240.0, 267.0}}};
    const Rate& rate = kRates[in_vram(from) ? 1 : 0][in_vram(to) ? 1 : 0];
    uint32_t blocks = ((from & 15u) + row + 15u) / 16u;
    if (in_vram(from)) blocks = std::max(blocks, ((to & 15u) + row + 15u) / 16u);
    return (rate.copy + static_cast<double>(rows) * ((blocks + 3u) / 4u) * rate.group) * kFrom222;
}

/// Time to fetch one vertex and to move it to its place.
double fetch_time(uint32_t type, uint32_t bytes, uint32_t address) {
    // 33 million a second up to 8 bytes; 12, 16, 20 and 32 bytes were measured within 3 % of this line.
    const double time = 30.3 + 1.5 * std::max(0.0, static_cast<double>(bytes) - 10.0);
    // With indices every vertex is fetched on its own.
    return ((type >> 11) & 3u) != 0u ? std::max(time, in_vram(address) ? 96.0 : 185.0) : time;
}

/// The same with bones, shapes to mix and light.
double vertex_time(const GeTiming::Registers& regs, uint32_t type, uint32_t bytes, uint32_t address) {
    double time = fetch_time(type, bytes, address);
    if ((type & 0x800000u) != 0u) return time; // already on the screen
    if (((type >> 9) & 3u) != 0u) time += 42.0 * (((type >> 14) & 7u) + 1u) - 21.0; // 1, 2, 4, 8 bones
    time += 13.5 * ((type >> 18) & 7u);                                            // 2, 4, 8 shapes to mix
    if ((regs[0x17] & 1u) != 0u && (regs[0xD3] & 1u) == 0u) {
        uint32_t suns = 0, lamps = 0;
        for (uint32_t i = 0; i < 4u; ++i) {
            if ((regs[0x18u + i] & 1u) == 0u) continue;
            ++(((regs[0x5Fu + i] >> 8) & 3u) == 0u ? suns : lamps);
        }
        // Three lights were not measured, nor more than one lamp.
        static constexpr double kSuns[] = {0.0, 17.0, 20.0, 24.5, 29.0};
        time += kSuns[suns] + 87.0 * lamps;
    }
    return time;
}

/// Pixels of a triangle inside of the rectangle that the shape may touch.
double triangle_area(const Shape& shape) {
    struct Point { double x, y; };
    std::array<Point, 8> points, cut;
    size_t count = 3;
    for (size_t i = 0; i < 3; ++i) points[i] = {shape.v[i].x, shape.v[i].y};
    const auto keep = [&](bool vertical, double sign, double edge) {
        size_t kept = 0;
        for (size_t i = 0; i < count; ++i) {
            const Point a = points[i], b = points[(i + 1) % count];
            const double da = sign * ((vertical ? a.y : a.x) - edge), db = sign * ((vertical ? b.y : b.x) - edge);
            if (da >= 0.0) cut[kept++] = a;
            if ((da >= 0.0) != (db >= 0.0)) {
                const double t = da / (da - db);
                cut[kept++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
            }
        }
        points = cut;
        count = kept;
    };
    const double left = shape.x0, right = shape.x1 + 1.0, top = shape.y0, bottom = shape.y1 + 1.0;
    const auto& v = shape.v;
    if (std::min({v[0].x, v[1].x, v[2].x}) < left) keep(false, 1.0, left);
    if (std::max({v[0].x, v[1].x, v[2].x}) > right) keep(false, -1.0, right);
    if (std::min({v[0].y, v[1].y, v[2].y}) < top) keep(true, 1.0, top);
    if (std::max({v[0].y, v[1].y, v[2].y}) > bottom) keep(true, -1.0, bottom);
    double twice = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const Point a = points[i], b = points[(i + 1) % count];
        twice += a.x * b.y - a.y * b.x;
    }
    return std::fabs(twice) / 2.0;
}

/// What the shape reads from its texture.
struct Texels {
    double per_pixel = 0.0; // texels passed for each pixel, as an area
    double columns = 0.0;   // width of the part that is drawn, for sprites
};

Texels texels_of(const Shape& shape) {
    const DrawState& s = *shape.state;
    const auto at = [&](size_t i) {
        const ScreenVertex& v = shape.v[i];
        return std::pair{static_cast<double>(v.u / v.q) * s.mip_columns[0], static_cast<double>(v.v / v.q) * s.mip_rows[0]};
    };
    const auto& v = shape.v;
    const auto [au, av] = at(0);
    const auto [bu, bv] = at(1);
    Texels out;
    if (shape.kind == Shape::Kind::Sprite) {
        const double width = std::fabs(static_cast<double>(v[1].x) - v[0].x);
        const double height = std::fabs(static_cast<double>(v[1].y) - v[0].y);
        out.per_pixel = std::fabs((bu - au) * (bv - av)) / (width * height);
        out.columns = std::fabs(bu - au) * (shape.x1 - shape.x0 + 1) / width;
    } else if (shape.kind == Shape::Kind::Triangle) {
        const auto [cu, cv] = at(2);
        const double area = (static_cast<double>(v[1].x) - v[0].x) * (static_cast<double>(v[2].y) - v[0].y) -
                            (static_cast<double>(v[2].x) - v[0].x) * (static_cast<double>(v[1].y) - v[0].y);
        out.per_pixel = std::fabs(((bu - au) * (cv - av) - (cu - au) * (bv - av)) / area);
    }
    if (!std::isfinite(out.per_pixel)) out.per_pixel = 0.0;
    return out;
}

/// Time for a pixel at one texel per pixel, with a texture that does not fit into the texture memory.
double texture_time(const DrawState& s, uint32_t format, double columns) {
    const uint32_t address = (s.regs[0xA0] & 0xFFFFF0u) | ((s.regs[0xA8] << 8) & 0x0F000000u);
    const bool vram = in_vram(address), swizzled = (s.regs[0xC2] & 1u) != 0u;
    if (format >= 8u) return vram ? 28.6 : format == 8u ? 23.3 : 25.0; // DXT
    if (format == 4u) return 2.78;                                     // 4 bits; only measured swizzled
    if (format == 5u) return swizzled ? (vram ? 3.46 : 3.70) : 6.58;   // 8 bits
    const bool wide = format == 3u || format == 7u;
    if (swizzled) return wide ? (vram ? 13.7 : 20.4) : (vram ? 8.3 * kFrom222 : 11.2);
    // Rows of up to 128 texels get along with the texture memory, from 160 on they do not.
    struct Rate { double narrow, broad; };
    static constexpr Rate kRates[2][2] = {{{34.9, 253.0}, {66.3, 503.5}}, {{8.3, 38.3}, {13.0, 76.1}}};
    const Rate& rate = kRates[vram ? 1 : 0][wide ? 1 : 0];
    const double part = std::clamp((columns - 128.0) / 32.0, 0.0, 1.0);
    return (rate.narrow + part * (rate.broad - rate.narrow)) * kFrom222;
}

/// What a smaller picture of the texture adds to each pixel. `step` is in texels per pixel.
double shrinking_time(double step) {
    static constexpr double kTimes[] = {3.70, 5.59, 43.5, 167.0}; // 1, 2, 4 and 8 texels per pixel
    const double at = std::clamp(std::log2(step), 0.0, 3.0);
    const auto i = std::min(static_cast<size_t>(at), size_t{2});
    return kTimes[i] + (kTimes[i + 1] - kTimes[i]) * (at - static_cast<double>(i)) - kTimes[0];
}

} // namespace

void GeTiming::on_command(uint8_t opcode, const Registers& regs) {
    time_ += kPerCommand;
    switch (opcode) {
    case 0xC4: // palette, in blocks of 32 bytes: 0.72 us for 16 and 1.28 us for 32 of them
        time_ += 160.0 + 35.0 * (regs[0xC4] & 0x3Fu);
        break;
    case 0xCB: // filling it again costs the time, see on_shape()
        cold_bytes_ = kTextureMemory;
        break;
    case 0xEA:
        time_ += transfer_time(regs);
        break;
    default:
        break;
    }
}

void GeTiming::on_shape(const Shape& shape) {
    const DrawState& s = *shape.state;
    const double pixels = shape.kind == Shape::Kind::Triangle ? triangle_area(shape) : static_cast<double>(shape.cost());
    const bool wide = s.target.format == 3u;
    if (s.clearing) {
        pixels_ += pixels * kFrom222 * (!wide ? 3.77 : (s.regs[0xD3] & 0x400u) != 0u ? 7.82 : 5.28);
        return;
    }
    const double flat = wide ? 2.18 : 1.95;
    if (!s.textured) { pixels_ += pixels * flat; return; }

    const Texels texels = texels_of(shape);
    const uint32_t format = s.regs[0xC3] & 0xFu;
    static constexpr double kBits[] = {16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8};
    const double bits = format < std::size(kBits) ? kBits[format] : 4.0;
    const double size = static_cast<double>(s.mip_columns[0]) * s.mip_rows[0] * bits / 8.0;
    const bool mips = (s.regs[0xC6] & 4u) != 0u && s.mip_count > 1u;
    const double read = std::min(1.0, texels.per_pixel);
    double time = flat;
    if (size > (mips ? kTextureMemory / 2.0 : kTextureMemory)) {
        const double step = std::sqrt(texels.per_pixel);
        double texture = texture_time(s, format, texels.columns);
        if (mips) {
            // Two levels share the texture memory; smaller ones fit into it.
            if (step < 1.5) texture = std::max(texture, 6.9);
            else if (step >= 3.0) texture = flat;
        } else if (step > 1.0) {
            texture += shrinking_time(step);
        }
        time += std::max(0.0, texture - flat) * read;
    }
    if (!s.through && (s.regs[0x1F] & 1u) != 0u) time += 2.6; // fog
    pixels_ += pixels * time;
    // 6.6 us to fill all of it again.
    cold_bytes_ = std::min(cold_bytes_, size);
    const double fetched = std::min(cold_bytes_, pixels * read * bits / 8.0);
    cold_bytes_ -= fetched;
    pixels_ += fetched * 6600.0 / kTextureMemory;
}

void GeTiming::end_draw(double geometry) {
    // Both work at the same time, so the slower one counts.
    time_ += kPerDraw + std::max(geometry, std::exchange(pixels_, 0.0));
}

void GeTiming::on_vertices(const Registers& regs, uint32_t vertex_type, uint32_t bytes, uint32_t count, uint32_t address) {
    end_draw(vertex_time(regs, vertex_type, bytes, address) * count);
}

void GeTiming::on_bounding_box(uint32_t vertex_type, uint32_t bytes, uint32_t count, uint32_t address) {
    time_ += fetch_time(vertex_type, bytes, address) * count;
}

void GeTiming::on_patches(const Registers& regs, uint32_t patches) {
    // 55.7 thousand patches a second with 16 x 16 parts, 399 thousand with 4 x 4.
    const uint32_t across = std::max(1u, regs[0x36] & 0x7Fu), down = std::max(1u, (regs[0x36] >> 8) & 0x7Fu);
    end_draw(patches * (1480.0 + 64.3 * across * down));
}

double GeTiming::take() { return std::exchange(time_, 0.0); }

} // namespace anypsp::gpu
