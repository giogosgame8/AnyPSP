#include "gpu/pixel_pipeline.hpp"

#include "gpu/ge_math.hpp"
#include "gpu/software_rasterizer.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace anypsp::gpu {
namespace {

// Places in PixelWriter::Values.
enum : size_t { kColor = 0, kU = 4, kV = 5, kQ = 6, kZ = 7, kSpecular = 8, kFog = 11 };

/// Cheaper than std::floor, for values that fit into an int.
int32_t floor_int(float v) {
    const auto i = static_cast<int32_t>(v);
    return i - (v < static_cast<float>(i) ? 1 : 0);
}

/// GE comparison functions shared by the depth, alpha and stencil tests.
template <typename T> bool ge_compare(uint32_t func, T a, T b) {
    switch (func & 7u) {
    case 0: return false;
    case 1: return true;
    case 2: return a == b;
    case 3: return a != b;
    case 4: return a < b;
    case 5: return a <= b;
    case 6: return a > b;
    default: return a >= b;
    }
}

uint32_t decode_target_pixel(const uint8_t* p, uint32_t format) {
    if (format == 3u) {
        uint32_t v = 0;
        std::memcpy(&v, p, 4);
        return v;
    }
    uint16_t raw = 0;
    std::memcpy(&raw, p, 2);
    if (format == 0u) return decode_rgb565(raw) & 0x00FFFFFFu;
    return format == 1u ? decode_rgba5551(raw) : decode_rgba4444(raw);
}

void encode_target_pixel(uint8_t* p, uint32_t format, uint32_t c) {
    const uint32_t r = channel(c, 0), g = channel(c, 8), b = channel(c, 16), a = channel(c, 24);
    uint16_t raw = 0;
    switch (format) {
    case 0: raw = static_cast<uint16_t>((r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11)); break;
    case 1: raw = static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a >> 7) << 15)); break;
    case 2: raw = static_cast<uint16_t>((r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | ((a >> 4) << 12)); break;
    default: std::memcpy(p, &c, 4); return;
    }
    std::memcpy(p, &raw, 2);
}

/// Mip level in sixteenths. `gradient` is by how many texels the coordinates change from one pixel to the next before they
/// are divided by q, so an area that is seen at a slant gets the level of its distance. Measured by the author of
/// PPSSPP's software renderer (Rasterizer.cpp, probes 58 to 60, 92 and 93).
int32_t mip_level(const DrawState& s, float gradient, float q) {
    const int32_t bias = static_cast<int8_t>((s.regs[0xC8] >> 16) & 0xFFu);
    const auto sixteenths = [](float v) { return static_cast<int32_t>(std::floor(ge_log2(std::clamp(std::fabs(v), 1.0e-9f, 1.0e9f)) * 16.0f)); };
    switch (s.regs[0xC8] & 3u) {
    case 0: return sixteenths(gradient) - sixteenths(q) + bias;
    case 2: return 16 + sixteenths(ge_f24_to_f32(s.regs[0xD0])) - sixteenths(q) + bias;
    default: return bias;
    }
}

uint32_t texture_color(const DrawState& s, float u, float v, int32_t level) {
    if (level <= 0) return sample_mip(s, 0, u, v, (s.regs[0xC6] & 0x100u) != 0u);
    const uint32_t filter = s.regs[0xC6] & 7u;
    const bool linear = (filter & 1u) != 0u;
    if ((filter & 4u) == 0u) return sample_mip(s, 0, u, v, linear);
    const auto at = static_cast<uint32_t>(level);
    const auto mip = [&](uint32_t index) { return std::min(index, s.mip_count - 1u); };
    if ((filter & 2u) == 0u) return sample_mip(s, mip((at + 8u) >> 4), u, v, linear);
    const uint32_t part = at & 15u;
    const uint32_t a = sample_mip(s, mip(at >> 4), u, v, linear);
    if (part == 0u || (at >> 4) + 1u >= s.mip_count) return a;
    const uint32_t b = sample_mip(s, mip((at >> 4) + 1u), u, v, linear);
    uint32_t rgba = 0;
    for (uint32_t sh = 0; sh < 32u; sh += 8u) {
        rgba |= ((channel(a, sh) * (16u - part) + channel(b, sh) * part) / 16u) << sh;
    }
    return rgba;
}

} // namespace

void DrawState::prepare() {
    for (uint32_t level = 0; level < mips.size(); ++level) {
        mip_columns[level] = static_cast<float>(1u << (regs[0xB8u + level] & 0xFu));
        mip_rows[level] = static_cast<float>(1u << ((regs[0xB8u + level] >> 8) & 0xFu));
    }
    write_protect = (regs[0xE8] & 0xFFFFFFu) | ((regs[0xE9] & 0xFFu) << 24);
    depth_min = static_cast<float>(regs[0xD6] & 0xFFFFu);
    depth_max = static_cast<float>(regs[0xD7] & 0xFFFFu) + 0.999f;
    clearing = (regs[0xD3] & 1u) != 0u;
    const auto off = [&](uint32_t reg) { return (regs[reg] & 1u) == 0u; };
    plain = target.color && !clearing && off(0x27) && off(0x22) && off(0x24) && off(0x20) && off(0x28) &&
            write_protect == 0u;
    normal_blend = (regs[0xDF] & 0x7FFu) == 0x032u;
}

uint32_t sample_mip(const DrawState& s, uint32_t level, float u, float v, bool linear) {
    const MipLevel& mip = *s.mips[level];
    const auto wrap = [](int32_t i, uint32_t size, bool clamp) -> uint32_t {
        if (clamp) return static_cast<uint32_t>(std::clamp(i, 0, static_cast<int32_t>(size) - 1));
        return static_cast<uint32_t>(i) & (size - 1u); // sizes are powers of two
    };
    const bool clamp_u = (s.regs[0xC7] & 1u) != 0u, clamp_v = (s.regs[0xC7] & 0x100u) != 0u;
    const auto to_texel = [](float t, float size) {
        if (!is_finite(t)) t = 0.0f;
        return static_cast<int32_t>(std::clamp(t * size * 16.0f, -1.0e7f, 1.0e7f)); // sixteenths, rounded toward 0
    };
    int32_t tu = to_texel(u, s.mip_columns[level] * static_cast<float>(mip.times));
    int32_t tv = to_texel(v, s.mip_rows[level] * static_cast<float>(mip.times));
    const uint32_t* texels = mip.rgba.data();
    if (!linear) {
        return texels[static_cast<size_t>(wrap(tv >> 4, mip.height, clamp_v)) * mip.width + wrap(tu >> 4, mip.width, clamp_u)];
    }
    tu -= 8;
    tv -= 8;
    const int32_t x = tu >> 4, y = tv >> 4;
    const auto fx = static_cast<uint32_t>(tu & 15), fy = static_cast<uint32_t>(tv & 15);
    const uint32_t* upper = texels + static_cast<size_t>(wrap(y, mip.height, clamp_v)) * mip.width;
    const uint32_t* lower = texels + static_cast<size_t>(wrap(y + 1, mip.height, clamp_v)) * mip.width;
    const uint32_t left = wrap(x, mip.width, clamp_u), right = wrap(x + 1, mip.width, clamp_u);
    // Two channels at a time. Each of the three steps drops what is below a whole number (probe 52 of PPSSPP's author).
    constexpr uint32_t kEven = 0x00FF00FFu;
    const auto mix = [](uint32_t a, uint32_t b, uint32_t part) {
        const uint32_t even = ((a & kEven) * (16u - part) + (b & kEven) * part) >> 4;
        const uint32_t odd = (((a >> 8) & kEven) * (16u - part) + ((b >> 8) & kEven) * part) << 4;
        return (even & kEven) | (odd & ~kEven);
    };
    return mix(mix(upper[left], upper[right], fx), mix(lower[left], lower[right], fx), fy);
}

// ---------------------------------------------------------------------------
// Shapes: which pixels they can touch
// ---------------------------------------------------------------------------

uint64_t Shape::cost() const {
    if (kind == Kind::Point) return 1;
    if (kind == Kind::Line) return static_cast<uint64_t>(std::max(x1 - x0, y1 - y0)) + 1u;
    const uint64_t box = static_cast<uint64_t>(x1 - x0 + 1) * static_cast<uint64_t>(y1 - y0 + 1);
    return kind == Kind::Triangle ? box / 2u + 1u : box;
}

namespace {

bool has_highlight(const ScreenVertex& v) {
    return v.specular[0] != 0.0f || v.specular[1] != 0.0f || v.specular[2] != 0.0f;
}

/// Cuts the shape to the drawable pixels. False when nothing is left.
bool limit(const DrawState& s, Shape& shape) {
    shape.state = &s;
    shape.x0 = std::max({0, s.scissor_x0, shape.x0});
    shape.y0 = std::max({0, s.scissor_y0, shape.y0});
    shape.x1 = std::min({s.target.columns - 1, s.scissor_x1, shape.x1});
    shape.y1 = std::min({s.target.rows - 1, s.scissor_y1, shape.y1});
    if (!(shape.x0 <= shape.x1 && shape.y0 <= shape.y1)) return false;
    const bool lit = has_highlight(shape.v[0]) || has_highlight(shape.v[1]) || has_highlight(shape.v[2]);
    shape.finish_color = !s.clearing && !s.through && (lit || (s.regs[0x1F] & 1u) != 0u);
    return true;
}

int32_t pixel_of(float v) { return static_cast<int32_t>(std::floor(std::clamp(v, -1.0f, 4096.0f))); }
int32_t last_pixel_of(float v) { return static_cast<int32_t>(std::ceil(std::clamp(v, -1.0f, 4096.0f))) - 1; }

float edge_fn(float ax, float ay, float bx, float by, float px, float py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

} // namespace

bool make_point(const DrawState& s, const ScreenVertex& a, Shape& out) {
    out.kind = Shape::Kind::Point;
    out.v[0] = a;
    out.sampling = {mip_level(s, a.q, a.q)};
    out.x0 = out.x1 = pixel_of(a.x);
    out.y0 = out.y1 = pixel_of(a.y);
    return limit(s, out);
}

bool make_line(const DrawState& s, const ScreenVertex& a, const ScreenVertex& b, Shape& out) {
    if (!(std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y)) < 8192.0f)) return false;
    out.kind = Shape::Kind::Line;
    out.v[0] = a;
    out.v[1] = b;
    out.sampling = {mip_level(s, a.q, a.q)};
    // One more pixel around it for rounding.
    out.x0 = pixel_of(std::min(a.x, b.x)) - 1;
    out.x1 = pixel_of(std::max(a.x, b.x)) + 1;
    out.y0 = pixel_of(std::min(a.y, b.y)) - 1;
    out.y1 = pixel_of(std::max(a.y, b.y)) + 1;
    return limit(s, out);
}

bool make_sprite(const DrawState& s, const ScreenVertex& a, const ScreenVertex& b, Shape& out) {
    const float left = std::min(a.x, b.x), right = std::max(a.x, b.x);
    const float top = std::min(a.y, b.y), bottom = std::max(a.y, b.y);
    if (!(right > left) || !(bottom > top)) return false;
    const auto first = [](float edge) {
        return static_cast<int32_t>(std::ceil(std::clamp(edge, -1.0f, 4096.0f) - 0.5f));
    };
    out.kind = Shape::Kind::Sprite;
    out.x0 = first(left);
    out.x1 = first(right) - 1;
    out.y0 = first(top);
    out.y1 = first(bottom) - 1;
    out.v[0] = a;
    out.v[1] = b;
    if (!limit(s, out)) return false;
    const bool rotated = (a.x < b.x) != (a.y < b.y);
    const float across = rotated ? bottom - top : right - left, down = rotated ? right - left : bottom - top;
    out.sampling = {mip_level(s, b.q * std::max(std::fabs(b.u / b.q - a.u / a.q) * s.mip_columns[0] / across,
                                                std::fabs(b.v / b.q - a.v / a.q) * s.mip_rows[0] / down), b.q)};
    return true;
}

namespace {

/// 1 / area as the GE works it out for a triangle: about 2^(power + 16) / area. The steps were measured by the author of
/// PPSSPP's software renderer (GEMath.cpp, probes 38 to 41); they follow 2^39 / x and its slope at the start of each step.
int64_t setup_reciprocal(uint64_t area, int& power) {
    power = std::bit_width(area) - 1;
    const auto place = static_cast<int64_t>((area << 16) >> power) - 65536, part = place & 255;
    static constexpr auto kSteps = [] {
        std::array<std::array<int64_t, 2>, 256> steps{};
        for (int64_t i = 0; i < 256; ++i) {
            const int64_t x = 65536 + i * 256;
            steps[static_cast<size_t>(i)] = {(int64_t{1} << 39) / x / 16 * 16, (int64_t{1} << 40) / (x * x)};
        }
        steps[0] = {8388735, 257};
        return steps;
    }();
    const auto& [start, slope] = kSteps[static_cast<size_t>(place >> 8)];
    return (2 * start - slope * part) >> 8;
}

/// Makes the planes of a triangle. They hang on one of its corners: the leftmost, or the rightmost when its long side is on
/// the right (Rasterizer.cpp there, probes 21, 36 to 41 and 54).
class PlaneMaker {
public:
    explicit PlaneMaker(const std::array<ScreenVertex, 3>& v) {
        for (size_t i = 0; i < 3; ++i) {
            x[i] = static_cast<int64_t>(v[i].x * 16.0f); // already a whole number
            y[i] = static_cast<int64_t>(v[i].y * 16.0f);
        }
        const int64_t area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        if (area == 0) return;
        sign = area < 0 ? -1 : 1;
        reciprocal = setup_reciprocal(static_cast<uint64_t>(area * sign), power);
        std::array<size_t, 3> down{0, 1, 2};
        std::sort(down.begin(), down.end(), [&](size_t a, size_t b) { return y[a] != y[b] ? y[a] < y[b] : x[a] < x[b]; });
        const auto [top, middle, bottom] = down;
        const bool right = y[top] != y[middle] && y[middle] != y[bottom] &&
                           (x[bottom] - x[top]) * (y[middle] - y[top]) > (y[bottom] - y[top]) * (x[middle] - x[top]);
        for (size_t i = 1; i < 3; ++i) {
            const int64_t further = right ? x[i] - x[corner] : x[corner] - x[i];
            if (further > 0 || (further == 0 && y[i] < y[corner])) corner = i;
        }
    }

    Plane make(const std::array<int64_t, 3>& value) const {
        const int64_t b = value[1] - value[0], c = value[2] - value[0];
        if (b == 0 && c == 0) return {static_cast<uint32_t>(value[0] * 16384), 0, 0};
        const int64_t nx = b * (y[2] - y[0]) - c * (y[1] - y[0]), ny = c * (x[1] - x[0]) - b * (x[2] - x[0]);
        const int64_t kx = (sign * nx * reciprocal) >> (power + 2), ky = (sign * ny * reciprocal) >> (power + 2);
        const int64_t base = value[corner] * 16384 - kx * x[corner] - ky * y[corner];
        return {static_cast<uint32_t>(base), static_cast<uint32_t>(kx), static_cast<uint32_t>(ky)};
    }

private:
    std::array<int64_t, 3> x{}, y{};
    int64_t sign = 1, reciprocal = 0;
    int power = 0;
    size_t corner = 0;
};

} // namespace

std::array<Plane, 9> planes_of(const Shape& shape) {
    std::array<Plane, 9> planes;
    const auto& [a, b, c] = shape.v;
    const PlaneMaker maker(shape.v);
    const auto plane = [&](auto&& value) { return maker.make({value(a), value(b), value(c)}); };
    for (size_t i = 0; i < 4; ++i) planes[i] = plane([&](const ScreenVertex& v) { return int64_t{clamp_u8(v.color[i])}; });
    if (shape.finish_color) {
        for (size_t i = 0; i < 3; ++i) planes[4 + i] = plane([&](const ScreenVertex& v) { return int64_t{clamp_u8(v.specular[i])}; });
        planes[7] = plane([](const ScreenVertex& v) { return static_cast<int64_t>(std::clamp(v.fog * 256.0f, 0.0f, 255.0f)); });
    }
    planes[8] = plane([](const ScreenVertex& v) { return static_cast<int64_t>(std::floor(std::clamp(v.z, -65536.0f, 131071.0f))); });
    return planes;
}

/// Which pixels a line lights and how its values change along it, as the author of PPSSPP's software renderer measured it
/// (Rasterizer.cpp, probes 72, 112, 137, 149 and 150). Each pixel has a diamond around its center that reaches half a pixel up, down, left
/// and right. The pixel is lit when the line leaves that diamond. In each step along its longer direction a line can only enter the
/// diamond that lies around it at the center of the step, so there is one pixel to look at.
void line_pixels(const Shape& shape, int32_t first, int32_t last, std::vector<LinePixel>& out) {
    out.clear();
    const DrawState& s = *shape.state;
    const ScreenVertex &a = shape.v[0], &b = shape.v[1];
    const auto place = [](float v) { return static_cast<int64_t>(std::floor(v * 16.0f)); };
    std::array<int64_t, 2> from{place(a.x), place(a.y)}, to{place(b.x), place(b.y)}; // the longer direction comes first
    const bool wide = std::abs(to[0] - from[0]) > std::abs(to[1] - from[1]);
    if (!wide) {
        std::swap(from[0], from[1]);
        std::swap(to[0], to[1]);
    }
    const int64_t length = std::abs(to[0] - from[0]), direction = to[0] < from[0] ? -1 : 1, across = to[1] - from[1];
    if (length == 0) return;
    int power = 0;
    const int64_t reciprocal = setup_reciprocal(static_cast<uint64_t>(length), power);
    const auto divide = [](int64_t n, int64_t d) { return n / d - (n % d < 0 ? 1 : 0); }; // rounds down
    const auto in_diamond = [](const std::array<int64_t, 2>& point, int64_t x, int64_t y) {
        const int64_t distance = std::abs(point[0] - x) + std::abs(point[1] - y);
        return distance < 8 || (distance == 8 && point[1] < y); // of its border, one half belongs to it
    };
    const bool smooth = (s.regs[0x25] & 1u) != 0u;
    const float one_by_length = 1.0f / static_cast<float>(length);

    const int64_t low = wide ? shape.x0 : first, high = wide ? shape.x1 : last;
    int64_t step = std::max(divide(std::min(from[0], to[0]), 16) - 1, low);
    const int64_t end = std::min(divide(std::max(from[0], to[0]), 16) + 1, high);
    for (; step <= end; ++step) {
        const int64_t center = step * 16 + 8, walk = (center - from[0]) * direction;
        const int64_t row = divide(from[1] * length + walk * across, 16 * length), row_center = row * 16 + 8;
        if (in_diamond(to, center, row_center)) continue;
        if ((walk < 0 || walk > length) && !in_diamond(from, center, row_center)) continue;
        LinePixel pixel{static_cast<int32_t>(wide ? step : row), static_cast<int32_t>(wide ? row : step)};
        if (pixel.x < shape.x0 || pixel.x > shape.x1 || pixel.y < first || pixel.y > last) continue;

        // Whole numbers change like on a triangle, see PlaneMaker. What the texture reads is not exact.
        const auto between = [&](int64_t v0, int64_t v1, int64_t most) {
            return std::clamp<int64_t>((v0 * 16384 + (((v1 - v0) * reciprocal) >> (power + 2)) * walk) >> 14, 0, most);
        };
        const auto byte = [&](float v0, float v1) { return static_cast<float>(between(clamp_u8(v0), clamp_u8(v1), 255)); };
        const float t = static_cast<float>(walk) * one_by_length;
        PixelValues& f = pixel.values;
        for (size_t i = 0; i < 4; ++i) f[kColor + i] = byte(a.color[i], b.color[i]);
        for (size_t i = 0; i < 3; ++i) f[kSpecular + i] = byte(a.specular[i], b.specular[i]);
        f[kFog] = byte(a.fog * 256.0f, b.fog * 256.0f) / 256.0f;
        f[kU] = a.u + (b.u - a.u) * t;
        f[kV] = a.v + (b.v - a.v) * t;
        f[kQ] = a.q + (b.q - a.q) * t;
        const auto depth = [](float v) { return static_cast<int64_t>(std::floor(std::clamp(v, 0.0f, 65535.0f))); };
        f[kZ] = static_cast<float>(between(depth(a.z), depth(b.z), 65535));
        if (smooth) { // the distance from the line becomes the alpha
            const int64_t slope = (-16 * across * reciprocal) >> (power + 2);
            const int64_t away = (16 * (row_center - from[1]) * 16384 + slope * walk) >> 14;
            f[kColor + 3] = static_cast<float>(std::clamp<int64_t>(128 - std::abs(away), 0, 255));
        }
        out.push_back(pixel);
    }
}

bool make_triangle(const DrawState& s, const ScreenVertex& a, const ScreenVertex& in_b, const ScreenVertex& in_c,
                   bool cull, Shape& out) {
    float area = edge_fn(a.x, a.y, in_b.x, in_b.y, in_c.x, in_c.y);
    if (!std::isfinite(area) || area == 0.0f) return false;
    if (cull && (s.regs[0x1D] & 1u) && !s.clearing) {
        // Negative areas are clockwise on screen. Mode 0 drops them, mode 1 the others.
        if ((area < 0.0f) == ((s.regs[0x9B] & 1u) == 0u)) return false;
    }
    out.kind = Shape::Kind::Triangle;
    out.x0 = pixel_of(std::min({a.x, in_b.x, in_c.x}));
    // An edge between two pixels does not reach the next one. Games keep palettes right behind a picture.
    out.x1 = last_pixel_of(std::max({a.x, in_b.x, in_c.x}));
    out.y0 = pixel_of(std::min({a.y, in_b.y, in_c.y}));
    out.y1 = last_pixel_of(std::max({a.y, in_b.y, in_c.y}));
    const bool swap = area < 0.0f;
    const ScreenVertex& b = swap ? in_c : in_b;
    const ScreenVertex& c = swap ? in_b : in_c;
    area = std::fabs(area);
    out.v = {a, b, c};
    if (!limit(s, out)) return false;
    out.sampling = {};
    // Without mip levels and with one filter for all sizes the level does not matter.
    const uint32_t filter = s.regs[0xC6];
    out.sampling.per_pixel = s.textured && ((filter & 4u) != 0u || (filter & 1u) != ((filter >> 8) & 1u));
    if (out.sampling.per_pixel) {
        const float inv_area = 1.0f / area;
        const std::array<float, 3> dx{c.y - b.y, a.y - c.y, b.y - a.y}, dy{b.x - c.x, c.x - a.x, a.x - b.x};
        const auto gradient = [&](const std::array<float, 3>& k, float p, float q, float r) {
            return (k[0] * p + k[1] * q + k[2] * r) * inv_area;
        };
        out.sampling.gradient = {gradient(dx, a.u, b.u, c.u), gradient(dx, a.v, b.v, c.v), gradient(dy, a.u, b.u, c.u), gradient(dy, a.v, b.v, c.v)};
    }
    return true;
}

// ---------------------------------------------------------------------------
// Shapes: their pixels
// ---------------------------------------------------------------------------

PixelWriter::Values PixelWriter::values_of(const ScreenVertex& v) {
    return {v.color[0], v.color[1], v.color[2], v.color[3], v.u, v.v, v.q, v.z,
            v.specular[0], v.specular[1], v.specular[2], v.fog};
}

void PixelWriter::draw(const Shape& shape, int32_t first, int32_t last) {
    first = std::max(first, shape.y0);
    last = std::min(last, shape.y1);
    if (first > last) return;
    switch (shape.kind) {
    case Shape::Kind::Point: {
        const Values f = values_of(shape.v[0]);
        draw_fragment(shape, shape.x0, shape.y0, f, color_of(f));
        break;
    }
    case Shape::Kind::Line: draw_line(shape, first, last); break;
    case Shape::Kind::Triangle: draw_triangle(shape, first, last); break;
    case Shape::Kind::Sprite: draw_sprite(shape, first, last); break;
    }
}

void PixelWriter::draw_line(const Shape& shape, int32_t first, int32_t last) {
    line_pixels(shape, first, last, m_line);
    for (const LinePixel& pixel : m_line) draw_fragment(shape, pixel.x, pixel.y, pixel.values, color_of(pixel.values));
}

void PixelWriter::draw_sprite(const Shape& shape, int32_t first, int32_t last) {
    const DrawState& s = *shape.state;
    const ScreenVertex &a = shape.v[0], &b = shape.v[1];
    // Sprites are flat: color, depth and fog come from the second vertex. When
    // exactly one axis runs backwards the GE rotates the texture by 90 degrees.
    const bool rotated = (a.x < b.x) != (a.y < b.y);
    Values f = values_of(b);
    f[kQ] = 1.0f;
    const uint32_t color = color_of(f);
    const float au = a.u / a.q, av = a.v / a.q, bu = b.u / b.q, bv = b.v / b.q;
    // With a texture matrix, Q changes from left to right.
    const bool projected = !s.through && (s.regs[0xC0] & 3u) == 1u;
    for (int32_t y = first; y <= last; ++y) {
        const float ty = (static_cast<float>(y) + 0.5f - a.y) / (b.y - a.y);
        for (int32_t x = shape.x0; x <= shape.x1; ++x) {
            const float tx = (static_cast<float>(x) + 0.5f - a.x) / (b.x - a.x);
            if (projected) {
                f[kU] = a.u + (b.u - a.u) * (rotated ? ty : tx);
                f[kV] = a.v + (b.v - a.v) * (rotated ? tx : ty);
                f[kQ] = a.q + (b.q - a.q) * tx;
            } else {
                f[kU] = au + (bu - au) * (rotated ? ty : tx);
                f[kV] = av + (bv - av) * (rotated ? tx : ty);
            }
            draw_fragment(shape, x, y, f, color);
        }
    }
}

namespace {

/// One side of a triangle.
struct Edge {
    Edge(const ScreenVertex& p, const ScreenVertex& q)
        : px(p.x), py(p.y), across(q.y - p.y), along(q.x - p.x),
          // Pixels exactly on an edge belong to one triangle only (top-left rule).
          owned(p.y > q.y ? false : (p.y == q.y ? p.x > q.x : true)) {}

    float at(int32_t x, float row) const { return (static_cast<float>(x) + 0.5f - px) * across - row; }
    bool outside(int32_t x, float row) const {
        const float w = at(x, row);
        return w < 0.0f || (w == 0.0f && !owned);
    }

    /// Cuts the pixels outside of this side off a row. The value only ever grows or shrinks along
    /// the row, even when rounded, so what is left is one piece.
    void cut(float row, int32_t& first, int32_t& last) const {
        if (first > last) return;
        if (across == 0.0f) {
            if (outside(first, row)) last = first - 1;
            return;
        }
        const float crossing =
            std::clamp(row / across + px, static_cast<float>(first), static_cast<float>(last) + 1.0f);
        int32_t x = std::clamp(static_cast<int32_t>(crossing), first, last);
        if (across > 0.0f) {
            while (x > first && !outside(x - 1, row)) --x;
            while (x <= last && outside(x, row)) ++x;
            first = x;
        } else {
            while (x < last && !outside(x + 1, row)) ++x;
            while (x >= first && outside(x, row)) --x;
            last = x;
        }
    }

    float px, py, across, along;
    bool owned;
};

} // namespace

void PixelWriter::draw_triangle(const Shape& shape, int32_t first, int32_t last) {
    const ScreenVertex &a = shape.v[0], &b = shape.v[1], &c = shape.v[2];
    const Values va = values_of(a), vb = values_of(b), vc = values_of(c);
    const float inv_area = 1.0f / edge_fn(a.x, a.y, b.x, b.y, c.x, c.y);
    const Edge e0(b, c), e1(c, a), e2(a, b);
    const auto planes = planes_of(shape);
    for (int32_t y = first; y <= last; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        const float r0 = (py - e0.py) * e0.along, r1 = (py - e1.py) * e1.along, r2 = (py - e2.py) * e2.along;
        int32_t from = shape.x0, to = shape.x1;
        e0.cut(r0, from, to);
        e1.cut(r1, from, to);
        e2.cut(r2, from, to);
        for (int32_t x = from; x <= to; ++x) {
            const float wa = e0.at(x, r0) * inv_area, wb = e1.at(x, r1) * inv_area, wc = e2.at(x, r2) * inv_area;
            Values f;
            for (size_t k = kU; k <= kQ; ++k) f[k] = va[k] * wa + vb[k] * wb + vc[k] * wc;
            const int32_t column = x * 16 + 8, row = y * 16 + 8;
            const auto value = [&](size_t i) { return planes[i].at(column, row); };
            uint32_t color = 0;
            for (uint32_t i = 0; i < 4u; ++i) color |= static_cast<uint32_t>(std::clamp(value(i), 0, 255)) << (i * 8u);
            if (shape.finish_color) {
                for (size_t i = 0; i < 3; ++i) f[kSpecular + i] = static_cast<float>(std::clamp(value(4 + i), 0, 255));
                f[kFog] = static_cast<float>(std::clamp(value(7), 0, 255)) / 256.0f;
            }
            f[kZ] = static_cast<float>(value(8));
            draw_fragment(shape, x, y, f, color);
        }
    }
}

/// Finds a depth value. The GE spreads its depth buffer over VRAM in the order that the mirror at
/// 0x04600000 undoes, so programs that read depth there get plain rows.
uint8_t* PixelWriter::depth_pixel(const DrawState& s, int32_t x, int32_t y) {
    const uint32_t addr = 0x04600000u + (s.regs[0x9E] & 0x1FFFF0u) + static_cast<uint32_t>(y) * s.target.depth_stride +
                          static_cast<uint32_t>(x) * 2u;
    if ((addr & ~31u) != m_depth_block) {
        m_depth_block = addr & ~31u;
        m_depth_data = (*s.host)(m_depth_block, 32);
    }
    return m_depth_data ? m_depth_data + (addr & 31u) : nullptr;
}

/// Runs the per-pixel tests, blending and masking for one source color.
void PixelWriter::write_pixel(const DrawState& s, int32_t x, int32_t y, float z, uint32_t src) {
    if (x < std::max(0, s.scissor_x0) || y < std::max(0, s.scissor_y0) || x > s.scissor_x1 || y > s.scissor_y1 ||
        x >= s.target.columns || y >= s.target.rows) {
        return;
    }
    const bool bound = s.target.color != nullptr;
    const size_t local = static_cast<size_t>(y) * s.surface_width + static_cast<size_t>(x);
    uint8_t* color = bound ? s.target.color + static_cast<size_t>(y) * s.target.color_stride +
                                 static_cast<size_t>(x) * (s.target.format == 3u ? 4u : 2u)
                           : nullptr;
    uint8_t* depth = s.target.depth ? depth_pixel(s, x, y) : nullptr;
    const auto write_depth = [&] {
        if (depth) {
            const auto v = static_cast<uint16_t>(std::clamp(z, 0.0f, 65535.0f));
            std::memcpy(depth, &v, 2);
        } else if (!bound) {
            s.surface_depth[local] = z;
        }
    };
    const uint32_t dst = bound ? decode_target_pixel(color, s.target.format) : s.surface[local];
    const auto store = [&](uint32_t c) {
        if (bound) encode_target_pixel(color, s.target.format, c);
        else s.surface[local] = c;
        ++m_written;
    };

    const uint32_t write_protect = s.write_protect;
    const auto dithered = [&](uint32_t c) {
        if (!(s.regs[0x20] & 1u)) return c;
        const auto entry = static_cast<int32_t>((s.regs[0xE2u + (static_cast<uint32_t>(y) & 3u)] >> ((x & 3) * 4)) & 15u);
        const int32_t change = entry - (entry & 8) * 2;
        uint32_t result = c & 0xFF000000u;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            result |= static_cast<uint32_t>(std::clamp(static_cast<int32_t>(channel(c, sh)) + change, 0, 255)) << sh;
        }
        return result;
    };
    if (s.clearing) { // clear mode bypasses every test
        const uint32_t keep = write_protect | ((s.regs[0xD3] & 0x100u) ? 0u : 0x00FFFFFFu) |
                              ((s.regs[0xD3] & 0x200u) ? 0u : 0xFF000000u);
        src = dithered(src);
        store((dst & keep) | (src & ~keep));
        if (s.regs[0xD3] & 0x400u) write_depth();
        return;
    }

    if (bound && !s.through && (s.regs[0x1C] & 1u)) z = std::clamp(z, 0.0f, 65535.0f);
    if (bound && !s.through && (z < s.depth_min || z > s.depth_max)) return;
    if (s.regs[0x27] & 1u) {
        const uint32_t mask = s.regs[0xDA] & 0xFFFFFFu;
        const bool equal = (src & mask) == (s.regs[0xD9] & mask);
        const uint32_t func = s.regs[0xD8] & 3u;
        if (func == 0u || (func == 2u && !equal) || (func == 3u && equal)) return;
    }
    if (s.regs[0x22] & 1u) {
        const uint32_t mask = channel(s.regs[0xDB], 16);
        if (!ge_compare(s.regs[0xDB], channel(src, 24) & mask, channel(s.regs[0xDB], 8) & mask)) return;
    }

    // The target's alpha channel doubles as the stencil buffer.
    const bool stencil_test = (s.regs[0x24] & 1u) != 0u;
    uint32_t stencil = channel(dst, 24);
    const uint32_t reference = channel(s.regs[0xDC], 8);
    const uint32_t stencil_step = !bound ? 1u : (s.target.format == 1u ? 128u : (s.target.format == 2u ? 16u : 1u));
    const auto stencil_op = [&](uint32_t shift) {
        switch ((s.regs[0xDD] >> shift) & 7u) {
        case 1: return 0u;
        case 2: return reference;
        case 3: return stencil ^ 0xFFu;
        case 4: return std::min(255u, stencil + stencil_step);
        case 5: return stencil - std::min(stencil, stencil_step);
        default: return stencil;
        }
    };
    const auto store_stencil = [&](uint32_t value) {
        const uint32_t c = (dst & 0x00FFFFFFu) | (value << 24);
        store((dst & write_protect) | (c & ~write_protect));
    };
    if (stencil_test) {
        const uint32_t mask = channel(s.regs[0xDC], 16);
        if (!ge_compare(s.regs[0xDC], reference & mask, stencil & mask)) {
            store_stencil(stencil_op(0));
            return;
        }
    }
    if (s.z_test) {
        float current = 0.0f;
        if (depth) {
            uint16_t v = 0;
            std::memcpy(&v, depth, 2);
            current = static_cast<float>(v);
            z = std::floor(std::clamp(z, 0.0f, 65535.0f));
        } else if (!bound) {
            current = s.surface_depth[local];
        }
        if ((depth || !bound) && !ge_compare(s.regs[0xDE], z, current)) {
            if (stencil_test) store_stencil(stencil_op(8));
            return;
        }
        if (!(s.regs[0xE7] & 1u)) write_depth();
    }
    if (stencil_test) stencil = stencil_op(16);

    uint32_t out = src;
    if (s.blend) {
        const uint32_t mode = s.regs[0xDF];
        const uint32_t sa = channel(src, 24), da = channel(dst, 24);
        const auto factor = [&](uint32_t kind, uint32_t other, uint32_t fixed) -> uint32_t {
            switch (kind) {
            case 0: return other;
            case 1: return 255u - other;
            case 2: return sa;
            case 3: return 255u - sa;
            case 4: return da;
            case 5: return 255u - da;
            case 6: return 2u * sa;
            case 7: return 255u - std::min(255u, 2u * sa);
            case 8: return 2u * da;
            case 9: return 255u - std::min(255u, 2u * da);
            default: return fixed;
            }
        };
        out = src & 0xFF000000u;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            const auto from = channel(src, sh), d = channel(dst, sh);
            const int32_t a = static_cast<int32_t>(mul_channel(from, factor(mode & 15u, d, channel(s.regs[0xE0], sh))));
            const int32_t b = static_cast<int32_t>(mul_channel(d, factor((mode >> 4) & 15u, from, channel(s.regs[0xE1], sh))));
            int32_t c = 0;
            switch ((mode >> 8) & 7u) {
            case 1: c = a - b; break;
            case 2: c = b - a; break;
            case 3: c = static_cast<int32_t>(std::min(from, d)); break;
            case 4: c = static_cast<int32_t>(std::max(from, d)); break;
            case 5: c = std::abs(static_cast<int32_t>(from) - static_cast<int32_t>(d)); break;
            default: c = a + b; break;
            }
            out |= static_cast<uint32_t>(std::clamp(c, 0, 255)) << sh;
        }
        if (!bound) out = (out & 0x00FFFFFFu) | (std::min(255u, sa + da * (255u - sa) / 255u) << 24);
    }
    out = dithered(out);
    if (s.regs[0x28] & 1u) {
        const uint32_t from = out, d = dst;
        uint32_t r = from;
        switch (s.regs[0xE6] & 15u) {
        case 0: r = 0; break;
        case 1: r = from & d; break;
        case 2: r = from & ~d; break;
        case 3: r = from; break;
        case 4: r = ~from & d; break;
        case 5: r = d; break;
        case 6: r = from ^ d; break;
        case 7: r = from | d; break;
        case 8: r = ~(from | d); break;
        case 9: r = ~(from ^ d); break;
        case 10: r = ~d; break;
        case 11: r = from | ~d; break;
        case 12: r = ~from; break;
        case 13: r = ~from | d; break;
        case 14: r = ~(from & d); break;
        default: r = 0xFFFFFFFFu; break;
        }
        out = (r & 0x00FFFFFFu) | (from & 0xFF000000u);
    }
    // In guest memory alpha only changes through the stencil operation.
    if (bound) out = (out & 0x00FFFFFFu) | (stencil << 24);
    store((dst & write_protect) | (out & ~write_protect));
}

uint32_t PixelWriter::color_of(const Values& f) {
    return pack_rgba(clamp_u8(f[kColor]), clamp_u8(f[kColor + 1]), clamp_u8(f[kColor + 2]), clamp_u8(f[kColor + 3]));
}

/// The usual case of write_pixel(): only a depth test and simple blending. The pixel must be
/// inside of the drawing area.
void PixelWriter::write_plain(const DrawState& s, int32_t x, int32_t y, float z, uint32_t src) {
    if (!s.through) {
        if (s.regs[0x1C] & 1u) z = std::clamp(z, 0.0f, 65535.0f);
        if (z < s.depth_min || z > s.depth_max) return;
    }
    if (s.z_test) {
        if (uint8_t* depth = s.target.depth ? depth_pixel(s, x, y) : nullptr) {
            uint16_t current = 0;
            std::memcpy(&current, depth, 2);
            const auto own = static_cast<uint16_t>(std::clamp(z, 0.0f, 65535.0f));
            if (!ge_compare(s.regs[0xDE], own, current)) return;
            if (!(s.regs[0xE7] & 1u)) std::memcpy(depth, &own, 2);
        }
    }
    ++m_written;
    const uint32_t format = s.target.format;
    uint8_t* color = s.target.color + static_cast<size_t>(y) * s.target.color_stride +
                     static_cast<size_t>(x) * (format == 3u ? 4u : 2u);
    const uint32_t dst = decode_target_pixel(color, format);
    if (s.blend) {
        const uint32_t alpha = 2u * channel(src, 24) + 1u, rest = 512u - alpha; // 2 * (255 - a) + 1
        uint32_t out = 0;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            const uint32_t c = (2u * channel(src, sh) + 1u) * alpha / 1024u +
                               (2u * channel(dst, sh) + 1u) * rest / 1024u;
            out |= std::min(c, 255u) << sh;
        }
        src = out;
    }
    encode_target_pixel(color, format, (src & 0x00FFFFFFu) | (dst & 0xFF000000u));
}

/// Textures, fogs and writes one interpolated fragment.
void PixelWriter::draw_fragment(const Shape& shape, int32_t x, int32_t y, const Values& f, uint32_t col) {
    const DrawState& s = *shape.state;
    const Sampling& sampling = shape.sampling;
    if (!s.clearing && s.textured) {
        const float inv_q = f[kQ] != 0.0f ? 1.0f / f[kQ] : 0.0f;
        const float u = f[kU] * inv_q, v = f[kV] * inv_q;
        int32_t level = sampling.level;
        if (sampling.per_pixel) {
            const auto& g = sampling.gradient;
            const float columns = s.mip_columns[0], rows = s.mip_rows[0];
            level = mip_level(s, std::max({std::fabs(g[0]) * columns, std::fabs(g[1]) * rows, std::fabs(g[2]) * columns,
                                           std::fabs(g[3]) * rows}), f[kQ]);
        }
        // Projected coordinates behind the projector always read the last texel.
        const MipLevel& base = *s.mips[0];
        const bool behind = f[kQ] <= 0.0f && !s.through && (s.regs[0xC0] & 3u) == 1u;
        const uint32_t texel = behind ? base.rgba[(base.height - 1u) * size_t{base.width} + base.width - 1u]
                                      : texture_color(s, u, v, level);
        const uint32_t func = s.regs[0xC9] & 7u;
        const bool use_alpha = (s.regs[0xC9] & 0x100u) != 0u;
        const uint32_t scale = (s.regs[0xC9] & 0x10000u) ? 2u : 1u;
        const uint32_t ta = channel(texel, 24), ca = channel(col, 24);
        uint32_t alpha = use_alpha ? (ca + 1u) * ta / 256u : ca;
        uint32_t rgb = 0;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            const uint32_t t = channel(texel, sh), c = channel(col, sh), env = channel(s.regs[0xCA], sh);
            uint32_t value = 0; // times 256
            switch (func) {
            case 0: value = (c + 1u) * t; break;                                                  // modulate
            case 1: value = use_alpha ? c * (255u - ta) + t * ta + 255u : t * 256u; break;        // decal
            case 2: value = c * (255u - t) + env * t + 255u; break;                               // blend
            case 3: value = t * 256u; break;                                                      // replace
            default: value = (c + t) * 256u; break;                                               // add
            }
            rgb |= std::min(255u, value * scale / 256u) << sh;
        }
        if (func == 1u) alpha = ca;
        else if (func == 3u) alpha = use_alpha ? ta : ca;
        col = rgb | (alpha << 24);
    }
    if (shape.finish_color) {
        uint32_t rgb = 0;
        const bool fog = (s.regs[0x1F] & 1u) != 0u;
        const auto k = static_cast<uint32_t>(std::clamp(f[kFog] * 256.0f, 0.0f, 255.0f));
        for (uint32_t i = 0; i < 3u; ++i) {
            uint32_t c = std::min(255u, channel(col, i * 8u) + clamp_u8(f[kSpecular + i]));
            if (fog) c = (c * k + channel(s.regs[0xCF], i * 8u) * (255u - k) + 255u) / 256u;
            rgb |= c << (i * 8u);
        }
        col = rgb | (col & 0xFF000000u);
    }
    const bool inside = shape.kind == Shape::Kind::Triangle || shape.kind == Shape::Kind::Sprite;
    if (s.plain && inside && (!s.blend || s.normal_blend)) write_plain(s, x, y, f[kZ], col);
    else write_pixel(s, x, y, f[kZ], col);
}

} // namespace anypsp::gpu
