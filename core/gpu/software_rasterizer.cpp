#include "gpu/software_rasterizer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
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
    const uint32_t r = ((raw >> 0) & 0x1Fu) * 255u / 31u;
    const uint32_t g = ((raw >> 5) & 0x3Fu) * 255u / 63u;
    const uint32_t b = ((raw >> 11) & 0x1Fu) * 255u / 31u;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

uint32_t decode_rgba5551(uint16_t raw) {
    const uint32_t r = ((raw >> 0) & 0x1Fu) * 255u / 31u;
    const uint32_t g = ((raw >> 5) & 0x1Fu) * 255u / 31u;
    const uint32_t b = ((raw >> 10) & 0x1Fu) * 255u / 31u;
    const uint32_t a = ((raw >> 15) & 0x1u) ? 255u : 0u;
    return (a << 24) | (b << 16) | (g << 8) | r;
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

uint32_t clamp_u8(float v) {
    return static_cast<uint32_t>(std::clamp(v, 0.0f, 255.0f));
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

/// Decodes one 4x4 GE DXT block. The GE stores the index rows before the two
/// endpoint colors, and the alpha block after the color block.
void decode_dxt_block(const uint8_t* src, uint32_t format, uint32_t out[16]) {
    const auto rd16 = [](const uint8_t* p) { return static_cast<uint32_t>(p[0] | (p[1] << 8)); };
    const uint32_t c0 = rd16(src + 4), c1 = rd16(src + 6);
    const auto expand = [](uint32_t c) -> std::array<uint32_t, 3> {
        return {((c >> 11) & 0x1Fu) * 255u / 31u, ((c >> 5) & 0x3Fu) * 255u / 63u, (c & 0x1Fu) * 255u / 31u};
    };
    const auto a = expand(c0), b = expand(c1);
    std::array<uint32_t, 4> colors{};
    colors[0] = pack_rgba(a[0], a[1], a[2], 255u);
    colors[1] = pack_rgba(b[0], b[1], b[2], 255u);
    if (c0 > c1 || format != 8u) {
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
                c = (c & 0x00FFFFFFu) | ((nibble * 17u) << 24);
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

bool SoftwareGeBackend::fetch(uint32_t addr, void* dst, size_t size) const {
    if (host_) {
        const uint8_t* p = host_(addr, size);
        if (!p) return false;
        std::memcpy(dst, p, size);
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
    default: break;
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
    std::vector<uint8_t> row(static_cast<size_t>(w) * bpp);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* from = host_(src + ((sy + y) * src_stride + sx) * bpp, row.size());
        uint8_t* to = host_(dst + ((dy + y) * dst_stride + dx) * bpp, row.size());
        if (!from || !to) break;
        std::memcpy(row.data(), from, row.size());
        std::memcpy(to, row.data(), row.size());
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

bool SoftwareGeBackend::decode_texture() {
    texture_dirty_ = false;
    texture_valid_ = false;
    texture_width_ = 0;
    texture_height_ = 0;
    texture_rgba_.clear();
    if (!texture_enabled_ || (!read_u32_ && !host_)) return false;

    const uint32_t w_log2 = regs_[0xB8] & 0xFu;
    const uint32_t h_log2 = (regs_[0xB8] >> 8) & 0xFu;
    const uint32_t fmt = regs_[0xC3] & 0xFu;
    const uint32_t addr = (regs_[0xA0] & 0x00FFFFF0u) | ((regs_[0xA8] << 8) & 0x0F000000u);
    if (w_log2 > 10u || h_log2 > 10u || addr == 0 || fmt > 10u) return false;
    const uint32_t w = 1u << w_log2;
    const uint32_t h = 1u << h_log2;
    uint32_t buf_width = regs_[0xA8] & 0x7FFu;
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
    texture_rgba_ = std::move(rgba);
    texture_width_ = w;
    texture_height_ = h;
    texture_valid_ = true;
    return true;
}

bool SoftwareGeBackend::sample_texture(float u, float v, uint32_t& rgba) const {
    return sample_texture(u, v, false, rgba);
}

bool SoftwareGeBackend::sample_texture(float u, float v, bool linear, uint32_t& rgba) const {
    if (!texture_valid_ || texture_rgba_.empty()) return false;
    const auto wrap = [](int32_t i, uint32_t size, bool clamp) -> uint32_t {
        if (clamp) return static_cast<uint32_t>(std::clamp(i, 0, static_cast<int32_t>(size) - 1));
        return static_cast<uint32_t>(i) & (size - 1u); // sizes are powers of two
    };
    const bool clamp_u = (regs_[0xC7] & 1u) != 0u, clamp_v = (regs_[0xC7] & 0x100u) != 0u;
    const auto to_texel = [](float t, uint32_t size) {
        if (!std::isfinite(t)) t = 0.0f;
        return std::clamp(t * static_cast<float>(size), -1.0e6f, 1.0e6f);
    };
    float tu = to_texel(u, texture_width_), tv = to_texel(v, texture_height_);
    const auto texel = [&](int32_t x, int32_t y) {
        return texture_rgba_[static_cast<size_t>(wrap(y, texture_height_, clamp_v)) * texture_width_ +
                             wrap(x, texture_width_, clamp_u)];
    };
    if (!linear) {
        rgba = texel(static_cast<int32_t>(std::floor(tu)), static_cast<int32_t>(std::floor(tv)));
        return true;
    }
    tu -= 0.5f;
    tv -= 0.5f;
    const int32_t x = static_cast<int32_t>(std::floor(tu)), y = static_cast<int32_t>(std::floor(tv));
    const auto fx = static_cast<uint32_t>((tu - std::floor(tu)) * 16.0f);
    const auto fy = static_cast<uint32_t>((tv - std::floor(tv)) * 16.0f);
    const uint32_t a = texel(x, y), b = texel(x + 1, y), c = texel(x, y + 1), d = texel(x + 1, y + 1);
    rgba = 0;
    for (uint32_t sh = 0; sh < 32u; sh += 8u) {
        const uint32_t top = channel(a, sh) * (16u - fx) + channel(b, sh) * fx;
        const uint32_t bottom = channel(c, sh) * (16u - fx) + channel(d, sh) * fx;
        rgba |= ((top * (16u - fy) + bottom * fy) / 256u) << sh;
    }
    return true;
}

bool SoftwareGeBackend::read_vertex(uint32_t addr, GeVertex& out) const {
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
    if (through && l.tex_fmt != 0u) { // screen-space coordinates are in texels
        out.u /= static_cast<float>(1u << (regs_[0xB8] & 0xFu));
        out.v /= static_cast<float>(1u << ((regs_[0xB8] >> 8) & 0xFu));
    }
    return true;
}

void SoftwareGeBackend::light_vertex(const GeVertex& in, const Vec3& world, const Vec3& normal,
                                     ClipVertex& out) const {
    const auto material = [&](uint32_t reg, uint32_t update_bit) -> Vec3 {
        const uint32_t c = (in.has_color && (regs_[0x53] & update_bit)) ? in.color : regs_[reg];
        return {static_cast<float>(channel(c, 0)) / 255.0f, static_cast<float>(channel(c, 8)) / 255.0f,
                static_cast<float>(channel(c, 16)) / 255.0f};
    };
    const auto light_color = [&](uint32_t reg) -> Vec3 {
        const uint32_t c = regs_[reg];
        return {static_cast<float>(channel(c, 0)) / 255.0f, static_cast<float>(channel(c, 8)) / 255.0f,
                static_cast<float>(channel(c, 16)) / 255.0f};
    };
    const Vec3 ambient = material(0x55, 1u), diffuse = material(0x56, 2u), specular = material(0x57, 4u);
    const Vec3 emissive = light_color(0x54), global = light_color(0x5C);
    const float alpha_material = (in.has_color && (regs_[0x53] & 1u))
                                     ? static_cast<float>(channel(in.color, 24))
                                     : static_cast<float>(regs_[0x58] & 0xFFu);
    Vec3 primary{}, secondary{};
    for (uint32_t i = 0; i < 3u; ++i) primary[i] = emissive[i] + global[i] * ambient[i];

    const auto power = [](float base, float exponent) {
        if (exponent <= 0.0f) return 1.0f;
        return base > 0.0f ? std::pow(base, exponent) : 0.0f;
    };
    for (uint32_t light = 0; light < 4u; ++light) {
        if (!(regs_[0x18u + light] & 1u)) continue;
        const uint32_t mode = regs_[0x5Fu + light];
        const uint32_t component = mode & 3u, type = (mode >> 8) & 3u;
        Vec3 to_light{reg_float(0x63u + light * 3u), reg_float(0x64u + light * 3u), reg_float(0x65u + light * 3u)};
        float scale = 1.0f;
        if (type != 0u) {
            for (uint32_t i = 0; i < 3u; ++i) to_light[i] -= world[i];
            const float d2 = dot3(to_light, to_light);
            const float falloff = reg_float(0x7Bu + light * 3u) + reg_float(0x7Cu + light * 3u) * std::sqrt(d2) +
                                  reg_float(0x7Du + light * 3u) * d2;
            scale = falloff > 0.0f ? std::clamp(1.0f / falloff, 0.0f, 1.0f) : 1.0f;
        }
        to_light = normalized(to_light);
        if (type == 2u) {
            const Vec3 dir = normalized({reg_float(0x6Fu + light * 3u), reg_float(0x70u + light * 3u),
                                         reg_float(0x71u + light * 3u)});
            const float angle = dot3(dir, to_light);
            scale *= angle >= reg_float(0x8Bu + light) ? power(angle, reg_float(0x87u + light)) : 0.0f;
        }
        const Vec3 la = light_color(0x8Fu + light * 3u), ld = light_color(0x90u + light * 3u),
                   ls = light_color(0x91u + light * 3u);
        float facing = std::max(0.0f, dot3(to_light, normal));
        if (component == 2u) facing = power(facing, reg_float(0x5B));
        float shine = 0.0f;
        if (component == 1u) {
            const Vec3 half = normalized({to_light[0], to_light[1], to_light[2] + 1.0f});
            const float angle = dot3(half, normal);
            if (angle >= 0.0f) shine = power(angle, reg_float(0x5B));
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            primary[i] += scale * (la[i] * ambient[i] + ld[i] * diffuse[i] * facing);
            secondary[i] += scale * ls[i] * specular[i] * shine;
        }
    }
    const bool separate = (regs_[0x5E] & 1u) != 0u;
    for (uint32_t i = 0; i < 3u; ++i) {
        const float c = separate ? primary[i] : primary[i] + secondary[i];
        out.color[i] = std::clamp(c, 0.0f, 1.0f) * 255.0f;
        out.specular[i] = separate ? std::clamp(secondary[i], 0.0f, 1.0f) * 255.0f : 0.0f;
    }
    out.color[3] = static_cast<float>(regs_[0x5D] & 0xFFu) * alpha_material / 255.0f;
}

SoftwareGeBackend::ClipVertex SoftwareGeBackend::to_clip(const GeVertex& in) const {
    ClipVertex out;
    const Vec3 model{in.x, in.y, in.z};
    const Vec3 world = transform_point(world_mtx_.data(), model);
    const Vec3 eye = transform_point(view_mtx_.data(), world);
    const auto& p = proj_mtx_;
    out.x = p[0] * eye[0] + p[4] * eye[1] + p[8] * eye[2] + p[12];
    out.y = p[1] * eye[0] + p[5] * eye[1] + p[9] * eye[2] + p[13];
    out.z = p[2] * eye[0] + p[6] * eye[1] + p[10] * eye[2] + p[14];
    out.w = p[3] * eye[0] + p[7] * eye[1] + p[11] * eye[2] + p[15];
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
            const Vec3 dir = normalized({reg_float(0x63u + light * 3u), reg_float(0x64u + light * 3u),
                                         reg_float(0x65u + light * 3u)});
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
    s.x = vp_x_pos_ + c.x * inv_w * vp_x_scale_ - offset_x_;
    s.y = vp_y_pos_ + c.y * inv_w * vp_y_scale_ - offset_y_;
    s.z = vp_z_pos_ + c.z * inv_w * vp_z_scale_;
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

void SoftwareGeBackend::on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr, uint32_t iaddr) {
    ++prims_received_;
    if ((!read_u32_ && !host_) || vertex_count == 0 || vaddr == 0) return;
    if (texture_dirty_) decode_texture();
    bind_target();

    const uint32_t index_fmt = (vertex_type_ >> 11) & 3u;
    const uint32_t stride = ge_vertex_size(vertex_type_);
    if (stride == 0) return;
    std::vector<uint8_t> indices;
    if (index_fmt != 0u && iaddr != 0u) {
        indices.resize(static_cast<size_t>(vertex_count) * (1u << (index_fmt - 1u)));
        if (!fetch(iaddr, indices.data(), indices.size())) return;
    }
    std::vector<GeVertex> verts(vertex_count);
    for (uint32_t i = 0; i < vertex_count; ++i) {
        uint32_t index = i;
        if (!indices.empty()) {
            index = 0;
            std::memcpy(&index, indices.data() + (static_cast<size_t>(i) << (index_fmt - 1u)), 1u << (index_fmt - 1u));
        }
        if (!read_vertex(vaddr + index * stride, verts[i])) return;
    }

    through_ = (vertex_type_ & (1u << 23)) != 0u || !has_3d_transform_;
    std::vector<ClipVertex> clip;
    if (!through_) {
        clip.reserve(verts.size());
        for (const auto& v : verts) clip.push_back(to_clip(v));
    }
    constexpr float kMinW = 1.0e-5f;
    const auto visible = [&](size_t i) { return through_ || clip[i].w > kMinW; };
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
        ClipVertex t[3] = {clip[a], clip[b], clip[c]};
        if (flat) t[0].color = t[1].color = t[2].color = clip[last].color;
        clip_triangle(t);
    };

    const size_t n = verts.size();
    switch (prim_type) {
    case 0: // GU_POINTS
        for (size_t i = 0; i < n; ++i) if (visible(i)) {
            const ScreenVertex s = screen(i);
            draw_fragment(static_cast<int32_t>(std::floor(s.x)), static_cast<int32_t>(std::floor(s.y)), s, false);
        }
        break;
    case 1: // GU_LINES
        for (size_t i = 0; i + 1 < n; i += 2) if (visible(i) && visible(i + 1)) fill_line(screen(i), screen(i + 1));
        break;
    case 2: // GU_LINE_STRIP
        for (size_t i = 0; i + 1 < n; ++i) if (visible(i) && visible(i + 1)) fill_line(screen(i), screen(i + 1));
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
        for (size_t i = 0; i + 1 < n; i += 2) if (visible(i) && visible(i + 1)) fill_sprite(screen(i), screen(i + 1));
        break;
    default:
        break;
    }
}

void SoftwareGeBackend::clip_triangle(const ClipVertex (&in)[3]) {
    // Clip against the near plane (and always against w > 0) so that every
    // projected vertex is in front of the camera.
    const bool near_plane = (regs_[0x1C] & 1u) != 0u;
    const auto distance = [&](const ClipVertex& v, int plane) {
        return plane == 0 ? v.w - 1.0e-3f : v.z + v.w;
    };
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
    for (int plane = 0; plane < (near_plane ? 2 : 1); ++plane) {
        std::array<ClipVertex, 6> next{};
        size_t kept = 0;
        for (size_t i = 0; i < count; ++i) {
            const ClipVertex& a = poly[i];
            const ClipVertex& b = poly[(i + 1) % count];
            const float da = distance(a, plane), db = distance(b, plane);
            if (da >= 0.0f) next[kept++] = a;
            if ((da >= 0.0f) != (db >= 0.0f)) next[kept++] = lerp(a, b, da / (da - db));
        }
        poly = next;
        count = kept;
        if (count < 3) return;
    }
    const ScreenVertex first = to_screen(poly[0]);
    for (size_t i = 1; i + 1 < count; ++i) fill_triangle(first, to_screen(poly[i]), to_screen(poly[i + 1]), true);
}

void SoftwareGeBackend::on_finish() { ++frames_finished_; }

void SoftwareGeBackend::clear(uint32_t rgba, float depth) {
    std::fill(fb_.begin(), fb_.end(), rgba);
    std::fill(z_buf_.begin(), z_buf_.end(), depth);
}

void SoftwareGeBackend::bind_target() {
    target_ = Target{};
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
    uint8_t* depth = target_.depth ? target_.depth + static_cast<size_t>(y) * target_.depth_stride +
                                         static_cast<size_t>(x) * 2u
                                   : nullptr;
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

    if (regs_[0xD3] & 1u) { // clear mode bypasses every test
        const uint32_t keep = ((regs_[0xD3] & 0x100u) ? 0u : 0x00FFFFFFu) | ((regs_[0xD3] & 0x200u) ? 0u : 0xFF000000u);
        store((dst & keep) | (src & ~keep));
        if (regs_[0xD3] & 0x400u) write_depth();
        return;
    }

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
    const auto stencil_op = [&](uint32_t shift) {
        switch ((regs_[0xDD] >> shift) & 7u) {
        case 1: return 0u;
        case 2: return reference;
        case 3: return stencil ^ 0xFFu;
        case 4: return std::min(255u, stencil + (target_.format == 2u && bound ? 17u : 1u));
        case 5: return stencil - std::min(stencil, target_.format == 2u && bound ? 17u : 1u);
        default: return stencil;
        }
    };
    const uint32_t write_protect = (regs_[0xE8] & 0xFFFFFFu) | ((regs_[0xE9] & 0xFFu) << 24);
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
            case 6: return std::min(255u, 2u * sa);
            case 7: return 255u - std::min(255u, 2u * sa);
            case 8: return std::min(255u, 2u * da);
            case 9: return 255u - std::min(255u, 2u * da);
            default: return fixed;
            }
        };
        out = src & 0xFF000000u;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            const auto s = channel(src, sh), d = channel(dst, sh);
            const int32_t a = static_cast<int32_t>(s * factor(mode & 15u, d, channel(regs_[0xE0], sh)) / 255u);
            const int32_t b = static_cast<int32_t>(d * factor((mode >> 4) & 15u, s, channel(regs_[0xE1], sh)) / 255u);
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
void SoftwareGeBackend::draw_fragment(int32_t x, int32_t y, const ScreenVertex& f, bool linear) {
    uint32_t col = pack_rgba(clamp_u8(f.color[0]), clamp_u8(f.color[1]), clamp_u8(f.color[2]), clamp_u8(f.color[3]));
    const bool clearing = (regs_[0xD3] & 1u) != 0u;
    if (!clearing && texture_enabled_ && texture_valid_ && uses_texture_coordinates()) {
        const float inv_q = f.q != 0.0f ? 1.0f / f.q : 0.0f;
        uint32_t texel = 0;
        sample_texture(f.u * inv_q, f.v * inv_q, linear, texel);
        const uint32_t func = regs_[0xC9] & 7u;
        const bool use_alpha = (regs_[0xC9] & 0x100u) != 0u;
        const uint32_t scale = (regs_[0xC9] & 0x10000u) ? 2u : 1u;
        const uint32_t ta = channel(texel, 24), ca = channel(col, 24);
        uint32_t alpha = use_alpha ? ta * ca / 255u : ca;
        uint32_t rgb = 0;
        for (uint32_t sh = 0; sh < 24u; sh += 8u) {
            const uint32_t t = channel(texel, sh), c = channel(col, sh), env = channel(regs_[0xCA], sh);
            uint32_t v = 0;
            switch (func) {
            case 0: v = t * c / 255u; break;                                          // modulate
            case 1: v = use_alpha ? (c * (255u - ta) + t * ta) / 255u : t; break;     // decal
            case 2: v = (c * (255u - t) + env * t) / 255u; break;                     // blend
            case 3: v = t; break;                                                     // replace
            default: v = c + t; break;                                                // add
            }
            rgb |= std::min(255u, v * scale) << sh;
        }
        if (func == 1u) alpha = ca;
        else if (func == 3u) alpha = use_alpha ? ta : ca;
        col = rgb | (alpha << 24);
    }
    if (!clearing && !through_) {
        uint32_t rgb = 0;
        const bool fog = (regs_[0x1F] & 1u) != 0u;
        const float k = std::clamp(f.fog, 0.0f, 1.0f);
        for (uint32_t i = 0; i < 3u; ++i) {
            float c = std::min(255.0f, static_cast<float>(channel(col, i * 8u)) + f.specular[i]);
            if (fog) c = c * k + static_cast<float>(channel(regs_[0xCF], i * 8u)) * (1.0f - k);
            rgb |= clamp_u8(c) << (i * 8u);
        }
        col = rgb | (col & 0xFF000000u);
    }
    write_pixel(x, y, f.z, col);
}

bool SoftwareGeBackend::uses_texture_coordinates() const {
    return (vertex_type_ & 3u) != 0u || (!through_ && (regs_[0xC0] & 3u) != 0u);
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
        draw_fragment(static_cast<int32_t>(std::floor(f.x)), static_cast<int32_t>(std::floor(f.y)), f, false);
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
    const bool linear = use_linear_filter(std::fabs((bu - au) * (bv - av)), (right - left) * (bottom - top));
    for (int32_t y = y0; y < y1; ++y) {
        const float ty = (static_cast<float>(y) + 0.5f - a.y) / (b.y - a.y);
        for (int32_t x = x0; x < x1; ++x) {
            const float tx = (static_cast<float>(x) + 0.5f - a.x) / (b.x - a.x);
            f.u = au + (bu - au) * (rotated ? ty : tx);
            f.v = av + (bv - av) * (rotated ? tx : ty);
            draw_fragment(x, y, f, linear);
        }
    }
}

bool SoftwareGeBackend::use_linear_filter(float uv_area, float pixel_area) const {
    const float texels = uv_area * static_cast<float>(texture_width_) * static_cast<float>(texture_height_);
    return texels > pixel_area ? (regs_[0xC6] & 1u) != 0u : (regs_[0xC6] & 0x100u) != 0u;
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
    bool linear = false;
    if (texture_enabled_ && texture_valid_) {
        const float uv = edge_fn(a.u / a.q, a.v / a.q, b.u / b.q, b.v / b.q, c.u / c.q, c.v / c.q);
        linear = use_linear_filter(std::fabs(uv), area);
    }
    const float inv_area = 1.0f / area;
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
            draw_fragment(x, y, blend_vertices(a, b, c, w0 * inv_area, w1 * inv_area, w2 * inv_area), linear);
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
