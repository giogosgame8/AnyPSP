#include "gpu/software_rasterizer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace anypsp::gpu {
namespace {

uint8_t read_u8_guest(const std::function<uint32_t(uint32_t)>& read_u32, uint32_t addr) {
    const uint32_t word = read_u32(addr & ~3u);
    return static_cast<uint8_t>((word >> ((addr & 3u) * 8u)) & 0xFFu);
}

uint16_t read_u16_guest(const std::function<uint32_t(uint32_t)>& read_u32, uint32_t addr) {
    const uint32_t word = read_u32(addr & ~3u);
    return static_cast<uint16_t>((word >> ((addr & 2u) * 8u)) & 0xFFFFu);
}

float read_f32(const std::function<uint32_t(uint32_t)>& read_u32, uint32_t addr) {
    uint32_t bits = 0;
    if ((addr & 3u) == 0u) {
        bits = read_u32(addr);
    } else {
        bits = static_cast<uint32_t>(read_u16_guest(read_u32, addr)) |
               (static_cast<uint32_t>(read_u16_guest(read_u32, addr + 2u)) << 16);
    }
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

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

SoftwareGeBackend::SoftwareGeBackend(uint32_t width, uint32_t height)
    : width_(width), height_(height),
      fb_(static_cast<size_t>(width) * height, 0),
      z_buf_(static_cast<size_t>(width) * height, 1.0f),
      scissor_x1_(width > 0 ? static_cast<int32_t>(width - 1) : 0),
      scissor_y1_(height > 0 ? static_cast<int32_t>(height - 1) : 0) {
    world_mtx_ = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    view_mtx_  = {1, 0, 0,  0, 1, 0,  0, 0, 1,  0, 0, 0};
    proj_mtx_  = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
    vp_x_scale_ = static_cast<float>(width) * 0.5f;
    vp_y_scale_ = -static_cast<float>(height) * 0.5f;
    vp_x_pos_ = 2048.0f;
    vp_y_pos_ = 2048.0f;
    offset_x_ = 2048.0f - static_cast<float>(width) * 0.5f;
    offset_y_ = 2048.0f - static_cast<float>(height) * 0.5f;
}

void SoftwareGeBackend::set_memory_reader(std::function<uint32_t(uint32_t)> read_u32) {
    read_u32_ = std::move(read_u32);
    texture_dirty_ = true;
}

void SoftwareGeBackend::on_command(const GeCommand& cmd) {
    switch (static_cast<GeCmd>(cmd.opcode)) {
    case GeCmd::VertexType:
        vertex_type_ = cmd.data;
        break;
    case GeCmd::AlphaBlendEnable:
        blend_enabled_ = (cmd.data & 1u) != 0;
        break;
    case GeCmd::ZTestEnable:
        z_test_enabled_ = (cmd.data & 1u) != 0;
        break;
    case GeCmd::WorldMatrixNum:
        world_idx_ = cmd.data % 12u;
        break;
    case GeCmd::WorldMatrixData:
        if (world_idx_ < world_mtx_.size()) world_mtx_[world_idx_++] = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ViewMatrixNum:
        view_idx_ = cmd.data % 12u;
        break;
    case GeCmd::ViewMatrixData:
        if (view_idx_ < view_mtx_.size()) view_mtx_[view_idx_++] = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ProjMatrixNum:
        proj_idx_ = cmd.data % 16u;
        break;
    case GeCmd::ProjMatrixData:
        if (proj_idx_ < proj_mtx_.size()) proj_mtx_[proj_idx_++] = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ViewportXScale:
        vp_x_scale_ = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ViewportYScale:
        vp_y_scale_ = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ViewportZScale:
        vp_z_scale_ = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ViewportXPos:
        vp_x_pos_ = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ViewportYPos:
        vp_y_pos_ = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::ViewportZPos:
        vp_z_pos_ = ge_f24_to_f32(cmd.data);
        has_3d_transform_ = true;
        break;
    case GeCmd::OffsetX:
        offset_x_ = static_cast<float>(cmd.data & 0xFFFFu) / 16.0f;
        break;
    case GeCmd::OffsetY:
        offset_y_ = static_cast<float>(cmd.data & 0xFFFFu) / 16.0f;
        break;
    case GeCmd::TexFunc:
        tex_func_ = cmd.data;
        break;
    case GeCmd::TextureMapEnable:
        texture_enabled_ = (cmd.data & 1u) != 0;
        texture_dirty_ = true;
        break;
    case GeCmd::TexAddr0:
        texaddr0_ = cmd.data & 0x00FFFFF0u;
        texture_dirty_ = true;
        break;
    case GeCmd::TexBufWidth0:
        texbufwidth0_ = cmd.data;
        texture_dirty_ = true;
        break;
    case GeCmd::ClutAddr:
        clutaddr_ = cmd.data & 0x00FFFFF0u;
        texture_dirty_ = true;
        break;
    case GeCmd::ClutAddrUpper:
        clutaddrupper_ = cmd.data;
        texture_dirty_ = true;
        break;
    case GeCmd::TexSize0:
        texsize0_ = cmd.data;
        texture_dirty_ = true;
        break;
    case GeCmd::TexFormat:
        texformat_ = cmd.data & 0xFu;
        texture_dirty_ = true;
        break;
    case GeCmd::ClutFormat:
        clutformat_ = cmd.data;
        texture_dirty_ = true;
        break;
    case GeCmd::TexWrap:
        texwrap_ = cmd.data;
        break;
    case GeCmd::TexFilter:
        texfilter_ = cmd.data;
        break;
    case GeCmd::TexMode:
        texmode_ = cmd.data;
        break;
    case GeCmd::TexMapMode:
        texmapmode_ = cmd.data;
        break;
    case GeCmd::Scissor1:
        scissor_x0_ = static_cast<int32_t>(cmd.data & 0x3FFu);
        scissor_y0_ = static_cast<int32_t>((cmd.data >> 10) & 0x3FFu);
        break;
    case GeCmd::Scissor2:
        scissor_x1_ = static_cast<int32_t>(cmd.data & 0x3FFu);
        scissor_y1_ = static_cast<int32_t>((cmd.data >> 10) & 0x3FFu);
        break;
    default:
        break;
    }
}

uint32_t SoftwareGeBackend::decode_color(uint32_t col_fmt, uint32_t raw) const {
    switch (col_fmt) {
    case 4: // GU_COLOR_5650
        return decode_rgb565(static_cast<uint16_t>(raw));
    case 5: // GU_COLOR_5551
        return decode_rgba5551(static_cast<uint16_t>(raw));
    case 6: // GU_COLOR_4444
        return decode_rgba4444(static_cast<uint16_t>(raw));
    case 7: // GU_COLOR_8888
        return raw;
    default:
        return 0xFFFFFFFFu;
    }
}

bool SoftwareGeBackend::decode_texture() {
    texture_dirty_ = false;
    texture_valid_ = false;
    texture_width_ = 0;
    texture_height_ = 0;
    texture_rgba_.clear();
    if (!texture_enabled_ || !read_u32_) {
        return false;
    }

    const uint32_t w_log2 = texsize0_ & 0xFu;
    const uint32_t h_log2 = (texsize0_ >> 8) & 0xFu;
    if (w_log2 > 10u || h_log2 > 10u) {
        return false;
    }
    const uint32_t w = 1u << w_log2;
    const uint32_t h = 1u << h_log2;
    const uint32_t addr = (texaddr0_ & 0x00FFFFF0u) | ((texbufwidth0_ << 8) & 0x0F000000u);
    const uint32_t fmt = texformat_ & 0xFu;
    if (addr == 0 || fmt > 7u) {
        return false;
    }

    // CLUT palette: format 0..2 are 16-bit entries (5650/5551/4444), format 3 is RGBA8888.
    const uint32_t pal_addr = (clutaddr_ & 0x00FFFFF0u) | ((clutaddrupper_ << 8) & 0x0F000000u);
    const uint32_t pal_fmt = clutformat_ & 0x3u;
    auto palette_entry = [&](uint32_t index) -> uint32_t {
        if (pal_fmt == 3u) {
            return read_u32_(pal_addr + index * 4u);
        }
        const uint32_t raw = read_u16_guest(read_u32_, pal_addr + index * 2u);
        return decode_color(pal_fmt + 4u, raw);
    };

    const size_t count = static_cast<size_t>(w) * h;
    std::vector<uint32_t> rgba(count, 0);
    const std::function<uint32_t(uint32_t)> reader = [this](uint32_t a) { return read_u32_(a); };
    switch (fmt) {
    case 0: // GU_PSM_5650
    case 1: // GU_PSM_5551
    case 2: // GU_PSM_4444
        for (size_t i = 0; i < count; ++i) {
            const uint32_t raw = read_u16_guest(reader, addr + static_cast<uint32_t>(i * 2u));
            rgba[i] = decode_color(fmt + 4u, raw);
        }
        break;
    case 3: // GU_PSM_8888
        for (size_t i = 0; i < count; ++i) {
            rgba[i] = read_u32_(addr + static_cast<uint32_t>(i * 4u));
        }
        break;
    case 4: { // GU_PSM_T4
        std::vector<uint8_t> indices((count + 1u) / 2u, 0);
        for (size_t i = 0; i < indices.size(); ++i) {
            indices[i] = read_u8_guest(reader, addr + static_cast<uint32_t>(i));
        }
        std::array<uint32_t, 16> clut{};
        for (uint32_t i = 0; i < clut.size(); ++i) {
            clut[i] = palette_entry(transform_clut_index(i, clutformat_));
        }
        rgba = decode_clut_t4(indices.data(), w, h, clut.data());
        break;
    }
    case 5: { // GU_PSM_T8
        std::vector<uint8_t> indices(count, 0);
        for (size_t i = 0; i < count; ++i) {
            indices[i] = read_u8_guest(reader, addr + static_cast<uint32_t>(i));
        }
        std::array<uint32_t, 256> clut{};
        for (uint32_t i = 0; i < clut.size(); ++i) {
            clut[i] = palette_entry(transform_clut_index(i, clutformat_));
        }
        rgba = decode_clut_t8(indices.data(), w, h, clut.data());
        break;
    }
    case 6: // GU_PSM_T16 (16-bit palette indices)
        for (size_t i = 0; i < count; ++i) {
            const uint32_t index = read_u16_guest(reader, addr + static_cast<uint32_t>(i * 2u));
            rgba[i] = palette_entry(transform_clut_index(index, clutformat_));
        }
        break;
    case 7: // GU_PSM_T32 (32-bit palette indices)
        for (size_t i = 0; i < count; ++i) {
            const uint32_t index = read_u32_(addr + static_cast<uint32_t>(i * 4u)) & 0xFFFFu;
            rgba[i] = palette_entry(transform_clut_index(index, clutformat_));
        }
        break;
    default:
        return false;
    }

    texture_rgba_ = std::move(rgba);
    texture_width_ = w;
    texture_height_ = h;
    texture_valid_ = true;
    return true;
}

bool SoftwareGeBackend::sample_texture(float u, float v, uint32_t& rgba) const {
    if (!texture_valid_ || texture_rgba_.empty() || texture_width_ == 0 || texture_height_ == 0) {
        return false;
    }
    const bool clamp_u = (texwrap_ & 1u) != 0u;
    const bool clamp_v = (texwrap_ & 0x100u) != 0u;
    auto texel_index = [](float t, uint32_t size, bool clamp) -> uint32_t {
        if (!std::isfinite(t)) {
            t = 0.0f;
        }
        if (clamp) {
            t = std::clamp(t, 0.0f, 1.0f);
        } else {
            t -= std::floor(t);
        }
        const int32_t idx = static_cast<int32_t>(std::floor(t * static_cast<float>(size)));
        return static_cast<uint32_t>(
            std::clamp<int32_t>(idx, 0, static_cast<int32_t>(size) - 1));
    };
    const uint32_t tx = texel_index(u, texture_width_, clamp_u);
    const uint32_t ty = texel_index(v, texture_height_, clamp_v);
    rgba = texture_rgba_[static_cast<size_t>(ty) * texture_width_ + tx];
    return true;
}

uint32_t SoftwareGeBackend::vertex_stride() const {
    uint32_t stride = 0;
    uint32_t max_align = 1;
    const uint32_t tex_fmt = vertex_type_ & 0x3u;
    const uint32_t col_fmt = (vertex_type_ >> 2) & 0x7u;
    const uint32_t nrm_fmt = (vertex_type_ >> 5) & 0x3u;
    const uint32_t pos_fmt = (vertex_type_ >> 7) & 0x3u;
    if (tex_fmt == 1) { stride += 2; max_align = std::max(max_align, 1u); }
    else if (tex_fmt == 2) { stride = (stride + 1u) & ~1u; stride += 4; max_align = std::max(max_align, 2u); }
    else if (tex_fmt == 3) { stride = (stride + 3u) & ~3u; stride += 8; max_align = std::max(max_align, 4u); }
    if (col_fmt == 7) { stride = (stride + 3u) & ~3u; stride += 4; max_align = std::max(max_align, 4u); }
    else if (col_fmt >= 4 && col_fmt <= 6) { stride = (stride + 1u) & ~1u; stride += 2; max_align = std::max(max_align, 2u); }
    if (nrm_fmt == 1) { stride += 3; }
    else if (nrm_fmt == 2) { stride = (stride + 1u) & ~1u; stride += 6; max_align = std::max(max_align, 2u); }
    else if (nrm_fmt == 3) { stride = (stride + 3u) & ~3u; stride += 12; max_align = std::max(max_align, 4u); }
    if (pos_fmt == 1) { stride += 3u; }
    else if (pos_fmt == 2) { stride = ((stride + 1u) & ~1u) + 6u; max_align = std::max(max_align, 2u); }
    else if (pos_fmt == 3) { stride = ((stride + 3u) & ~3u) + 12u; max_align = std::max(max_align, 4u); }
    stride = (stride + (max_align - 1u)) & ~(max_align - 1u);
    return stride;
}

bool SoftwareGeBackend::read_vertex(uint32_t addr, GeVertex& out, uint32_t& stride_bytes) const {
    if (!read_u32_) {
        return false;
    }
    const uint32_t tex_fmt = vertex_type_ & 0x3u;
    const uint32_t col_fmt = (vertex_type_ >> 2) & 0x7u;
    const uint32_t nrm_fmt = (vertex_type_ >> 5) & 0x3u;
    const uint32_t pos_fmt = (vertex_type_ >> 7) & 0x3u;

    uint32_t cur = addr;
    out.u = 0.0f;
    out.v = 0.0f;
    if (tex_fmt == 1) {
        // GU_TEXTURE_8BIT: two unsigned bytes scaled by 1/128.
        out.u = static_cast<float>(read_u8_guest(read_u32_, cur + 0u)) * (1.0f / 128.0f);
        out.v = static_cast<float>(read_u8_guest(read_u32_, cur + 1u)) * (1.0f / 128.0f);
        cur += 2;
    } else if (tex_fmt == 2) {
        // GU_TEXTURE_16BIT: two unsigned shorts scaled by 1/32768.
        out.u = static_cast<float>(read_u16_guest(read_u32_, cur + 0u)) * (1.0f / 32768.0f);
        out.v = static_cast<float>(read_u16_guest(read_u32_, cur + 2u)) * (1.0f / 32768.0f);
        cur += 4;
    } else if (tex_fmt == 3) {
        // GU_TEXTURE_32BITF: two floats.
        out.u = read_f32(read_u32_, cur + 0u);
        out.v = read_f32(read_u32_, cur + 4u);
        cur += 8;
    }

    out.color = 0xFFFFFFFFu;
    if (col_fmt == 7) {
        out.color = read_u32_(cur);
        cur += 4;
    } else if (col_fmt >= 4 && col_fmt <= 6) {
        const uint32_t word = read_u32_(cur & ~3u);
        const uint16_t raw16 = static_cast<uint16_t>((word >> ((cur & 2u) * 8u)) & 0xFFFFu);
        out.color = decode_color(col_fmt, raw16);
        cur += 2;
    }

    if (nrm_fmt == 1) cur += 3;
    else if (nrm_fmt == 2) cur += 6;
    else if (nrm_fmt == 3) cur += 12;

    if (pos_fmt == 3) {
        cur = (cur + 3u) & ~3u;
        out.x = read_f32(read_u32_, cur + 0);
        out.y = read_f32(read_u32_, cur + 4);
        out.z = read_f32(read_u32_, cur + 8);
        cur += 12;
    } else if (pos_fmt == 2) {
        cur = (cur + 1u) & ~1u;
        out.x = static_cast<float>(static_cast<int16_t>(read_u16_guest(read_u32_, cur + 0u)));
        out.y = static_cast<float>(static_cast<int16_t>(read_u16_guest(read_u32_, cur + 2u)));
        out.z = static_cast<float>(static_cast<int16_t>(read_u16_guest(read_u32_, cur + 4u)));
        cur += 6;
    } else if (pos_fmt == 1) {
        out.x = static_cast<float>(static_cast<int8_t>(read_u8_guest(read_u32_, cur + 0u)));
        out.y = static_cast<float>(static_cast<int8_t>(read_u8_guest(read_u32_, cur + 1u)));
        out.z = static_cast<float>(static_cast<int8_t>(read_u8_guest(read_u32_, cur + 2u)));
        cur += 3;
    } else {
        return false;
    }

    stride_bytes = cur - addr;
    return true;
}

void SoftwareGeBackend::on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr,
                                uint32_t iaddr) {
    ++prims_received_;
    if (!read_u32_ || vertex_count == 0 || vaddr == 0) {
        return;
    }

    if (texture_dirty_) {
        decode_texture();
    }

    const uint32_t index_fmt = (vertex_type_ >> 11) & 0x3u; // 1=u8, 2=u16
    const uint32_t stride = vertex_stride();
    if (stride == 0) {
        return;
    }

    std::vector<GeVertex> verts;
    verts.reserve(vertex_count);
    for (uint32_t i = 0; i < vertex_count; ++i) {
        uint32_t v_idx = i;
        if (index_fmt == 1 && iaddr != 0) {
            const uint32_t word = read_u32_((iaddr + i) & ~3u);
            v_idx = (word >> (((iaddr + i) & 3u) * 8u)) & 0xFFu;
        } else if (index_fmt == 2 && iaddr != 0) {
            const uint32_t byte_addr = iaddr + i * 2u;
            const uint32_t word = read_u32_(byte_addr & ~3u);
            v_idx = (word >> ((byte_addr & 2u) * 8u)) & 0xFFFFu;
        }
        GeVertex v;
        uint32_t s = 0;
        if (!read_vertex(vaddr + v_idx * stride, v, s)) {
            return;
        }
        verts.push_back(v);
    }

    const bool is_2d = (vertex_type_ & (1u << 23)) != 0u;
    auto emit_tri = [&](const GeVertex& a, const GeVertex& b, const GeVertex& c) {
        if (is_2d || !has_3d_transform_) draw_triangle(a, b, c);
        else transform_and_draw_triangle_3d(a, b, c);
    };

    switch (prim_type) {
    case 0: // GU_POINTS
        for (const auto& v : verts) {
            set_pixel(static_cast<int32_t>(v.x), static_cast<int32_t>(v.y), v.color);
        }
        break;
    case 1: // GU_LINES
        for (size_t i = 0; i + 1 < verts.size(); i += 2) {
            draw_line(static_cast<int32_t>(verts[i].x), static_cast<int32_t>(verts[i].y),
                      static_cast<int32_t>(verts[i + 1].x), static_cast<int32_t>(verts[i + 1].y),
                      verts[i + 1].color);
        }
        break;
    case 2: // GU_LINE_STRIP
        for (size_t i = 0; i + 1 < verts.size(); ++i) {
            draw_line(static_cast<int32_t>(verts[i].x), static_cast<int32_t>(verts[i].y),
                      static_cast<int32_t>(verts[i + 1].x), static_cast<int32_t>(verts[i + 1].y),
                      verts[i + 1].color);
        }
        break;
    case 3: // GU_TRIANGLES
        for (size_t i = 0; i + 2 < verts.size(); i += 3) {
            emit_tri(verts[i], verts[i + 1], verts[i + 2]);
        }
        break;
    case 4: // GU_TRIANGLE_STRIP
        for (size_t i = 0; i + 2 < verts.size(); ++i) {
            if ((i & 1) == 0) emit_tri(verts[i], verts[i + 1], verts[i + 2]);
            else emit_tri(verts[i + 1], verts[i], verts[i + 2]);
        }
        break;
    case 5: // GU_TRIANGLE_FAN
        for (size_t i = 1; i + 1 < verts.size(); ++i) {
            emit_tri(verts[0], verts[i], verts[i + 1]);
        }
        break;
    case 6: // GU_SPRITES
        for (size_t i = 0; i + 1 < verts.size(); i += 2) {
            if (texture_enabled_ && texture_valid_) {
                const GeVertex& a = verts[i];
                const GeVertex& b = verts[i + 1];
                const int32_t lx = std::max<int32_t>(std::max<int32_t>(0, scissor_x0_),
                                                     static_cast<int32_t>(std::min(a.x, b.x)));
                const int32_t rx = std::min<int32_t>(std::min<int32_t>(static_cast<int32_t>(width_), scissor_x1_ + 1),
                                                     static_cast<int32_t>(std::max(a.x, b.x)));
                const int32_t ty = std::max<int32_t>(std::max<int32_t>(0, scissor_y0_),
                                                     static_cast<int32_t>(std::min(a.y, b.y)));
                const int32_t by = std::min<int32_t>(std::min<int32_t>(static_cast<int32_t>(height_), scissor_y1_ + 1),
                                                     static_cast<int32_t>(std::max(a.y, b.y)));
                const float dx = b.x - a.x;
                const float dy = b.y - a.y;
                const uint32_t vc = b.color;
                for (int32_t y = ty; y < by; ++y) {
                    const float tyf = (dy != 0.0f) ? ((static_cast<float>(y) + 0.5f - a.y) / dy) : 0.0f;
                    const float v = a.v + (b.v - a.v) * tyf;
                    for (int32_t x = lx; x < rx; ++x) {
                        const float txf = (dx != 0.0f) ? ((static_cast<float>(x) + 0.5f - a.x) / dx) : 0.0f;
                        const float u = a.u + (b.u - a.u) * txf;
                        uint32_t texel = 0xFFFFFFFFu;
                        if (sample_texture(u, v, texel)) {
                            const uint32_t r = (((texel >> 0) & 0xFFu) * ((vc >> 0) & 0xFFu)) / 255u;
                            const uint32_t g = (((texel >> 8) & 0xFFu) * ((vc >> 8) & 0xFFu)) / 255u;
                            const uint32_t bl = (((texel >> 16) & 0xFFu) * ((vc >> 16) & 0xFFu)) / 255u;
                            const uint32_t al = (((texel >> 24) & 0xFFu) * ((vc >> 24) & 0xFFu)) / 255u;
                            set_pixel(x, y, (al << 24) | (bl << 16) | (g << 8) | r);
                        }
                    }
                }
            } else {
                fill_rect(static_cast<int32_t>(verts[i].x), static_cast<int32_t>(verts[i].y),
                          static_cast<int32_t>(verts[i + 1].x), static_cast<int32_t>(verts[i + 1].y),
                          verts[i + 1].color);
            }
        }
        break;
    default:
        break;
    }
}

void SoftwareGeBackend::on_finish() { ++frames_finished_; }

void SoftwareGeBackend::clear(uint32_t rgba, float depth) {
    std::fill(fb_.begin(), fb_.end(), rgba);
    std::fill(z_buf_.begin(), z_buf_.end(), depth);
}

void SoftwareGeBackend::set_pixel(int32_t x, int32_t y, uint32_t rgba) {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ ||
        static_cast<uint32_t>(y) >= height_) {
        return;
    }
    if (x < scissor_x0_ || x > scissor_x1_ || y < scissor_y0_ || y > scissor_y1_) {
        return;
    }
    const size_t idx = static_cast<size_t>(y) * width_ + static_cast<size_t>(x);
    if (blend_enabled_) {
        const uint32_t src_a = (rgba >> 24) & 0xFFu;
        const uint32_t inv_a = 255u - src_a;
        const uint32_t dst = fb_[idx];
        const uint32_t r = (((rgba >> 0) & 0xFFu) * src_a + ((dst >> 0) & 0xFFu) * inv_a) / 255u;
        const uint32_t g = (((rgba >> 8) & 0xFFu) * src_a + ((dst >> 8) & 0xFFu) * inv_a) / 255u;
        const uint32_t b = (((rgba >> 16) & 0xFFu) * src_a + ((dst >> 16) & 0xFFu) * inv_a) / 255u;
        const uint32_t a = std::min<uint32_t>(255u, src_a + (((dst >> 24) & 0xFFu) * inv_a) / 255u);
        fb_[idx] = (a << 24) | (b << 16) | (g << 8) | r;
    } else {
        fb_[idx] = rgba;
    }
    ++pixels_written_;
}

void SoftwareGeBackend::set_pixel_depth(int32_t x, int32_t y, float z, uint32_t rgba) {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ ||
        static_cast<uint32_t>(y) >= height_) {
        return;
    }
    if (x < scissor_x0_ || x > scissor_x1_ || y < scissor_y0_ || y > scissor_y1_) {
        return;
    }
    const size_t idx = static_cast<size_t>(y) * width_ + static_cast<size_t>(x);
    if (z_test_enabled_) {
        if (z > z_buf_[idx]) return;
        z_buf_[idx] = z;
    }
    set_pixel(x, y, rgba);
}

uint32_t SoftwareGeBackend::get_pixel(int32_t x, int32_t y) const {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ ||
        static_cast<uint32_t>(y) >= height_) {
        return 0;
    }
    return fb_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)];
}

void SoftwareGeBackend::fill_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba) {
    const int32_t lx = std::max<int32_t>(std::max<int32_t>(0, scissor_x0_), std::min(x0, x1));
    const int32_t rx = std::min<int32_t>(std::min<int32_t>(static_cast<int32_t>(width_), scissor_x1_ + 1), std::max(x0, x1));
    const int32_t ty = std::max<int32_t>(std::max<int32_t>(0, scissor_y0_), std::min(y0, y1));
    const int32_t by = std::min<int32_t>(std::min<int32_t>(static_cast<int32_t>(height_), scissor_y1_ + 1), std::max(y0, y1));
    for (int32_t y = ty; y < by; ++y) {
        for (int32_t x = lx; x < rx; ++x) {
            fb_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)] = rgba;
            ++pixels_written_;
        }
    }
}

void SoftwareGeBackend::draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba) {
    int32_t dx = std::abs(x1 - x0);
    int32_t dy = -std::abs(y1 - y0);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;
    while (true) {
        set_pixel(x0, y0, rgba);
        if (x0 == x1 && y0 == y1) break;
        const int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void SoftwareGeBackend::transform_and_draw_triangle_3d(
    const GeVertex& v0, const GeVertex& v1, const GeVertex& v2) {
    struct ClipVert {
        float x, y, z, w;
        float u, v;
        uint32_t color;
    };
    auto mul_3x4 = [](const std::array<float, 12>& m, float x, float y, float z,
                      float& ox, float& oy, float& oz) {
        ox = m[0] * x + m[3] * y + m[6] * z + m[9];
        oy = m[1] * x + m[4] * y + m[7] * z + m[10];
        oz = m[2] * x + m[5] * y + m[8] * z + m[11];
    };
    auto to_clip = [&](const GeVertex& gv) -> ClipVert {
        float wx, wy, wz, ex, ey, ez;
        mul_3x4(world_mtx_, gv.x, gv.y, gv.z, wx, wy, wz);
        mul_3x4(view_mtx_, wx, wy, wz, ex, ey, ez);
        const auto& p = proj_mtx_;
        ClipVert c;
        c.x = p[0] * ex + p[4] * ey + p[8] * ez + p[12];
        c.y = p[1] * ex + p[5] * ey + p[9] * ez + p[13];
        c.z = p[2] * ex + p[6] * ey + p[10] * ez + p[14];
        c.w = p[3] * ex + p[7] * ey + p[11] * ez + p[15];
        c.u = gv.u;
        c.v = gv.v;
        c.color = gv.color;
        return c;
    };
    auto lerp_col = [](uint32_t a, uint32_t b, float t) -> uint32_t {
        auto ch = [&](uint32_t sh) -> uint32_t {
            const float ca = static_cast<float>((a >> sh) & 0xFFu);
            const float cb = static_cast<float>((b >> sh) & 0xFFu);
            return static_cast<uint32_t>(std::clamp(ca + (cb - ca) * t, 0.0f, 255.0f));
        };
        return (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
    };

    // Sutherland-Hodgman clip against near plane w >= kNearW.
    constexpr float kNearW = 0.05f;
    ClipVert poly[4] = {to_clip(v0), to_clip(v1), to_clip(v2)};
    int n_in = 3;
    ClipVert clipped[6];
    int n_out = 0;
    for (int i = 0; i < n_in; ++i) {
        const ClipVert& a = poly[i];
        const ClipVert& b = poly[(i + 1) % n_in];
        const bool a_in = a.w >= kNearW;
        const bool b_in = b.w >= kNearW;
        if (a_in && b_in) {
            clipped[n_out++] = b;
        } else if (a_in && !b_in) {
            const float t = (kNearW - a.w) / (b.w - a.w);
            clipped[n_out++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                a.z + (b.z - a.z) * t, kNearW,
                                a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
                                lerp_col(a.color, b.color, t)};
        } else if (!a_in && b_in) {
            const float t = (kNearW - a.w) / (b.w - a.w);
            clipped[n_out++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                a.z + (b.z - a.z) * t, kNearW,
                                a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
                                lerp_col(a.color, b.color, t)};
            clipped[n_out++] = b;
        }
    }
    if (n_out < 3) return;

    auto to_screen = [&](const ClipVert& c) -> GeVertex {
        const float inv_w = 1.0f / c.w;
        const float nx = c.x * inv_w;
        const float ny = c.y * inv_w;
        const float nz = c.z * inv_w;
        GeVertex sv;
        sv.x = vp_x_pos_ + nx * vp_x_scale_ - offset_x_;
        sv.y = vp_y_pos_ + ny * vp_y_scale_ - offset_y_;
        sv.z = vp_z_pos_ + nz * vp_z_scale_;
        sv.u = c.u;
        sv.v = c.v;
        sv.inv_w = inv_w;
        sv.color = c.color;
        return sv;
    };

    const GeVertex s0 = to_screen(clipped[0]);
    for (int i = 1; i + 1 < n_out; ++i) {
        draw_triangle(s0, to_screen(clipped[i]), to_screen(clipped[i + 1]));
    }
}

void SoftwareGeBackend::draw_triangle(const GeVertex& v0, const GeVertex& v1, const GeVertex& v2) {
    const int32_t min_x = std::max<int32_t>(std::max<int32_t>(0, scissor_x0_),
                                            static_cast<int32_t>(std::min({v0.x, v1.x, v2.x})));
    const int32_t max_x = std::min<int32_t>(std::min<int32_t>(static_cast<int32_t>(width_) - 1, scissor_x1_),
                                            static_cast<int32_t>(std::max({v0.x, v1.x, v2.x})));
    const int32_t min_y = std::max<int32_t>(std::max<int32_t>(0, scissor_y0_),
                                            static_cast<int32_t>(std::min({v0.y, v1.y, v2.y})));
    const int32_t max_y = std::min<int32_t>(std::min<int32_t>(static_cast<int32_t>(height_) - 1, scissor_y1_),
                                            static_cast<int32_t>(std::max({v0.y, v1.y, v2.y})));

    const float area = edge_fn(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y);
    if (area == 0.0f) return;
    const bool ccw = (area > 0.0f);
    const bool use_texture = texture_valid_ && !texture_rgba_.empty() &&
                             ((vertex_type_ & 0x3u) != 0u);

    for (int32_t y = min_y; y <= max_y; ++y) {
        for (int32_t x = min_x; x <= max_x; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;
            const float w0 = edge_fn(v1.x, v1.y, v2.x, v2.y, px, py);
            const float w1 = edge_fn(v2.x, v2.y, v0.x, v0.y, px, py);
            const float w2 = edge_fn(v0.x, v0.y, v1.x, v1.y, px, py);
            const bool inside = ccw ? (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f)
                                    : (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f);
            if (inside) {
                const float inv_area = 1.0f / area;
                const float b0 = std::clamp(w0 * inv_area, 0.0f, 1.0f);
                const float b1 = std::clamp(w1 * inv_area, 0.0f, 1.0f);
                const float b2 = std::clamp(w2 * inv_area, 0.0f, 1.0f);
                const float z = b0 * v0.z + b1 * v1.z + b2 * v2.z;
                auto lerp_ch = [&](uint32_t shift) -> uint32_t {
                    const float c0 = static_cast<float>((v0.color >> shift) & 0xFFu);
                    const float c1 = static_cast<float>((v1.color >> shift) & 0xFFu);
                    const float c2 = static_cast<float>((v2.color >> shift) & 0xFFu);
                    return static_cast<uint32_t>(std::clamp(b0 * c0 + b1 * c1 + b2 * c2, 0.0f, 255.0f));
                };
                uint32_t col = (lerp_ch(24) << 24) | (lerp_ch(16) << 16) |
                               (lerp_ch(8) << 8) | lerp_ch(0);
                if (use_texture) {
                    const float q0 = b0 * v0.inv_w;
                    const float q1 = b1 * v1.inv_w;
                    const float q2 = b2 * v2.inv_w;
                    const float q_sum = q0 + q1 + q2;
                    const float u = (q_sum > 0.0f) ? ((q0 * v0.u + q1 * v1.u + q2 * v2.u) / q_sum)
                                                   : (b0 * v0.u + b1 * v1.u + b2 * v2.u);
                    const float v = (q_sum > 0.0f) ? ((q0 * v0.v + q1 * v1.v + q2 * v2.v) / q_sum)
                                                   : (b0 * v0.v + b1 * v1.v + b2 * v2.v);
                    uint32_t texel = 0;
                    if (sample_texture(u, v, texel)) {
                        const uint32_t tfx = tex_func_ & 0x7u;
                        const bool rgba_tcc = ((tex_func_ >> 8) & 0x1u) != 0u;
                        if (tfx == 3u) { // GU_TFX_REPLACE
                            col = rgba_tcc ? texel : ((col & 0xFF000000u) | (texel & 0x00FFFFFFu));
                        } else {
                            // GU_TFX_MODULATE (default)
                            auto mod = [](uint32_t a, uint32_t b) -> uint32_t {
                                return (a * b) / 255u;
                            };
                            col = (mod((col >> 24) & 0xFFu, (texel >> 24) & 0xFFu) << 24) |
                                  (mod((col >> 16) & 0xFFu, (texel >> 16) & 0xFFu) << 16) |
                                  (mod((col >> 8) & 0xFFu, (texel >> 8) & 0xFFu) << 8) |
                                  mod((col >> 0) & 0xFFu, (texel >> 0) & 0xFFu);
                        }
                    }
                }
                set_pixel_depth(x, y, z, col);
            }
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
