#include "gpu/software_rasterizer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <tuple>
#include <utility>

namespace anypsp::gpu {
namespace {

float ge_f24_to_f32(uint32_t data24) {
    const uint32_t bits = (data24 & 0x00FFFFFFu) << 8;
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

float edge_fn(float ax, float ay, float bx, float by, float px, float py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

/// Widens a color channel the way the GE does: the top bits fill up the low ones.
uint32_t expand5(uint32_t v) { v &= 0x1Fu; return (v << 3) | (v >> 2); }
uint32_t expand6(uint32_t v) { v &= 0x3Fu; return (v << 2) | (v >> 4); }

} // namespace

std::vector<uint8_t> unswizzle_16x8(const uint8_t* src, uint32_t row_bytes, uint32_t height) {
    if (!src || row_bytes < 16u || (row_bytes % 16u) != 0u || height == 0u) {
        return {};
    }
    std::vector<uint8_t> dst(static_cast<size_t>(row_bytes) * height, 0);
    const uint32_t row_blocks = row_bytes / 16u;
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t block_y = y / 8u;
        const uint32_t in_block_y = y % 8u;
        for (uint32_t bx = 0; bx < row_blocks; ++bx) {
            const uint32_t block_idx = block_y * row_blocks + bx;
            const size_t src_off = static_cast<size_t>(block_idx) * 128u + in_block_y * 16u;
            const size_t dst_off = static_cast<size_t>(y) * row_bytes + bx * 16u;
            std::memcpy(dst.data() + dst_off, src + src_off, 16u);
        }
    }
    return dst;
}

uint32_t decode_rgb565(uint16_t raw) {
    return 0xFF000000u | (expand5(raw >> 11) << 16) | (expand6(raw >> 5) << 8) | expand5(raw);
}

uint32_t decode_rgba5551(uint16_t raw) {
    const uint32_t a = (raw & 0x8000u) ? 255u : 0u;
    return (a << 24) | (expand5(raw >> 10) << 16) | (expand5(raw >> 5) << 8) | expand5(raw);
}

uint32_t decode_rgba4444(uint16_t raw) {
    const uint32_t r = ((raw >> 0) & 0xFu) * 17u;
    const uint32_t g = ((raw >> 4) & 0xFu) * 17u;
    const uint32_t b = ((raw >> 8) & 0xFu) * 17u;
    const uint32_t a = ((raw >> 12) & 0xFu) * 17u;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

uint32_t transform_clut_index(uint32_t index, uint32_t clut_format) {
    const uint32_t palette_format = clut_format & 0x3u;
    // The GE CLUT buffer is 1 KiB: 256 RGBA8888 entries or 512 16-bit entries.
    const uint32_t wrap_mask = (palette_format == 3u) ? 0xFFu : 0x1FFu;
    const uint32_t shift = (clut_format >> 2) & 0x1Fu;
    const uint32_t mask = (clut_format >> 8) & 0xFFu;
    const uint32_t start = ((clut_format >> 16) & 0x1Fu) << 4;
    return ((index >> shift) & mask) | (start & wrap_mask);
}

std::vector<uint32_t> decode_clut_t4(const uint8_t* indices, uint32_t width, uint32_t height,
                                     const uint32_t* clut16) {
    const size_t count = static_cast<size_t>(width) * height;
    std::vector<uint32_t> out(count, 0);
    for (size_t i = 0; i < count; ++i) {
        const uint8_t byte = indices[i / 2];
        const uint8_t idx = (i % 2 == 0) ? (byte & 0x0Fu) : ((byte >> 4) & 0x0Fu);
        out[i] = clut16[idx];
    }
    return out;
}

std::vector<uint32_t> decode_clut_t8(const uint8_t* indices, uint32_t width, uint32_t height,
                                     const uint32_t* clut256) {
    const size_t count = static_cast<size_t>(width) * height;
    std::vector<uint32_t> out(count, 0);
    for (size_t i = 0; i < count; ++i) {
        out[i] = clut256[indices[i]];
    }
    return out;
}

namespace {

using Vec3 = std::array<float, 3>;

float dot3(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

Vec3 normalized(const Vec3& v) {
    const float len = std::sqrt(dot3(v, v));
    if (!(len > 0.0f)) return v;
    return {v[0] / len, v[1] / len, v[2] / len};
}

Vec3 transform_point(const float* m, const Vec3& v) {
    return {m[0] * v[0] + m[3] * v[1] + m[6] * v[2] + m[9],
            m[1] * v[0] + m[4] * v[1] + m[7] * v[2] + m[10],
            m[2] * v[0] + m[5] * v[1] + m[8] * v[2] + m[11]};
}

Vec3 rotate(const float* m, const Vec3& v) {
    return {m[0] * v[0] + m[3] * v[1] + m[6] * v[2], m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
            m[2] * v[0] + m[5] * v[1] + m[8] * v[2]};
}

uint32_t channel(uint32_t rgba, uint32_t shift) { return (rgba >> shift) & 0xFFu; }

uint32_t pack_rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    return r | (g << 8) | (b << 16) | (a << 24);
}

/// Product of two color channels, where 255 stands for 1. Rounds like the GE; `b` may be above 255.
uint32_t mul_channel(uint32_t a, uint32_t b) { return (2u * a + 1u) * (2u * b + 1u) / 1024u; }

/// The GE takes straight lines between powers of two for log2 and exp2.
float ge_log2(float v) {
    int power = 0;
    const float mantissa = std::frexp(v, &power) * 2.0f;
    return static_cast<float>(power - 1) + mantissa - 1.0f;
}

/// Powers of lights.
float ge_pow(float base, float exponent) {
    if (exponent <= 0.0f) return 1.0f;
    if (!(base > 0.0f)) return 0.0f;
    const float log = ge_log2(base) * exponent;
    const float whole = std::floor(log);
    return std::ldexp(1.0f + log - whole, static_cast<int>(std::max(whole, -64.0f)));
}

uint32_t clamp_u8(float v) {
    // The small addition keeps interpolation errors from losing a whole step.
    return static_cast<uint32_t>(std::clamp(v + 0.01f, 0.0f, 255.0f));
}

/// The GE computes with 24-bit floats: the low 8 bits of the mantissa are missing.
float ge_float(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    bits &= 0xFFFFFF00u;
    std::memcpy(&v, &bits, sizeof(bits));
    return v;
}

/// Adds like the GE, which first cuts both numbers to the precision of the larger one.
float ge_add(float a, float b) {
    if (b == 0.0f) return a;
    const float larger = std::max(std::fabs(a), std::fabs(b));
    if (!(larger > 0.0f) || !std::isfinite(larger)) return a + b;
    int exponent = 0;
    std::frexp(larger, &exponent);
    const float step = std::ldexp(1.0f, exponent - 16);
    return (std::trunc(a / step) + std::trunc(b / step)) * step;
}

/// Reciprocal the way the GE finds it: straight lines between 128 points per power of two.
float ge_reciprocal(float w) {
    int exponent = 0;
    const float m = std::frexp(std::fabs(w), &exponent) * 256.0f; // 128 to 256
    const float low = std::floor(m);
    const float r = 256.0f / low + (256.0f / (low + 1.0f) - 256.0f / low) * (m - low);
    return std::copysign(ge_float(std::ldexp(r, -exponent)), w);
}

/// A NaN counts as an infinity with its sign.
float nan_to_infinity(float v) { return std::isnan(v) ? std::copysign(INFINITY, v) : v; }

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

/// Decodes one 4x4 GE DXT block. The GE stores the index rows before the two
/// endpoint colors, and the alpha block after the color block.
void decode_dxt_block(const uint8_t* src, uint32_t format, uint32_t out[16]) {
    const auto rd16 = [](const uint8_t* p) { return static_cast<uint32_t>(p[0] | (p[1] << 8)); };
    const uint32_t c0 = rd16(src + 4), c1 = rd16(src + 6);
    const auto expand = [](uint32_t c) -> std::array<uint32_t, 3> {
        return {((c >> 11) & 0x1Fu) << 3, ((c >> 5) & 0x3Fu) << 2, (c & 0x1Fu) << 3};
    };
    const auto a = expand(c0), b = expand(c1);
    std::array<uint32_t, 4> colors{};
    colors[0] = pack_rgba(a[0], a[1], a[2], 255u);
    colors[1] = pack_rgba(b[0], b[1], b[2], 255u);
    if (c0 > c1) {
        colors[2] = pack_rgba((2 * a[0] + b[0]) / 3, (2 * a[1] + b[1]) / 3, (2 * a[2] + b[2]) / 3, 255u);
        colors[3] = pack_rgba((a[0] + 2 * b[0]) / 3, (a[1] + 2 * b[1]) / 3, (a[2] + 2 * b[2]) / 3, 255u);
    } else {
        colors[2] = pack_rgba((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2, 255u);
        colors[3] = 0u;
    }
    std::array<uint32_t, 8> alphas{};
    uint64_t alpha_bits = 0;
    if (format == 10u) {
        for (int i = 0; i < 6; ++i) alpha_bits |= static_cast<uint64_t>(src[8 + i]) << (8 * i);
        const uint32_t a0 = src[14], a1 = src[15];
        alphas[0] = a0;
        alphas[1] = a1;
        for (uint32_t i = 2; i < 8; ++i) {
            if (a0 > a1) alphas[i] = ((8u - i) * a0 + (i - 1u) * a1) / 7u;
            else alphas[i] = i < 6u ? ((6u - i) * a0 + (i - 1u) * a1) / 5u : (i == 6u ? 0u : 255u);
        }
    }
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 4; ++x) {
            uint32_t c = colors[(src[y] >> (x * 2u)) & 3u];
            const uint32_t i = y * 4u + x;
            if (format == 9u) {
                const uint32_t nibble = (rd16(src + 8 + y * 2u) >> (x * 4u)) & 0xFu;
                c = (c & 0x00FFFFFFu) | (nibble << 28);
            } else if (format == 10u) {
                c = (c & 0x00FFFFFFu) | (alphas[(alpha_bits >> (3u * i)) & 7u] << 24);
            }
            out[i] = c;
        }
    }
}

struct VertexLayout {
    uint32_t weight_count = 0, weight_fmt = 0, tex_fmt = 0, color_fmt = 0, normal_fmt = 0, pos_fmt = 0;
    uint32_t weight_off = 0, tex_off = 0, color_off = 0, normal_off = 0, pos_off = 0;
    uint32_t morph_count = 1;
    uint32_t morph_stride = 0; // one morph target
    uint32_t stride = 0;       // the whole vertex
};

VertexLayout vertex_layout(uint32_t type) {
    VertexLayout l;
    l.tex_fmt = type & 3u;
    l.color_fmt = (type >> 2) & 7u;
    l.normal_fmt = (type >> 5) & 3u;
    l.pos_fmt = (type >> 7) & 3u;
    l.weight_fmt = (type >> 9) & 3u;
    l.weight_count = l.weight_fmt ? ((type >> 14) & 7u) + 1u : 0u;
    l.morph_count = ((type >> 18) & 7u) + 1u;
    constexpr uint32_t kSize[4] = {0, 1, 2, 4};
    uint32_t cur = 0, align = 1;
    const auto place = [&](uint32_t size, uint32_t count) {
        if (size == 0) return cur;
        align = std::max(align, size);
        cur = (cur + size - 1u) & ~(size - 1u);
        const uint32_t at = cur;
        cur += size * count;
        return at;
    };
    l.weight_off = place(kSize[l.weight_fmt], l.weight_count);
    l.tex_off = place(kSize[l.tex_fmt], 2);
    l.color_off = place(l.color_fmt == 7u ? 4u : (l.color_fmt >= 4u ? 2u : 0u), 1);
    l.normal_off = place(kSize[l.normal_fmt], 3);
    l.pos_off = place(kSize[l.pos_fmt], 3);
    l.morph_stride = (cur + align - 1u) & ~(align - 1u);
    l.stride = l.morph_stride * l.morph_count;
    return l;
}

float read_component(const uint8_t* p, uint32_t fmt, uint32_t index, bool raw, bool is_signed = true) {
    switch (fmt) {
    case 1: {
        const float v = is_signed ? static_cast<float>(static_cast<int8_t>(p[index])) : static_cast<float>(p[index]);
        return raw ? v : v / 128.0f;
    }
    case 2: {
        uint16_t bits = 0;
        std::memcpy(&bits, p + index * 2u, 2);
        const float v = is_signed ? static_cast<float>(static_cast<int16_t>(bits)) : static_cast<float>(bits);
        return raw ? v : v / 32768.0f;
    }
    case 3: {
        float v = 0.0f;
        std::memcpy(&v, p + index * 4u, 4);
        return v;
    }
    default: return 0.0f;
    }
}

} // namespace

uint32_t ge_vertex_size(uint32_t vertex_type) { return vertex_layout(vertex_type).stride; }

SoftwareGeBackend::SoftwareGeBackend(uint32_t width, uint32_t height)
    : width_(width), height_(height),
      fb_(static_cast<size_t>(width) * height, 0),
      z_buf_(static_cast<size_t>(width) * height, 1.0f),
      scissor_x1_(width > 0 ? static_cast<int32_t>(width - 1) : 0),
      scissor_y1_(height > 0 ? static_cast<int32_t>(height - 1) : 0) {
    world_mtx_ = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    view_mtx_  = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    texgen_mtx_ = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    proj_mtx_  = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
    vp_x_scale_ = static_cast<float>(width) * 0.5f;
    vp_y_scale_ = -static_cast<float>(height) * 0.5f;
    vp_x_pos_ = 2048.0f;
    vp_y_pos_ = 2048.0f;
    offset_x_ = 2048.0f - static_cast<float>(width) * 0.5f;
    offset_y_ = 2048.0f - static_cast<float>(height) * 0.5f;
    // Register values that make a list without setup commands draw plainly.
    regs_[0x2C] = 0x3F8000u;                 // first morph weight = 1.0
    regs_[0x48] = regs_[0x49] = 0x3F8000u;   // texture scale = 1.0
    regs_[0x55] = regs_[0x56] = 0xFFFFFFu;   // ambient/diffuse material
    regs_[0x58] = 0xFFu;                     // ambient material alpha
    regs_[0xC9] = 0x100u;                    // modulate, texture alpha used
    regs_[0xD2] = 3u;                        // 8888 target
    regs_[0xD7] = 0xFFFFu;                   // max depth
    regs_[0xDE] = 5u;                        // depth <=
    regs_[0xDF] = 0x32u;                     // src alpha, 1 - src alpha
}

void SoftwareGeBackend::set_memory_reader(std::function<uint32_t(uint32_t)> read_u32) {
    read_u32_ = std::move(read_u32);
    host_ = nullptr;
    texture_dirty_ = true;
}

void SoftwareGeBackend::set_host_memory(std::function<uint8_t*(uint32_t, size_t)> host) {
    host_ = std::move(host);
    texture_dirty_ = true;
}

namespace {
/// VRAM and its mirrors take 8 MB and then start again.
uint32_t wrap_vram(uint32_t addr) {
    return (addr & 0x0F000000u) == 0x04000000u ? 0x04000000u | (addr & 0x007FFFFFu) : addr;
}
} // namespace

/// Writes in units of 32 bytes, because two of the VRAM mirrors are only contiguous that far.
bool SoftwareGeBackend::store_bytes(uint32_t addr, const uint8_t* src, size_t size) {
    for (size_t done = 0; done < size;) {
        const uint32_t at = addr + static_cast<uint32_t>(done);
        const size_t part = std::min<size_t>(32u - (at & 31u), size - done);
        uint8_t* p = host_(wrap_vram(at), part);
        if (!p) return false;
        std::memcpy(p, src + done, part);
        done += part;
    }
    return true;
}

bool SoftwareGeBackend::fetch(uint32_t addr, void* dst, size_t size) const {
    if (host_) {
        if (const uint8_t* p = host_(addr, size)) {
            std::memcpy(dst, p, size);
            return true;
        }
        auto* out = static_cast<uint8_t*>(dst);
        for (size_t done = 0; done < size;) {
            const uint32_t at = addr + static_cast<uint32_t>(done);
            const size_t part = std::min<size_t>(32u - (at & 31u), size - done);
            const uint8_t* p = host_(wrap_vram(at), part);
            if (!p) return false;
            std::memcpy(out + done, p, part);
            done += part;
        }
        return true;
    }
    if (!read_u32_) return false;
    auto* out = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < size;) {
        const uint32_t at = addr + static_cast<uint32_t>(i);
        const uint32_t word = read_u32_(at & ~3u);
        for (uint32_t b = at & 3u; b < 4u && i < size; ++b, ++i) {
            out[i] = static_cast<uint8_t>(word >> (b * 8u));
        }
    }
    return true;
}

float SoftwareGeBackend::reg_float(uint32_t index) const { return ge_f24_to_f32(regs_[index]); }

void SoftwareGeBackend::on_command(const GeCommand& cmd) {
    regs_[cmd.opcode] = cmd.data;
    const auto matrix = [&](auto& m, uint32_t& index, bool transform = true) {
        if (index < m.size()) m[index++] = ge_f24_to_f32(cmd.data);
        if (transform) has_3d_transform_ = true;
    };
    switch (static_cast<GeCmd>(cmd.opcode)) {
    case GeCmd::VertexType: vertex_type_ = cmd.data; break;
    case GeCmd::AlphaBlendEnable: blend_enabled_ = (cmd.data & 1u) != 0; break;
    case GeCmd::ZTestEnable: z_test_enabled_ = (cmd.data & 1u) != 0; break;
    case GeCmd::BoneMatrixNum: bone_idx_ = cmd.data & 0x7Fu; break;
    case GeCmd::BoneMatrixData: matrix(bone_mtx_, bone_idx_, false); break;
    case GeCmd::WorldMatrixNum: world_idx_ = cmd.data & 0xFu; break;
    case GeCmd::WorldMatrixData: matrix(world_mtx_, world_idx_); break;
    case GeCmd::ViewMatrixNum: view_idx_ = cmd.data & 0xFu; break;
    case GeCmd::ViewMatrixData: matrix(view_mtx_, view_idx_); break;
    case GeCmd::ProjMatrixNum: proj_idx_ = cmd.data & 0xFu; break;
    case GeCmd::ProjMatrixData: matrix(proj_mtx_, proj_idx_); break;
    case GeCmd::TexGenMatrixNum: texgen_idx_ = cmd.data & 0xFu; break;
    case GeCmd::TexGenMatrixData: matrix(texgen_mtx_, texgen_idx_, false); break;
    case GeCmd::ViewportXScale: vp_x_scale_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportYScale: vp_y_scale_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportZScale: vp_z_scale_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportXPos: vp_x_pos_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportYPos: vp_y_pos_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::ViewportZPos: vp_z_pos_ = ge_f24_to_f32(cmd.data); has_3d_transform_ = true; break;
    case GeCmd::OffsetX: offset_x_ = static_cast<float>(cmd.data & 0xFFFFu) / 16.0f; break;
    case GeCmd::OffsetY: offset_y_ = static_cast<float>(cmd.data & 0xFFFFu) / 16.0f; break;
    case GeCmd::FrameBufPtr: target_bound_ = true; break;
    case GeCmd::ZBufPtr: depth_bound_ = true; break;
    case GeCmd::TextureMapEnable:
        texture_enabled_ = (cmd.data & 1u) != 0;
        texture_dirty_ = true;
        break;
    case GeCmd::LoadClut:
        // The GE copies the palette now; the program may reuse its memory later.
        clut_loaded_ = fetch(clut_address(), clut_ram_.data(),
                             std::min<size_t>((cmd.data & 0x3Fu) * 32u, clut_ram_.size()));
        texture_dirty_ = true;
        break;
    case GeCmd::TexAddr0:
    case GeCmd::TexBufWidth0:
    case GeCmd::ClutAddr:
    case GeCmd::ClutAddrUpper:
    case GeCmd::TexSize0:
    case GeCmd::TexMode:
    case GeCmd::TexFormat:
    case GeCmd::ClutFormat:
    case GeCmd::TexFlush:
        texture_dirty_ = true;
        break;
    case GeCmd::Scissor1:
        scissor_x0_ = static_cast<int32_t>(cmd.data & 0x3FFu);
        scissor_y0_ = static_cast<int32_t>((cmd.data >> 10) & 0x3FFu);
        break;
    case GeCmd::Scissor2:
        scissor_x1_ = static_cast<int32_t>(cmd.data & 0x3FFu);
        scissor_y1_ = static_cast<int32_t>((cmd.data >> 10) & 0x3FFu);
        break;
    case GeCmd::TransferStart: transfer_block(); break;
    default:
        if (cmd.opcode == 0xF7u) immediate_vertex(cmd.data);
        if (cmd.opcode >= 0xA0u && cmd.opcode <= 0xC6u) texture_dirty_ = true; // other mip levels and the filter
        break;
    }
}

void SoftwareGeBackend::transfer_block() {
    if (!host_) return;
    const uint32_t bpp = (regs_[0xEA] & 1u) ? 4u : 2u;
    const uint32_t src = (regs_[0xB2] & 0xFFFFF0u) | ((regs_[0xB3] & 0xFF0000u) << 8);
    const uint32_t dst = (regs_[0xB4] & 0xFFFFF0u) | ((regs_[0xB5] & 0xFF0000u) << 8);
    const uint32_t src_stride = regs_[0xB3] & 0x7F8u, dst_stride = regs_[0xB5] & 0x7F8u;
    const uint32_t sx = regs_[0xEB] & 0x3FFu, sy = (regs_[0xEB] >> 10) & 0x3FFu;
    const uint32_t dx = regs_[0xEC] & 0x3FFu, dy = (regs_[0xEC] >> 10) & 0x3FFu;
    const uint32_t w = (regs_[0xEE] & 0x3FFu) + 1u, h = ((regs_[0xEE] >> 10) & 0x3FFu) + 1u;
    const uint32_t row_size = w * bpp;
    // The GE copies 64 bytes at a time, which shows when a row is copied over its own later part.
    constexpr uint32_t kChunk = 64;
    const uint32_t distance = (dst + (dy * dst_stride + dx) * bpp) - (src + (sy * src_stride + sx) * bpp);
    const uint32_t chunk = distance != 0 && distance < row_size ? kChunk : row_size;
    std::vector<uint8_t> bytes(chunk);
    bool valid = true;
    for (uint32_t y = 0; y < h && valid; ++y) {
        const uint32_t from = src + ((sy + y) * src_stride + sx) * bpp;
        const uint32_t to = dst + ((dy + y) * dst_stride + dx) * bpp;
        for (uint32_t at = 0; at < row_size && valid; at += chunk) {
            const size_t size = std::min(chunk, row_size - at);
            valid = fetch(from + at, bytes.data(), size) && store_bytes(to + at, bytes.data(), size);
        }
    }
    texture_dirty_ = true;
}

uint32_t SoftwareGeBackend::decode_color(uint32_t col_fmt, uint32_t raw) const {
    switch (col_fmt) {
    case 4: return decode_rgb565(static_cast<uint16_t>(raw));   // GU_COLOR_5650
    case 5: return decode_rgba5551(static_cast<uint16_t>(raw)); // GU_COLOR_5551
    case 6: return decode_rgba4444(static_cast<uint16_t>(raw)); // GU_COLOR_4444
    case 7: return raw;                                         // GU_COLOR_8888
    default: return 0xFFFFFFFFu;
    }
}

uint32_t SoftwareGeBackend::clut_address() const {
    return (regs_[0xB0] & 0x00FFFFF0u) | ((regs_[0xB1] << 8) & 0x0F000000u);
}

/// Decodes the texture and, when the filter uses them, its smaller copies.
bool SoftwareGeBackend::decode_texture() {
    texture_dirty_ = false;
    texture_valid_ = false;
    mips_[0] = MipLevel{};
    mip_count_ = 0;
    if (!texture_enabled_ || (!read_u32_ && !host_)) return false;
    const bool uses_mips = (regs_[0xC6] & 4u) != 0u;
    const uint32_t count = uses_mips ? ((regs_[0xC2] >> 16) & 7u) + 1u : 1u;
    while (mip_count_ < count && decode_mip(mip_count_, mips_[mip_count_])) ++mip_count_;
    texture_valid_ = mip_count_ != 0u;
    return texture_valid_;
}

bool SoftwareGeBackend::decode_mip(uint32_t level, MipLevel& mip) const {
    // Coordinates may use sizes up to 32768, but only 512 texels are read in each direction.
    const uint32_t w = 1u << std::min(regs_[0xB8u + level] & 0xFu, 9u);
    const uint32_t h = 1u << std::min((regs_[0xB8u + level] >> 8) & 0xFu, 9u);
    const uint32_t fmt = regs_[0xC3] & 0xFu;
    const uint32_t addr = (regs_[0xA0u + level] & 0x00FFFFF0u) | ((regs_[0xA8u + level] << 8) & 0x0F000000u);
    if (addr == 0 || fmt > 10u) return false;
    uint32_t buf_width = regs_[0xA8u + level] & 0x7FFu;
    if (buf_width == 0u) buf_width = w;

    constexpr uint32_t kBits[11] = {16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8};
    const bool dxt = fmt >= 8u;
    const uint32_t rows = dxt ? (h + 3u) / 4u : h;
    const bool swizzled = (regs_[0xC2] & 1u) != 0u && !dxt;
    uint32_t row_bytes = dxt ? ((buf_width + 3u) / 4u) * (fmt == 8u ? 8u : 16u)
                             : (buf_width * kBits[fmt] + 7u) / 8u;
    if (swizzled) row_bytes = std::max(16u, (row_bytes + 15u) & ~15u);
    const uint32_t stored_rows = swizzled ? (rows + 7u) & ~7u : rows;
    // The last rows may run past mapped memory when the size is rounded up.
    std::vector<uint8_t> data(static_cast<size_t>(row_bytes) * stored_rows, 0);
    for (uint32_t y = 0; y < stored_rows; ++y) {
        if (!fetch(addr + y * row_bytes, data.data() + static_cast<size_t>(y) * row_bytes, row_bytes)) {
            if (y == 0) return false;
            break;
        }
    }
    if (swizzled) data = unswizzle_16x8(data.data(), row_bytes, stored_rows);

    const uint32_t clut_format = regs_[0xC5];
    const uint32_t pal_fmt = clut_format & 3u;
    const auto palette_entry = [&](uint32_t index) -> uint32_t {
        const uint32_t slot = transform_clut_index(index, clut_format);
        const uint32_t size = pal_fmt == 3u ? 4u : 2u;
        uint32_t raw = 0;
        if (clut_loaded_) {
            if ((slot + 1u) * size <= clut_ram_.size()) std::memcpy(&raw, clut_ram_.data() + slot * size, size);
        } else {
            fetch(clut_address() + slot * size, &raw, size);
        }
        return decode_color(pal_fmt + 4u, raw);
    };
    std::vector<uint32_t> palette;
    if (fmt == 4u || fmt == 5u) {
        palette.resize(fmt == 4u ? 16u : 256u);
        for (uint32_t i = 0; i < palette.size(); ++i) palette[i] = palette_entry(i);
    }

    std::vector<uint32_t> rgba(static_cast<size_t>(w) * h, 0);
    if (dxt) {
        const uint32_t block = fmt == 8u ? 8u : 16u;
        for (uint32_t by = 0; by < rows; ++by) {
            for (uint32_t bx = 0; bx < (w + 3u) / 4u && (bx + 1u) * block <= row_bytes; ++bx) {
                uint32_t texels[16];
                decode_dxt_block(data.data() + static_cast<size_t>(by) * row_bytes + bx * block, fmt, texels);
                for (uint32_t i = 0; i < 16u; ++i) {
                    const uint32_t x = bx * 4u + (i & 3u), y = by * 4u + (i >> 2);
                    if (x < w && y < h) rgba[static_cast<size_t>(y) * w + x] = texels[i];
                }
            }
        }
    } else {
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* row = data.data() + static_cast<size_t>(y) * row_bytes;
            uint32_t* out = rgba.data() + static_cast<size_t>(y) * w;
            const uint32_t texels = std::min(w, row_bytes * 8u / kBits[fmt]);
            for (uint32_t x = 0; x < texels; ++x) {
                uint32_t raw = 0;
                switch (fmt) {
                case 3: std::memcpy(&out[x], row + x * 4u, 4); break;
                case 4: out[x] = palette[(row[x / 2u] >> ((x & 1u) * 4u)) & 0xFu]; break;
                case 5: out[x] = palette[row[x]]; break;
                case 6: std::memcpy(&raw, row + x * 2u, 2); out[x] = palette_entry(raw); break;
                case 7: std::memcpy(&raw, row + x * 4u, 4); out[x] = palette_entry(raw); break;
                default: std::memcpy(&raw, row + x * 2u, 2); out[x] = decode_color(fmt + 4u, raw); break;
                }
            }
        }
    }
    mip.rgba = std::move(rgba);
    mip.width = w;
    mip.height = h;
    return true;
}

bool SoftwareGeBackend::sample_texture(float u, float v, uint32_t& rgba) const {
    if (!texture_valid_) return false;
    rgba = sample_mip(mips_[0], u, v, false);
    return true;
}

uint32_t SoftwareGeBackend::sample_mip(const MipLevel& mip, float u, float v, bool linear) const {
    const auto wrap = [](int32_t i, uint32_t size, bool clamp) -> uint32_t {
        if (clamp) return static_cast<uint32_t>(std::clamp(i, 0, static_cast<int32_t>(size) - 1));
        return static_cast<uint32_t>(i) & (size - 1u); // sizes are powers of two
    };
    const bool clamp_u = (regs_[0xC7] & 1u) != 0u, clamp_v = (regs_[0xC7] & 0x100u) != 0u;
    const auto to_texel = [](float t, uint32_t size) {
        if (!std::isfinite(t)) t = 0.0f;
        return std::clamp(t * static_cast<float>(size), -1.0e6f, 1.0e6f);
    };
    const auto level = static_cast<uint32_t>(&mip - mips_.data());
    float tu = to_texel(u, 1u << (regs_[0xB8u + level] & 0xFu));
    float tv = to_texel(v, 1u << ((regs_[0xB8u + level] >> 8) & 0xFu));
    const auto texel = [&](int32_t x, int32_t y) {
        return mip.rgba[static_cast<size_t>(wrap(y, mip.height, clamp_v)) * mip.width + wrap(x, mip.width, clamp_u)];
    };
    if (!linear) {
        return texel(static_cast<int32_t>(std::floor(tu)), static_cast<int32_t>(std::floor(tv)));
    }
    tu -= 0.5f;
    tv -= 0.5f;
    const int32_t x = static_cast<int32_t>(std::floor(tu)), y = static_cast<int32_t>(std::floor(tv));
    const auto fx = static_cast<uint32_t>((tu - std::floor(tu)) * 16.0f);
    const auto fy = static_cast<uint32_t>((tv - std::floor(tv)) * 16.0f);
    const uint32_t a = texel(x, y), b = texel(x + 1, y), c = texel(x, y + 1), d = texel(x + 1, y + 1);
    uint32_t rgba = 0;
    for (uint32_t sh = 0; sh < 32u; sh += 8u) {
        const uint32_t top = channel(a, sh) * (16u - fx) + channel(b, sh) * fx;
        const uint32_t bottom = channel(c, sh) * (16u - fx) + channel(d, sh) * fx;
        rgba |= ((top * (16u - fy) + bottom * fy) / 256u) << sh;
    }
    return rgba;
}

/// Mip level in sixteenths for a primitive that steps over this many texels per pixel.
int32_t SoftwareGeBackend::mip_level(float texels_per_pixel) const {
    const int32_t bias = static_cast<int8_t>((regs_[0xC8] >> 16) & 0xFFu);
    float level = 0.0f;
    switch (regs_[0xC8] & 3u) {
    case 0: level = ge_log2(std::clamp(texels_per_pixel, 1.0e-6f, 1.0e6f)); break;
    case 2: level = 1.0f + ge_log2(std::clamp(std::fabs(reg_float(0xD0)), 1.0e-6f, 1.0e6f)); break;
    default: break; // only the bias
    }
    return static_cast<int32_t>(std::floor(level * 16.0f)) + bias;
}

uint32_t SoftwareGeBackend::texture_color(float u, float v, int32_t level) const {
    if (level <= 0) return sample_mip(mips_[0], u, v, (regs_[0xC6] & 0x100u) != 0u);
    const uint32_t filter = regs_[0xC6] & 7u;
    const bool linear = (filter & 1u) != 0u;
    if ((filter & 4u) == 0u) return sample_mip(mips_[0], u, v, linear);
    const auto at = static_cast<uint32_t>(level);
    const auto mip = [&](uint32_t index) -> const MipLevel& { return mips_[std::min(index, mip_count_ - 1u)]; };
    if ((filter & 2u) == 0u) return sample_mip(mip((at + 8u) >> 4), u, v, linear);
    const uint32_t part = at & 15u;
    const uint32_t a = sample_mip(mip(at >> 4), u, v, linear);
    if (part == 0u || (at >> 4) + 1u >= mip_count_) return a;
    const uint32_t b = sample_mip(mip((at >> 4) + 1u), u, v, linear);
    uint32_t rgba = 0;
    for (uint32_t sh = 0; sh < 32u; sh += 8u) {
        rgba |= ((channel(a, sh) * (16u - part) + channel(b, sh) * part) / 16u) << sh;
    }
    return rgba;
}

bool SoftwareGeBackend::read_vertex(uint32_t addr, GeVertex& out) {
    const VertexLayout l = vertex_layout(vertex_type_);
    if (l.pos_fmt == 0u) return false;
    std::array<uint8_t, 512> raw{};
    if (l.stride > raw.size() || !fetch(addr, raw.data(), l.stride)) return false;
    const bool through = (vertex_type_ & (1u << 23)) != 0u;

    out = GeVertex{};
    out.has_color = l.color_fmt >= 4u;
    Vec3 pos{}, normal{};
    std::array<float, 4> color{};
    for (uint32_t m = 0; m < l.morph_count; ++m) {
        const uint8_t* p = raw.data() + m * l.morph_stride;
        const float k = l.morph_count == 1u ? 1.0f : reg_float(0x2Cu + m);
        out.u += k * read_component(p + l.tex_off, l.tex_fmt, 0, through, false);
        out.v += k * read_component(p + l.tex_off, l.tex_fmt, 1, through, false);
        if (out.has_color) {
            uint32_t word = 0;
            std::memcpy(&word, p + l.color_off, l.color_fmt == 7u ? 4 : 2);
            const uint32_t c = decode_color(l.color_fmt, word);
            for (uint32_t i = 0; i < 4u; ++i) color[i] += k * static_cast<float>(channel(c, i * 8u));
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            normal[i] += k * read_component(p + l.normal_off, l.normal_fmt, i, false);
            // Screen-space depth is an unsigned 16-bit value.
            pos[i] += k * read_component(p + l.pos_off, l.pos_fmt, i, through, !(through && i == 2u));
        }
    }
    if (out.has_color) {
        out.color = pack_rgba(clamp_u8(color[0]), clamp_u8(color[1]), clamp_u8(color[2]), clamp_u8(color[3]));
    }
    if (l.tex_fmt != 0u) last_uv_ = {out.u, out.v};
    else std::tie(out.u, out.v) = std::tie(last_uv_[0], last_uv_[1]);
    if (l.normal_fmt != 0u) last_normal_ = normal;
    else normal = last_normal_;
    if (l.weight_count != 0u && !through) {
        Vec3 skinned{}, skinned_normal{};
        for (uint32_t b = 0; b < l.weight_count; ++b) {
            const float weight = read_component(raw.data() + l.weight_off, l.weight_fmt, b, false, false);
            const Vec3 bp = transform_point(bone_mtx_.data() + b * 12u, pos);
            const Vec3 bn = rotate(bone_mtx_.data() + b * 12u, normal);
            for (uint32_t i = 0; i < 3u; ++i) {
                skinned[i] += weight * bp[i];
                skinned_normal[i] += weight * bn[i];
            }
        }
        pos = skinned;
        normal = skinned_normal;
    }
    out.x = pos[0];
    out.y = pos[1];
    out.z = pos[2];
    out.nx = normal[0];
    out.ny = normal[1];
    out.nz = normal[2];
    if (through) { // screen-space coordinates are in texels
        out.u /= static_cast<float>(1u << (regs_[0xB8] & 0xFu));
        out.v /= static_cast<float>(1u << ((regs_[0xB8] >> 8) & 0xFu));
    }
    return true;
}

void SoftwareGeBackend::light_vertex(const GeVertex& in, const Vec3& world, const Vec3& normal,
                                     ClipVertex& out) const {
    const auto material = [&](uint32_t reg, uint32_t update_bit) {
        return (in.has_color && (regs_[0x53] & update_bit)) ? in.color : regs_[reg];
    };
    const uint32_t ambient = material(0x55, 1u), diffuse = material(0x56, 2u), specular = material(0x57, 4u);
    const uint32_t alpha_material = (in.has_color && (regs_[0x53] & 1u)) ? channel(in.color, 24) : regs_[0x58] & 0xFFu;
    // One light's part of a channel. The strength counts in steps of 1/256.
    const auto lit = [](uint32_t light, uint32_t surface, uint32_t shift, float strength) {
        const float product = static_cast<float>(mul_channel(channel(light, shift), channel(surface, shift)));
        return static_cast<uint32_t>(std::clamp(product * strength * (256.0f / 255.0f) + 0.001f, 0.0f, 255.0f));
    };
    std::array<uint32_t, 3> primary{}, secondary{};
    for (uint32_t i = 0; i < 3u; ++i) {
        primary[i] = channel(regs_[0x54], i * 8u) + mul_channel(channel(regs_[0x5C], i * 8u), channel(ambient, i * 8u));
    }

    for (uint32_t light = 0; light < 4u; ++light) {
        if (!(regs_[0x18u + light] & 1u)) continue;
        const uint32_t mode = regs_[0x5Fu + light];
        const uint32_t component = mode & 3u, type = (mode >> 8) & 3u;
        Vec3 to_light{reg_float(0x63u + light * 3u), reg_float(0x64u + light * 3u), reg_float(0x65u + light * 3u)};
        float scale = 1.0f;
        if (type != 0u) {
            for (uint32_t i = 0; i < 3u; ++i) to_light[i] -= world[i];
            const float d2 = dot3(to_light, to_light);
            const float falloff = reg_float(0x7Bu + light * 3u) +
                                  reg_float(0x7Cu + light * 3u) * ge_float(std::sqrt(d2)) +
                                  reg_float(0x7Du + light * 3u) * d2;
            scale = falloff == 0.0f ? 1.0f : std::clamp(1.0f / falloff, 0.0f, 1.0f);
        }
        to_light = normalized(to_light);
        if (type == 2u) {
            // Infinite directions behave like very long ones.
            const auto axis = [&](uint32_t reg) { return std::clamp(nan_to_infinity(reg_float(reg)), -1.0e15f, 1.0e15f); };
            const Vec3 dir = normalized({axis(0x6Fu + light * 3u), axis(0x70u + light * 3u), axis(0x71u + light * 3u)});
            const float angle = dot3(dir, to_light);
            const float cutoff = nan_to_infinity(reg_float(0x8Bu + light));
            scale *= angle >= cutoff ? ge_pow(angle, nan_to_infinity(reg_float(0x87u + light))) : 0.0f;
        }
        const uint32_t la = regs_[0x8Fu + light * 3u], ld = regs_[0x90u + light * 3u], ls = regs_[0x91u + light * 3u];
        const float toward = dot3(to_light, normal);
        float facing = std::max(0.0f, toward);
        if (component == 2u) facing = ge_pow(facing, reg_float(0x5B));
        float shine = 0.0f;
        if (component == 1u && toward >= 0.0f) {
            const Vec3 half = normalized({to_light[0] + view_mtx_[2], to_light[1] + view_mtx_[5],
                                          to_light[2] + view_mtx_[8]});
            shine = ge_pow(dot3(half, normal), reg_float(0x5B));
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            primary[i] += lit(la, ambient, i * 8u, scale) + lit(ld, diffuse, i * 8u, scale * facing);
            secondary[i] += lit(ls, specular, i * 8u, scale * shine);
        }
    }
    const bool separate = (regs_[0x5E] & 1u) != 0u;
    for (uint32_t i = 0; i < 3u; ++i) {
        const uint32_t c = separate ? primary[i] : primary[i] + secondary[i];
        out.color[i] = static_cast<float>(std::min(c, 255u));
        out.specular[i] = separate ? static_cast<float>(std::min(secondary[i], 255u)) : 0.0f;
    }
    out.color[3] = static_cast<float>(mul_channel(regs_[0x5D] & 0xFFu, alpha_material));
}

SoftwareGeBackend::ClipVertex SoftwareGeBackend::to_clip(const GeVertex& in) const {
    ClipVertex out;
    const Vec3 model{in.x, in.y, in.z};
    const Vec3 world = transform_point(world_mtx_.data(), model);
    const Vec3 eye = transform_point(view_mtx_.data(), world);
    const auto& p = proj_mtx_;
    out.x = p[0] * eye[0] + p[4] * eye[1] + p[8] * eye[2] + p[12];
    out.y = p[1] * eye[0] + p[5] * eye[1] + p[9] * eye[2] + p[13];
    out.z = ge_add(ge_float(p[2] * eye[0] + p[6] * eye[1] + p[10] * eye[2]), p[14]);
    out.w = ge_add(ge_float(p[3] * eye[0] + p[7] * eye[1] + p[11] * eye[2]), p[15]);
    out.fog = (eye[2] + reg_float(0xCD)) * reg_float(0xCE);

    Vec3 normal{in.nx, in.ny, in.nz};
    if (regs_[0x51] & 1u) normal = {-normal[0], -normal[1], -normal[2]};
    const Vec3 world_normal = normalized(rotate(world_mtx_.data(), normal));
    const uint32_t map_mode = regs_[0xC0] & 3u;
    if (map_mode == 1u) { // texture matrix
        Vec3 source = model;
        switch ((regs_[0xC0] >> 8) & 3u) {
        case 1: source = {in.u, in.v, 0.0f}; break;
        case 2: source = normalized(normal); break;
        case 3: source = normal; break;
        default: break;
        }
        const Vec3 uvq = transform_point(texgen_mtx_.data(), source);
        out.u = uvq[0];
        out.v = uvq[1];
        out.q = uvq[2];
    } else if (map_mode == 2u) { // environment map: two lights act as the S and T axes
        const auto axis = [&](uint32_t light) {
            Vec3 dir = normalized({reg_float(0x63u + light * 3u), reg_float(0x64u + light * 3u),
                                   reg_float(0x65u + light * 3u)});
            if ((regs_[0x5Fu + light] & 3u) == 1u) { // lights with highlights use the half vector
                dir = normalized({dir[0] + view_mtx_[2], dir[1] + view_mtx_[5], dir[2] + view_mtx_[8]});
            }
            return (1.0f + dot3(dir, world_normal)) * 0.5f;
        };
        out.u = axis(regs_[0xC1] & 3u);
        out.v = axis((regs_[0xC1] >> 8) & 3u);
    } else {
        out.u = in.u * reg_float(0x48) + reg_float(0x4A);
        out.v = in.v * reg_float(0x49) + reg_float(0x4B);
    }

    if (regs_[0x17] & 1u) {
        light_vertex(in, world, world_normal, out);
    } else {
        const uint32_t c = in.has_color ? in.color : (regs_[0x55] | (regs_[0x58] << 24));
        for (uint32_t i = 0; i < 4u; ++i) out.color[i] = static_cast<float>(channel(c, i * 8u));
    }
    return out;
}

SoftwareGeBackend::ScreenVertex SoftwareGeBackend::to_screen(const ClipVertex& c) const {
    ScreenVertex s;
    const float inv_w = 1.0f / c.w;
    const float ge_inv_w = ge_reciprocal(c.w);
    const auto place = [&](float v, float scale, float center) {
        return ge_add(ge_float(ge_float(ge_float(v) * ge_inv_w) * scale), center);
    };
    s.x = place(c.x, vp_x_scale_, vp_x_pos_) - offset_x_;
    s.y = place(c.y, vp_y_scale_, vp_y_pos_) - offset_y_;
    s.z = std::floor(place(c.z, vp_z_scale_, vp_z_pos_));
    s.u = c.u * inv_w;
    s.v = c.v * inv_w;
    s.q = c.q * inv_w;
    s.color = c.color;
    s.specular = c.specular;
    s.fog = c.fog;
    return s;
}

SoftwareGeBackend::ScreenVertex SoftwareGeBackend::from_through(const GeVertex& in) const {
    ScreenVertex s;
    s.x = in.x;
    s.y = in.y;
    s.z = in.z;
    s.u = in.u * in.inv_w;
    s.v = in.v * in.inv_w;
    s.q = in.inv_w;
    const uint32_t c = in.has_color ? in.color : (regs_[0x55] | (regs_[0x58] << 24));
    for (uint32_t i = 0; i < 4u; ++i) s.color[i] = static_cast<float>(channel(c, i * 8u));
    return s;
}

bool SoftwareGeBackend::read_vertices(uint32_t count, uint32_t vaddr, uint32_t iaddr, std::vector<GeVertex>& out) {
    const uint32_t index_fmt = (vertex_type_ >> 11) & 3u;
    const uint32_t stride = ge_vertex_size(vertex_type_);
    if ((!read_u32_ && !host_) || count == 0 || vaddr == 0 || stride == 0) return false;
    std::vector<uint8_t> indices;
    if (index_fmt != 0u && iaddr != 0u) {
        indices.resize(static_cast<size_t>(count) << (index_fmt - 1u));
        if (!fetch(iaddr, indices.data(), indices.size())) return false;
    }
    out.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t index = i;
        if (!indices.empty()) {
            index = 0;
            std::memcpy(&index, indices.data() + (static_cast<size_t>(i) << (index_fmt - 1u)), size_t{1} << (index_fmt - 1u));
        }
        if (!read_vertex(vaddr + (index & 0xFFFFu) * stride, out[i])) return false;
    }
    return true;
}

void SoftwareGeBackend::on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr, uint32_t iaddr) {
    ++prims_received_;
    std::vector<GeVertex> verts;
    if (read_vertices(vertex_count, vaddr, iaddr, verts)) draw_vertices(prim_type, verts);
}

namespace {

/// Weights of the four control points around one step along a curve.
struct CurveStep {
    uint32_t first = 0; // control point
    std::array<float, 4> weight{};
    std::array<float, 4> slope{};
    float at = 0.0f; // position, counted in patches
};

std::vector<CurveStep> bezier_steps(uint32_t points, uint32_t division) {
    const uint32_t patches = (points - 1u) / 3u;
    std::vector<CurveStep> steps;
    for (uint32_t i = 0; i <= patches * division; ++i) {
        const uint32_t patch = std::min(i / division, patches - 1u);
        const float t = static_cast<float>(i - patch * division) / static_cast<float>(division), n = 1.0f - t;
        steps.push_back({patch * 3u,
                         {n * n * n, 3.0f * t * n * n, 3.0f * t * t * n, t * t * t},
                         {-n * n, n * n - 2.0f * t * n, 2.0f * t * n - t * t, t * t},
                         static_cast<float>(patch) + t});
    }
    return steps;
}

/// Cubic B-spline. Bits 0 and 1 of `type` make the curve reach its first and last control point.
std::vector<CurveStep> spline_steps(uint32_t points, uint32_t division, uint32_t type) {
    const uint32_t patches = points - 3u;
    std::vector<float> knots(points + 4u);
    for (uint32_t i = 0; i < knots.size(); ++i) {
        float knot = static_cast<float>(i) - 3.0f;
        if (type & 1u) knot = std::max(knot, 0.0f);
        if (type & 2u) knot = std::min(knot, static_cast<float>(patches));
        knots[i] = knot;
    }
    std::vector<CurveStep> steps;
    for (uint32_t i = 0; i <= patches * division; ++i) {
        const uint32_t patch = std::min(i / division, patches - 1u);
        const float t = static_cast<float>(patch) + static_cast<float>(i - patch * division) / static_cast<float>(division);
        const uint32_t span = patch + 3u;
        CurveStep step{patch, {1.0f}, {}, t};
        for (uint32_t degree = 1; degree <= 3u; ++degree) {
            std::array<float, 4> next{};
            for (uint32_t k = 0; k < degree; ++k) {
                const float low = knots[span + 1u + k - degree], high = knots[span + 1u + k];
                const float part = step.weight[k] / (high - low);
                next[k] += part * (high - t);
                next[k + 1u] += part * (t - low);
                if (degree == 3u) {
                    step.slope[k] -= part;
                    step.slope[k + 1u] += part;
                }
            }
            step.weight = next;
        }
        steps.push_back(step);
    }
    return steps;
}

} // namespace

void SoftwareGeBackend::on_curve(bool spline, uint32_t data, uint32_t vaddr, uint32_t iaddr) {
    ++prims_received_;
    const uint32_t columns = data & 0xFFu, rows = (data >> 8) & 0xFFu;
    std::vector<GeVertex> points;
    if (columns < 4u || rows < 4u || !read_vertices(columns * rows, vaddr, iaddr, points)) return;
    const uint32_t across = std::max(1u, regs_[0x36] & 0x7Fu), down = std::max(1u, (regs_[0x36] >> 8) & 0x7Fu);
    const auto u_steps = spline ? spline_steps(columns, across, (data >> 16) & 3u) : bezier_steps(columns, across);
    const auto v_steps = spline ? spline_steps(rows, down, (data >> 18) & 3u) : bezier_steps(rows, down);
    const bool has_uv = (vertex_type_ & 3u) != 0u;
    const float facing = (regs_[0x38] & 1u) != 0u ? -1.0f : 1.0f;

    const auto width = static_cast<uint32_t>(u_steps.size()), height = static_cast<uint32_t>(v_steps.size());
    std::vector<GeVertex> grid;
    grid.reserve(static_cast<size_t>(width) * height);
    for (const CurveStep& sv : v_steps) {
        for (const CurveStep& su : u_steps) {
            GeVertex out;
            out.u = out.v = 0.0f;
            out.has_color = points[0].has_color;
            Vec3 along_u{}, along_v{};
            std::array<float, 4> color{};
            for (uint32_t j = 0; j < 4u; ++j) {
                for (uint32_t i = 0; i < 4u; ++i) {
                    const GeVertex& p = points[static_cast<size_t>(sv.first + j) * columns + su.first + i];
                    const Vec3 at{p.x, p.y, p.z};
                    const float k = su.weight[i] * sv.weight[j];
                    out.x += k * p.x;
                    out.y += k * p.y;
                    out.z += k * p.z;
                    out.u += k * p.u;
                    out.v += k * p.v;
                    for (uint32_t c = 0; c < 4u; ++c) color[c] += k * static_cast<float>(channel(p.color, c * 8u));
                    for (uint32_t c = 0; c < 3u; ++c) {
                        along_u[c] += su.slope[i] * sv.weight[j] * at[c];
                        along_v[c] += su.weight[i] * sv.slope[j] * at[c];
                    }
                }
            }
            out.color = pack_rgba(clamp_u8(color[0]), clamp_u8(color[1]), clamp_u8(color[2]), clamp_u8(color[3]));
            if (!has_uv) {
                out.u = su.at;
                out.v = sv.at;
            }
            const Vec3 normal = normalized({along_u[1] * along_v[2] - along_u[2] * along_v[1],
                                            along_u[2] * along_v[0] - along_u[0] * along_v[2],
                                            along_u[0] * along_v[1] - along_u[1] * along_v[0]});
            out.nx = normal[0] * facing;
            out.ny = normal[1] * facing;
            out.nz = normal[2] * facing;
            grid.push_back(out);
        }
    }

    const auto draw_line = [&](uint32_t start, uint32_t count, uint32_t step) {
        std::vector<GeVertex> line;
        for (uint32_t i = 0; i < count; ++i) line.push_back(grid[start + i * step]);
        draw_vertices(2u, line);
    };
    switch (regs_[0x37] & 3u) {
    case 1:
        for (uint32_t y = 0; y < height; ++y) draw_line(y * width, width, 1u);
        for (uint32_t x = 0; x < width; ++x) draw_line(x, height, width);
        break;
    case 2: draw_vertices(0u, grid); break;
    default:
        for (uint32_t y = 0; y + 1u < height; ++y) {
            std::vector<GeVertex> strip;
            for (uint32_t x = 0; x < width; ++x) {
                strip.push_back(grid[static_cast<size_t>(y + 1u) * width + x]);
                strip.push_back(grid[static_cast<size_t>(y) * width + x]);
            }
            draw_vertices(4u, strip);
        }
        break;
    }
}

bool SoftwareGeBackend::on_bounding_box(uint32_t vertex_count, uint32_t vaddr, uint32_t iaddr) {
    // The GE works in blocks of 256 vertices after a first, shorter one. Only the last block but
    // one decides, or the only one.
    const uint32_t rest = vertex_count & 0xFFu;
    const uint32_t blocks = (vertex_count + 255u) / 256u;
    if (blocks == 0u) return false;
    const uint32_t first = rest != 0u ? rest : 256u;
    const uint32_t skipped = blocks <= 2u ? 0u : first + (blocks - 3u) * 256u;
    const uint32_t count = blocks <= 2u ? first : 256u;
    if (const uint32_t index_fmt = (vertex_type_ >> 11) & 3u; index_fmt != 0u && iaddr != 0u) {
        iaddr += skipped << (index_fmt - 1u);
    } else {
        vaddr += skipped * ge_vertex_size(vertex_type_);
    }
    const auto uv = last_uv_;
    const auto normal = last_normal_;
    std::vector<GeVertex> verts;
    const bool readable = read_vertices(count, vaddr, iaddr, verts);
    last_uv_ = uv;
    last_normal_ = normal;
    if (!readable || (vertex_type_ & (1u << 23)) != 0u) return true;

    // Edges of the drawing area in the GE's 4096 x 4096 space. Beyond that space nothing is outside.
    const auto coordinate = [this](uint32_t reg, uint32_t shift) { return static_cast<float>((regs_[reg] >> shift) & 0x3FFu); };
    const float left = offset_x_ + std::max(coordinate(0xD4, 0), coordinate(0x15, 0)) - 1.0f;
    const float top = offset_y_ + std::max(coordinate(0xD4, 10), coordinate(0x15, 10)) - 1.0f;
    const float right = offset_x_ + std::min(coordinate(0xD5, 0), coordinate(0x16, 0)) + 1.0f;
    const float bottom = offset_y_ + std::min(coordinate(0xD5, 10), coordinate(0x16, 10)) + 1.0f;
    const bool depth = (regs_[0x1C] & 1u) != 0u;
    uint32_t outside = 0x3Fu;
    for (const GeVertex& in : verts) {
        const ClipVertex v = to_clip(in);
        const float x = v.x * vp_x_scale_ + v.w * vp_x_pos_, y = v.y * vp_y_scale_ + v.w * vp_y_pos_;
        uint32_t sides = 0;
        if (left >= 0.0f && x < left * v.w) sides |= 1u;
        if (right < 4096.0f && x > right * v.w) sides |= 2u;
        if (top >= 0.0f && y < top * v.w) sides |= 4u;
        if (bottom < 4096.0f && y > bottom * v.w) sides |= 8u;
        if (depth && v.z < -v.w) sides |= 16u;
        if (depth && v.z > v.w) sides |= 32u;
        outside &= sides;
    }
    return outside == 0u;
}

void SoftwareGeBackend::draw_vertices(uint32_t prim_type, const std::vector<GeVertex>& verts) {
    if (texture_dirty_) decode_texture();
    bind_target();
    through_ = (vertex_type_ & (1u << 23)) != 0u || !has_3d_transform_;
    std::vector<ClipVertex> clip;
    if (!through_) {
        clip.reserve(verts.size());
        for (const auto& v : verts) clip.push_back(to_clip(v));
    }
    constexpr float kMinW = 1.0e-5f;
    const bool depth_clamp = (regs_[0x1C] & 1u) != 0u;
    // The GE drops primitives that lie on one side of the view volume altogether.
    const auto beyond_one_side = [&](std::initializer_list<size_t> corners) {
        uint32_t sides = 0x3Fu;
        for (const size_t i : corners) {
            const ClipVertex& v = clip[i];
            sides &= (v.x > v.w ? 1u : 0u) | (v.x < -v.w ? 2u : 0u) | (v.y > v.w ? 4u : 0u) | (v.y < -v.w ? 8u : 0u) |
                     (v.z > v.w ? 16u : 0u) | (v.z < -v.w ? 32u : 0u);
        }
        return sides != 0u && target_bound_;
    };
    const auto visible = [&](std::initializer_list<size_t> corners) {
        if (through_) return true;
        if (beyond_one_side(corners)) return false;
        for (const size_t i : corners) {
            if (!(clip[i].w > kMinW) || !in_drawing_space(to_screen(clip[i]))) return false;
        }
        return true;
    };
    const auto screen = [&](size_t i) { return through_ ? from_through(verts[i]) : to_screen(clip[i]); };
    // `flip` marks triangles whose strip order reverses their winding.
    const auto triangle = [&](size_t a, size_t b, size_t c, bool flip) {
        if (flip) std::swap(a, b);
        const bool flat = (regs_[0x50] & 1u) == 0u && shade_mode_set();
        const size_t last = flip && c < a ? a : c;
        if (through_) {
            ScreenVertex s[3] = {screen(a), screen(b), screen(c)};
            if (flat) s[0].color = s[1].color = s[2].color = screen(last).color;
            fill_triangle(s[0], s[1], s[2], true);
            return;
        }
        if (beyond_one_side({a, b, c})) return;
        // Without depth clamping one corner outside of the depth range is enough to lose the triangle.
        if (!depth_clamp && !visible({a, b, c})) return;
        ClipVertex t[3] = {clip[a], clip[b], clip[c]};
        if (flat) t[0].color = t[1].color = t[2].color = clip[last].color;
        clip_triangle(t);
    };

    const size_t n = verts.size();
    switch (prim_type) {
    case 0: // GU_POINTS
        for (size_t i = 0; i < n; ++i) if (visible({i})) {
            const ScreenVertex s = screen(i);
            draw_fragment(static_cast<int32_t>(std::floor(s.x)), static_cast<int32_t>(std::floor(s.y)), s, {mip_level(1.0f)});
        }
        break;
    case 1: // GU_LINES
        for (size_t i = 0; i + 1 < n; i += 2) if (visible({i, i + 1})) fill_line(screen(i), screen(i + 1));
        break;
    case 2: // GU_LINE_STRIP
        for (size_t i = 0; i + 1 < n; ++i) if (visible({i, i + 1})) fill_line(screen(i), screen(i + 1));
        break;
    case 3: // GU_TRIANGLES
        for (size_t i = 0; i + 2 < n; i += 3) triangle(i, i + 1, i + 2, false);
        break;
    case 4: // GU_TRIANGLE_STRIP
        for (size_t i = 0; i + 2 < n; ++i) triangle(i, i + 1, i + 2, (i & 1u) != 0u);
        break;
    case 5: // GU_TRIANGLE_FAN
        for (size_t i = 1; i + 1 < n; ++i) triangle(0, i, i + 1, false);
        break;
    case 6: // GU_SPRITES
        for (size_t i = 0; i + 1 < n; i += 2) if (visible({i, i + 1})) fill_sprite(screen(i), screen(i + 1));
        break;
    default:
        break;
    }
}

void SoftwareGeBackend::clip_triangle(const ClipVertex (&in)[3]) {
    // The near plane is the only one that the GE cuts triangles at, and only while it clamps
    // depth. Everything else is either drawn as a whole or not at all.
    const bool near_plane = (regs_[0x1C] & 1u) != 0u;
    const auto distance = [](const ClipVertex& v) { return v.z + v.w; };
    const auto lerp = [](const ClipVertex& a, const ClipVertex& b, float t) {
        ClipVertex r;
        const auto mix = [t](float p, float q) { return p + (q - p) * t; };
        r.x = mix(a.x, b.x); r.y = mix(a.y, b.y); r.z = mix(a.z, b.z); r.w = mix(a.w, b.w);
        r.u = mix(a.u, b.u); r.v = mix(a.v, b.v); r.q = mix(a.q, b.q); r.fog = mix(a.fog, b.fog);
        for (size_t i = 0; i < 4; ++i) r.color[i] = mix(a.color[i], b.color[i]);
        for (size_t i = 0; i < 3; ++i) r.specular[i] = mix(a.specular[i], b.specular[i]);
        return r;
    };
    std::array<ClipVertex, 6> poly{in[0], in[1], in[2]};
    size_t count = 3;
    if (near_plane) {
        std::array<ClipVertex, 6> next{};
        size_t kept = 0;
        for (size_t i = 0; i < count; ++i) {
            const ClipVertex& a = poly[i];
            const ClipVertex& b = poly[(i + 1) % count];
            const float da = distance(a), db = distance(b);
            if (da >= 0.0f) next[kept++] = a;
            if ((da >= 0.0f) != (db >= 0.0f)) next[kept++] = lerp(a, b, da / (da - db));
        }
        poly = next;
        count = kept;
        if (count < 3) return;
    }
    std::array<ScreenVertex, 6> corners;
    for (size_t i = 0; i < count; ++i) {
        corners[i] = to_screen(poly[i]);
        if (!in_drawing_space(corners[i])) return;
    }
    for (size_t i = 1; i + 1 < count; ++i) fill_triangle(corners[0], corners[i], corners[i + 1], true);
}

/// The GE has no space to draw in beyond 4096 x 4096 pixels. Depth has to fit as well unless it is clamped.
bool SoftwareGeBackend::in_drawing_space(const ScreenVertex& v) const {
    if (!target_bound_) return true;
    const float x = v.x + offset_x_, y = v.y + offset_y_;
    if (!(x >= 0.0f && x <= 4096.0f && y >= 0.0f && y <= 4096.0f)) return false;
    return (regs_[0x1C] & 1u) != 0u || (v.z >= 0.0f && v.z < 65536.0f);
}

/// Adds the vertex described by registers 0xF0 to 0xF9. Its position is already in the drawing space.
void SoftwareGeBackend::immediate_vertex(uint32_t data) {
    const uint32_t type = (data >> 8) & 7u;
    if (type != 7u) { // 7 goes on with the primitive
        immediate_.clear();
        immediate_type_ = type;
    }
    ScreenVertex v;
    v.x = static_cast<float>(regs_[0xF0] & 0xFFFFu) / 16.0f - offset_x_;
    v.y = static_cast<float>(regs_[0xF1] & 0xFFFFu) / 16.0f - offset_y_;
    v.z = static_cast<float>(regs_[0xF2] & 0xFFFFu);
    v.q = reg_float(0xF5) != 0.0f ? reg_float(0xF5) : 1.0f;
    v.u = reg_float(0xF3);
    v.v = reg_float(0xF4);
    v.fog = static_cast<float>(regs_[0xF8] & 0xFFu) / 256.0f;
    for (uint32_t i = 0; i < 3u; ++i) {
        v.color[i] = static_cast<float>(channel(regs_[0xF6], i * 8u));
        v.specular[i] = static_cast<float>(channel(regs_[0xF9], i * 8u));
    }
    v.color[3] = static_cast<float>(data & 0xFFu);
    immediate_.push_back(v);

    if (texture_dirty_) decode_texture();
    bind_target();
    through_ = false;
    const size_t n = immediate_.size();
    const auto last = [&](size_t back) -> const ScreenVertex& { return immediate_[n - 1u - back]; };
    switch (immediate_type_) {
    case 0:
        draw_fragment(static_cast<int32_t>(std::floor(v.x)), static_cast<int32_t>(std::floor(v.y)), v, {mip_level(1.0f)});
        break;
    case 1: if (n % 2u == 0u) fill_line(last(1), last(0)); break;
    case 2: if (n >= 2u) fill_line(last(1), last(0)); break;
    case 3: if (n % 3u == 0u) fill_triangle(last(2), last(1), last(0), true); break;
    case 4:
        if (n >= 3u && n % 2u != 0u) fill_triangle(last(2), last(1), last(0), true);
        else if (n >= 3u) fill_triangle(last(1), last(2), last(0), true);
        break;
    case 5: if (n >= 3u) fill_triangle(immediate_[0], last(1), last(0), true); break;
    default: if (n % 2u == 0u) fill_sprite(last(1), last(0)); break;
    }
}

void SoftwareGeBackend::on_finish() { ++frames_finished_; }

void SoftwareGeBackend::clear(uint32_t rgba, float depth) {
    std::fill(fb_.begin(), fb_.end(), rgba);
    std::fill(z_buf_.begin(), z_buf_.end(), depth);
}

void SoftwareGeBackend::bind_target() {
    target_ = Target{};
    depth_block_ = 0;
    target_.rows = static_cast<int32_t>(height_);
    target_.columns = static_cast<int32_t>(width_);
    if (!renders_to_memory()) return;
    constexpr uint32_t kVram = 0x04000000u, kVramSize = 0x00200000u;
    const auto surface = [&](uint32_t ptr_reg, uint32_t width_reg, uint32_t bpp, uint32_t& stride) -> uint8_t* {
        const uint32_t offset = regs_[ptr_reg] & 0x1FFFF0u;
        const uint32_t pixels = regs_[width_reg] & 0x7FCu;
        stride = pixels * bpp;
        if (stride == 0u) return nullptr;
        // Only whole rows that fit behind the pointer are drawable.
        target_.rows = std::min(target_.rows, static_cast<int32_t>((kVramSize - offset) / stride));
        target_.columns = std::min(target_.columns, static_cast<int32_t>(pixels));
        return host_(kVram + offset, kVramSize - offset);
    };
    target_.rows = target_.columns = 1024;
    target_.format = regs_[0xD2] & 3u;
    target_.color = surface(0x9C, 0x9D, target_.format == 3u ? 4u : 2u, target_.color_stride);
    if (depth_bound_ && (z_test_enabled_ || (regs_[0xD3] & 0x401u) == 0x401u)) {
        target_.depth = surface(0x9E, 0x9F, 2u, target_.depth_stride);
    }
    if (!target_.color) target_.rows = 0;
}

/// Finds a depth value. The GE spreads its depth buffer over VRAM in the order that the mirror at
/// 0x04600000 undoes, so programs that read depth there get plain rows.
uint8_t* SoftwareGeBackend::depth_pixel(int32_t x, int32_t y) {
    const uint32_t addr = 0x04600000u + (regs_[0x9E] & 0x1FFFF0u) + static_cast<uint32_t>(y) * target_.depth_stride +
                          static_cast<uint32_t>(x) * 2u;
    if ((addr & ~31u) != depth_block_) {
        depth_block_ = addr & ~31u;
        depth_block_data_ = host_(depth_block_, 32);
    }
    return depth_block_data_ ? depth_block_data_ + (addr & 31u) : nullptr;
}

/// Runs the per-pixel tests, blending and masking for one source color.
void SoftwareGeBackend::write_pixel(int32_t x, int32_t y, float z, uint32_t src) {
    if (x < std::max(0, scissor_x0_) || y < std::max(0, scissor_y0_) || x > scissor_x1_ || y > scissor_y1_ ||
        x >= target_.columns || y >= target_.rows) {
        return;
    }
    const bool bound = target_.color != nullptr;
    const size_t local = static_cast<size_t>(y) * width_ + static_cast<size_t>(x);
    uint8_t* color = bound ? target_.color + static_cast<size_t>(y) * target_.color_stride +
                                 static_cast<size_t>(x) * (target_.format == 3u ? 4u : 2u)
                           : nullptr;
    uint8_t* depth = target_.depth ? depth_pixel(x, y) : nullptr;
    const auto write_depth = [&] {
        if (depth) {
            const auto v = static_cast<uint16_t>(std::clamp(z, 0.0f, 65535.0f));
            std::memcpy(depth, &v, 2);
        } else if (!bound) {
            z_buf_[local] = z;
        }
    };
    const uint32_t dst = bound ? decode_target_pixel(color, target_.format) : fb_[local];
    const auto store = [&](uint32_t c) {
        if (bound) encode_target_pixel(color, target_.format, c);
        else fb_[local] = c;
        ++pixels_written_;
    };

    const uint32_t write_protect = (regs_[0xE8] & 0xFFFFFFu) | ((regs_[0xE9] & 0xFFu) << 24);
    const auto dithered = [&](uint32_t c) {
        if (!(regs_[0x20] & 1u)) return c;
        const auto entry = static_cast<int32_t>((regs_[0xE2u + (static_cast<uint32_t>(y) & 3u)] >> ((x & 3) * 4)) & 15u);
        const int32_t change = entry - (entry & 8) * 2;
        uint32_t result = c & 0xFF000000u;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            result |= static_cast<uint32_t>(std::clamp(static_cast<int32_t>(channel(c, sh)) + change, 0, 255)) << sh;
        }
        return result;
    };
    if (regs_[0xD3] & 1u) { // clear mode bypasses every test
        const uint32_t keep = write_protect | ((regs_[0xD3] & 0x100u) ? 0u : 0x00FFFFFFu) |
                              ((regs_[0xD3] & 0x200u) ? 0u : 0xFF000000u);
        src = dithered(src);
        store((dst & keep) | (src & ~keep));
        if (regs_[0xD3] & 0x400u) write_depth();
        return;
    }

    if (bound && !through_ && (regs_[0x1C] & 1u)) z = std::clamp(z, 0.0f, 65535.0f);
    if (bound && !through_ && (z < static_cast<float>(regs_[0xD6] & 0xFFFFu) ||
                               z > static_cast<float>(regs_[0xD7] & 0xFFFFu) + 0.999f)) {
        return;
    }
    if (regs_[0x27] & 1u) {
        const uint32_t mask = regs_[0xDA] & 0xFFFFFFu;
        const bool equal = (src & mask) == (regs_[0xD9] & mask);
        const uint32_t func = regs_[0xD8] & 3u;
        if (func == 0u || (func == 2u && !equal) || (func == 3u && equal)) return;
    }
    if (regs_[0x22] & 1u) {
        const uint32_t mask = channel(regs_[0xDB], 16);
        if (!ge_compare(regs_[0xDB], channel(src, 24) & mask, channel(regs_[0xDB], 8) & mask)) return;
    }

    // The target's alpha channel doubles as the stencil buffer.
    const bool stencil_test = (regs_[0x24] & 1u) != 0u;
    uint32_t stencil = channel(dst, 24);
    const uint32_t reference = channel(regs_[0xDC], 8);
    const uint32_t stencil_step = !bound ? 1u : (target_.format == 1u ? 128u : (target_.format == 2u ? 16u : 1u));
    const auto stencil_op = [&](uint32_t shift) {
        switch ((regs_[0xDD] >> shift) & 7u) {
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
        const uint32_t mask = channel(regs_[0xDC], 16);
        if (!ge_compare(regs_[0xDC], reference & mask, stencil & mask)) {
            store_stencil(stencil_op(0));
            return;
        }
    }
    if (z_test_enabled_) {
        float current = 0.0f;
        if (depth) {
            uint16_t v = 0;
            std::memcpy(&v, depth, 2);
            current = static_cast<float>(v);
            z = std::floor(std::clamp(z, 0.0f, 65535.0f));
        } else if (!bound) {
            current = z_buf_[local];
        }
        if ((depth || !bound) && !ge_compare(regs_[0xDE], z, current)) {
            if (stencil_test) store_stencil(stencil_op(8));
            return;
        }
        if (!(regs_[0xE7] & 1u)) write_depth();
    }
    if (stencil_test) stencil = stencil_op(16);

    uint32_t out = src;
    if (blend_enabled_) {
        const uint32_t mode = regs_[0xDF];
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
            const auto s = channel(src, sh), d = channel(dst, sh);
            const int32_t a = static_cast<int32_t>(mul_channel(s, factor(mode & 15u, d, channel(regs_[0xE0], sh))));
            const int32_t b = static_cast<int32_t>(mul_channel(d, factor((mode >> 4) & 15u, s, channel(regs_[0xE1], sh))));
            int32_t c = 0;
            switch ((mode >> 8) & 7u) {
            case 1: c = a - b; break;
            case 2: c = b - a; break;
            case 3: c = static_cast<int32_t>(std::min(s, d)); break;
            case 4: c = static_cast<int32_t>(std::max(s, d)); break;
            case 5: c = std::abs(static_cast<int32_t>(s) - static_cast<int32_t>(d)); break;
            default: c = a + b; break;
            }
            out |= static_cast<uint32_t>(std::clamp(c, 0, 255)) << sh;
        }
        if (!bound) out = (out & 0x00FFFFFFu) | (std::min(255u, sa + da * (255u - sa) / 255u) << 24);
    }
    out = dithered(out);
    if (regs_[0x28] & 1u) {
        const uint32_t s = out, d = dst;
        uint32_t r = s;
        switch (regs_[0xE6] & 15u) {
        case 0: r = 0; break;
        case 1: r = s & d; break;
        case 2: r = s & ~d; break;
        case 3: r = s; break;
        case 4: r = ~s & d; break;
        case 5: r = d; break;
        case 6: r = s ^ d; break;
        case 7: r = s | d; break;
        case 8: r = ~(s | d); break;
        case 9: r = ~(s ^ d); break;
        case 10: r = ~d; break;
        case 11: r = s | ~d; break;
        case 12: r = ~s; break;
        case 13: r = ~s | d; break;
        case 14: r = ~(s & d); break;
        default: r = 0xFFFFFFFFu; break;
        }
        out = (r & 0x00FFFFFFu) | (s & 0xFF000000u);
    }
    // In guest memory alpha only changes through the stencil operation.
    if (bound) out = (out & 0x00FFFFFFu) | (stencil << 24);
    store((dst & write_protect) | (out & ~write_protect));
}

void SoftwareGeBackend::set_pixel(int32_t x, int32_t y, uint32_t rgba) {
    const bool z_test = std::exchange(z_test_enabled_, false);
    bind_target();
    write_pixel(x, y, 0.0f, rgba);
    z_test_enabled_ = z_test;
}

void SoftwareGeBackend::set_pixel_depth(int32_t x, int32_t y, float z, uint32_t rgba) {
    bind_target();
    write_pixel(x, y, z, rgba);
}

/// Textures, fogs and writes one interpolated fragment.
void SoftwareGeBackend::draw_fragment(int32_t x, int32_t y, const ScreenVertex& f, const Sampling& sampling) {
    uint32_t col = pack_rgba(clamp_u8(f.color[0]), clamp_u8(f.color[1]), clamp_u8(f.color[2]), clamp_u8(f.color[3]));
    const bool clearing = (regs_[0xD3] & 1u) != 0u;
    if (!clearing && texture_enabled_ && texture_valid_) {
        const float inv_q = f.q != 0.0f ? 1.0f / f.q : 0.0f;
        const float u = f.u * inv_q, v = f.v * inv_q;
        int32_t level = sampling.level;
        if (sampling.per_pixel) {
            const auto& g = sampling.gradient;
            const float columns = static_cast<float>(1u << (regs_[0xB8] & 0xFu));
            const float rows = static_cast<float>(1u << ((regs_[0xB8] >> 8) & 0xFu));
            const float steps = std::max({std::fabs(g[0] - u * g[2]) * columns, std::fabs(g[1] - v * g[2]) * rows,
                                          std::fabs(g[3] - u * g[5]) * columns, std::fabs(g[4] - v * g[5]) * rows});
            level = mip_level(steps * std::fabs(inv_q));
        }
        // Projected coordinates behind the projector always read the last texel.
        const MipLevel& base = mips_[0];
        const bool behind = f.q <= 0.0f && !through_ && (regs_[0xC0] & 3u) == 1u;
        const uint32_t texel = behind ? base.rgba[(base.height - 1u) * size_t{base.width} + base.width - 1u]
                                      : texture_color(u, v, level);
        const uint32_t func = regs_[0xC9] & 7u;
        const bool use_alpha = (regs_[0xC9] & 0x100u) != 0u;
        const uint32_t scale = (regs_[0xC9] & 0x10000u) ? 2u : 1u;
        const uint32_t ta = channel(texel, 24), ca = channel(col, 24);
        uint32_t alpha = use_alpha ? (ca + 1u) * ta / 256u : ca;
        uint32_t rgb = 0;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            const uint32_t t = channel(texel, sh), c = channel(col, sh), env = channel(regs_[0xCA], sh);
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
    if (!clearing && !through_) {
        uint32_t rgb = 0;
        const bool fog = (regs_[0x1F] & 1u) != 0u;
        const auto k = static_cast<uint32_t>(std::clamp(f.fog * 256.0f, 0.0f, 255.0f));
        for (uint32_t i = 0; i < 3u; ++i) {
            uint32_t c = std::min(255u, channel(col, i * 8u) + clamp_u8(f.specular[i]));
            if (fog) c = (c * k + channel(regs_[0xCF], i * 8u) * (255u - k) + 255u) / 256u;
            rgb |= c << (i * 8u);
        }
        col = rgb | (col & 0xFF000000u);
    }
    write_pixel(x, y, f.z, col);
}

uint32_t SoftwareGeBackend::get_pixel(int32_t x, int32_t y) const {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ || static_cast<uint32_t>(y) >= height_) return 0;
    return fb_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)];
}

void SoftwareGeBackend::fill_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba) {
    const bool z_test = std::exchange(z_test_enabled_, false);
    const bool blend = std::exchange(blend_enabled_, false);
    bind_target();
    for (int32_t y = std::max(0, std::min(y0, y1)); y < std::min(target_.rows, std::max(y0, y1)); ++y) {
        for (int32_t x = std::max(0, std::min(x0, x1)); x < std::min(target_.columns, std::max(x0, x1)); ++x) {
            write_pixel(x, y, 0.0f, rgba);
        }
    }
    z_test_enabled_ = z_test;
    blend_enabled_ = blend;
}

void SoftwareGeBackend::draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba) {
    ScreenVertex a, b;
    a.x = static_cast<float>(x0); a.y = static_cast<float>(y0);
    b.x = static_cast<float>(x1); b.y = static_cast<float>(y1);
    for (uint32_t i = 0; i < 4u; ++i) a.color[i] = b.color[i] = static_cast<float>(channel(rgba, i * 8u));
    bind_target();
    fill_line(a, b);
}

void SoftwareGeBackend::fill_line(const ScreenVertex& a, const ScreenVertex& b) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float length = std::max(std::fabs(dx), std::fabs(dy));
    if (!(length < 8192.0f)) return;
    const int32_t steps = std::max(1, static_cast<int32_t>(std::ceil(length)));
    for (int32_t i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const ScreenVertex f = blend_vertices(a, b, b, 1.0f - t, t, 0.0f);
        draw_fragment(static_cast<int32_t>(std::floor(f.x)), static_cast<int32_t>(std::floor(f.y)), f, {mip_level(1.0f)});
    }
}

SoftwareGeBackend::ScreenVertex SoftwareGeBackend::blend_vertices(
    const ScreenVertex& a, const ScreenVertex& b, const ScreenVertex& c, float wa, float wb, float wc) {
    ScreenVertex r;
    const auto mix = [&](float p, float q, float s) { return p * wa + q * wb + s * wc; };
    r.x = mix(a.x, b.x, c.x); r.y = mix(a.y, b.y, c.y); r.z = mix(a.z, b.z, c.z);
    r.u = mix(a.u, b.u, c.u); r.v = mix(a.v, b.v, c.v); r.q = mix(a.q, b.q, c.q); r.fog = mix(a.fog, b.fog, c.fog);
    for (size_t i = 0; i < 4; ++i) r.color[i] = mix(a.color[i], b.color[i], c.color[i]);
    for (size_t i = 0; i < 3; ++i) r.specular[i] = mix(a.specular[i], b.specular[i], c.specular[i]);
    return r;
}

void SoftwareGeBackend::fill_sprite(const ScreenVertex& a, const ScreenVertex& b) {
    const float left = std::min(a.x, b.x), right = std::max(a.x, b.x);
    const float top = std::min(a.y, b.y), bottom = std::max(a.y, b.y);
    if (!(right > left) || !(bottom > top)) return;
    const auto first = [](float edge) { return static_cast<int32_t>(std::ceil(std::clamp(edge, -1.0f, 4096.0f) - 0.5f)); };
    const int32_t x0 = std::max({0, scissor_x0_, first(left)});
    const int32_t x1 = std::min({target_.columns, scissor_x1_ + 1, first(right)});
    const int32_t y0 = std::max({0, scissor_y0_, first(top)});
    const int32_t y1 = std::min({target_.rows, scissor_y1_ + 1, first(bottom)});
    // Sprites are flat: color, depth and fog come from the second vertex. When
    // exactly one axis runs backwards the GE rotates the texture by 90 degrees.
    const bool rotated = (a.x < b.x) != (a.y < b.y);
    ScreenVertex f = b;
    f.q = 1.0f;
    const float au = a.u / a.q, av = a.v / a.q, bu = b.u / b.q, bv = b.v / b.q;
    const float columns = static_cast<float>(1u << (regs_[0xB8] & 0xFu));
    const float rows = static_cast<float>(1u << ((regs_[0xB8] >> 8) & 0xFu));
    const float across = rotated ? bottom - top : right - left, down = rotated ? right - left : bottom - top;
    const Sampling sampling{mip_level(std::max(std::fabs(bu - au) * columns / across, std::fabs(bv - av) * rows / down))};
    // With a texture matrix, Q changes from left to right.
    const bool projected = !through_ && (regs_[0xC0] & 3u) == 1u;
    for (int32_t y = y0; y < y1; ++y) {
        const float ty = (static_cast<float>(y) + 0.5f - a.y) / (b.y - a.y);
        for (int32_t x = x0; x < x1; ++x) {
            const float tx = (static_cast<float>(x) + 0.5f - a.x) / (b.x - a.x);
            if (projected) {
                f.u = a.u + (b.u - a.u) * (rotated ? ty : tx);
                f.v = a.v + (b.v - a.v) * (rotated ? tx : ty);
                f.q = a.q + (b.q - a.q) * tx;
                draw_fragment(x, y, f, sampling);
                continue;
            }
            f.u = au + (bu - au) * (rotated ? ty : tx);
            f.v = av + (bv - av) * (rotated ? tx : ty);
            draw_fragment(x, y, f, sampling);
        }
    }
}

void SoftwareGeBackend::draw_triangle(const GeVertex& v0, const GeVertex& v1, const GeVertex& v2) {
    if (texture_dirty_) decode_texture();
    bind_target();
    through_ = true;
    fill_triangle(from_through(v0), from_through(v1), from_through(v2), false);
}

void SoftwareGeBackend::fill_triangle(const ScreenVertex& a, const ScreenVertex& in_b, const ScreenVertex& in_c,
                                      bool cull) {
    float area = edge_fn(a.x, a.y, in_b.x, in_b.y, in_c.x, in_c.y);
    if (!std::isfinite(area) || area == 0.0f) return;
    if (cull && (regs_[0x1D] & 1u) && !(regs_[0xD3] & 1u)) {
        // Negative areas are clockwise on screen. Mode 0 drops them, mode 1 the others.
        if ((area < 0.0f) == ((regs_[0x9B] & 1u) == 0u)) return;
    }
    const bool swap = area < 0.0f;
    const ScreenVertex& b = swap ? in_c : in_b;
    const ScreenVertex& c = swap ? in_b : in_c;
    area = std::fabs(area);

    const auto low = [](float v) { return static_cast<int32_t>(std::floor(std::clamp(v, -1.0f, 4096.0f))); };
    const int32_t x0 = std::max({0, scissor_x0_, low(std::min({a.x, b.x, c.x}))});
    const int32_t x1 = std::min({target_.columns - 1, scissor_x1_, low(std::max({a.x, b.x, c.x}))});
    const int32_t y0 = std::max({0, scissor_y0_, low(std::min({a.y, b.y, c.y}))});
    const int32_t y1 = std::min({target_.rows - 1, scissor_y1_, low(std::max({a.y, b.y, c.y}))});

    // Pixels exactly on an edge belong to one triangle only (top-left rule).
    const auto owns_edge = [](const ScreenVertex& p, const ScreenVertex& q) {
        return p.y > q.y ? false : (p.y == q.y ? p.x > q.x : true);
    };
    const bool e0 = owns_edge(b, c), e1 = owns_edge(c, a), e2 = owns_edge(a, b);
    const float inv_area = 1.0f / area;
    Sampling sampling;
    if (texture_enabled_ && texture_valid_) {
        // Without mip levels and with one filter for all sizes the level does not matter.
        const uint32_t filter = regs_[0xC6];
        sampling.per_pixel = (filter & 4u) != 0u || (filter & 1u) != ((filter >> 8) & 1u);
        const std::array<float, 3> dx{c.y - b.y, a.y - c.y, b.y - a.y}, dy{b.x - c.x, c.x - a.x, a.x - b.x};
        const auto gradient = [&](const std::array<float, 3>& k, float p, float q, float s) {
            return (k[0] * p + k[1] * q + k[2] * s) * inv_area;
        };
        sampling.gradient = {gradient(dx, a.u, b.u, c.u), gradient(dx, a.v, b.v, c.v), gradient(dx, a.q, b.q, c.q),
                             gradient(dy, a.u, b.u, c.u), gradient(dy, a.v, b.v, c.v), gradient(dy, a.q, b.q, c.q)};
    }
    for (int32_t y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        for (int32_t x = x0; x <= x1; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            const float w0 = edge_fn(b.x, b.y, c.x, c.y, px, py);
            const float w1 = edge_fn(c.x, c.y, a.x, a.y, px, py);
            const float w2 = edge_fn(a.x, a.y, b.x, b.y, px, py);
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f || (w0 == 0.0f && !e0) || (w1 == 0.0f && !e1) ||
                (w2 == 0.0f && !e2)) {
                continue;
            }
            draw_fragment(x, y, blend_vertices(a, b, c, w0 * inv_area, w1 * inv_area, w2 * inv_area), sampling);
        }
    }
}

bool SoftwareGeBackend::save_ppm(const std::string& path) const {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs << "P6\n" << width_ << " " << height_ << "\n255\n";
    for (uint32_t px : fb_) {
        const char rgb[3] = {
            static_cast<char>((px >> 0) & 0xFFu),
            static_cast<char>((px >> 8) & 0xFFu),
            static_cast<char>((px >> 16) & 0xFFu),
        };
        ofs.write(rgb, 3);
    }
    return ofs.good();
}

} // namespace anypsp::gpu
