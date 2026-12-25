#include "gpu/software_rasterizer.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace anypsp::gpu {
namespace {

float read_f32(const std::function<uint32_t(uint32_t)>& read_u32, uint32_t addr) {
    const uint32_t bits = read_u32(addr);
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
    : width_(width), height_(height), fb_(static_cast<size_t>(width) * height, 0) {}

void SoftwareGeBackend::set_memory_reader(std::function<uint32_t(uint32_t)> read_u32) {
    read_u32_ = std::move(read_u32);
}

void SoftwareGeBackend::on_command(const GeCommand& cmd) {
    if (static_cast<GeCmd>(cmd.opcode) == GeCmd::VertexType) {
        vertex_type_ = cmd.data;
    }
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
    // Skip texture coords (2 components)
    if (tex_fmt == 1) cur += 2;
    else if (tex_fmt == 2) cur += 4;
    else if (tex_fmt == 3) cur += 8;

    // Color
    out.color = 0xFFFFFFFFu;
    if (col_fmt == 7) { // GU_COLOR_8888
        out.color = read_u32_(cur);
        cur += 4;
    } else if (col_fmt >= 4 && col_fmt <= 6) {
        cur += 2;
    }

    // Skip normal (3 components)
    if (nrm_fmt == 1) cur += 3;
    else if (nrm_fmt == 2) cur += 6;
    else if (nrm_fmt == 3) cur += 12;

    // Align position
    if (pos_fmt == 3) { // GU_VERTEX_32BITF
        cur = (cur + 3u) & ~3u;
        out.x = read_f32(read_u32_, cur + 0);
        out.y = read_f32(read_u32_, cur + 4);
        out.z = read_f32(read_u32_, cur + 8);
        cur += 12;
    } else if (pos_fmt == 2) { // GU_VERTEX_16BIT
        cur = (cur + 1u) & ~1u;
        const uint32_t xy = read_u32_(cur);
        out.x = static_cast<float>(static_cast<int16_t>(xy & 0xFFFFu));
        out.y = static_cast<float>(static_cast<int16_t>((xy >> 16) & 0xFFFFu));
        const uint32_t z = read_u32_(cur + 4);
        out.z = static_cast<float>(static_cast<int16_t>(z & 0xFFFFu));
        cur += 6;
    } else {
        return false;
    }

    stride_bytes = cur - addr;
    return true;
}

void SoftwareGeBackend::on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr,
                                uint32_t /*iaddr*/) {
    ++prims_received_;
    if (!read_u32_ || vertex_count == 0 || vaddr == 0) {
        return;
    }

    std::vector<GeVertex> verts;
    verts.reserve(vertex_count);
    uint32_t cur = vaddr;
    for (uint32_t i = 0; i < vertex_count; ++i) {
        GeVertex v;
        uint32_t stride = 0;
        if (!read_vertex(cur, v, stride) || stride == 0) {
            return;
        }
        verts.push_back(v);
        cur += stride;
    }

    if (prim_type == 3) { // GU_TRIANGLES
        for (size_t i = 0; i + 2 < verts.size(); i += 3) {
            draw_triangle(verts[i], verts[i + 1], verts[i + 2]);
        }
    } else if (prim_type == 4) { // GU_TRIANGLE_STRIP
        for (size_t i = 0; i + 2 < verts.size(); ++i) {
            if ((i & 1) == 0) draw_triangle(verts[i], verts[i + 1], verts[i + 2]);
            else draw_triangle(verts[i + 1], verts[i], verts[i + 2]);
        }
    } else if (prim_type == 6) { // GU_SPRITES
        for (size_t i = 0; i + 1 < verts.size(); i += 2) {
            fill_rect(static_cast<int32_t>(verts[i].x), static_cast<int32_t>(verts[i].y),
                      static_cast<int32_t>(verts[i + 1].x), static_cast<int32_t>(verts[i + 1].y),
                      verts[i + 1].color);
        }
    }
}

void SoftwareGeBackend::on_finish() {
    ++frames_finished_;
}

void SoftwareGeBackend::clear(uint32_t rgba) {
    std::fill(fb_.begin(), fb_.end(), rgba);
}

void SoftwareGeBackend::set_pixel(int32_t x, int32_t y, uint32_t rgba) {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ ||
        static_cast<uint32_t>(y) >= height_) {
        return;
    }
    fb_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)] = rgba;
    ++pixels_written_;
}

uint32_t SoftwareGeBackend::get_pixel(int32_t x, int32_t y) const {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ ||
        static_cast<uint32_t>(y) >= height_) {
        return 0;
    }
    return fb_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)];
}

void SoftwareGeBackend::fill_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba) {
    const int32_t lx = std::max<int32_t>(0, std::min(x0, x1));
    const int32_t rx = std::min<int32_t>(static_cast<int32_t>(width_), std::max(x0, x1));
    const int32_t ty = std::max<int32_t>(0, std::min(y0, y1));
    const int32_t by = std::min<int32_t>(static_cast<int32_t>(height_), std::max(y0, y1));
    for (int32_t y = ty; y < by; ++y) {
        for (int32_t x = lx; x < rx; ++x) {
            fb_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)] = rgba;
            ++pixels_written_;
        }
    }
}

void SoftwareGeBackend::draw_triangle(const GeVertex& v0, const GeVertex& v1, const GeVertex& v2) {
    const int32_t min_x = std::max<int32_t>(0, static_cast<int32_t>(std::min({v0.x, v1.x, v2.x})));
    const int32_t max_x = std::min<int32_t>(static_cast<int32_t>(width_) - 1,
                                            static_cast<int32_t>(std::max({v0.x, v1.x, v2.x})));
    const int32_t min_y = std::max<int32_t>(0, static_cast<int32_t>(std::min({v0.y, v1.y, v2.y})));
    const int32_t max_y = std::min<int32_t>(static_cast<int32_t>(height_) - 1,
                                            static_cast<int32_t>(std::max({v0.y, v1.y, v2.y})));

    const float area = edge_fn(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y);
    if (area == 0.0f) {
        return;
    }
    const bool ccw = (area > 0.0f);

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
                set_pixel(x, y, v0.color);
            }
        }
    }
}

bool SoftwareGeBackend::save_ppm(const std::string& path) const {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return false;
    }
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
