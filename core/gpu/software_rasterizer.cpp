#include "gpu/software_rasterizer.hpp"

#include <algorithm>
#include <cstring>

namespace anypsp::gpu {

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

void SoftwareGeBackend::on_command(const GeCommand& cmd) {
    if (static_cast<GeCmd>(cmd.opcode) == GeCmd::VertexType) {
        vertex_type_ = cmd.data;
    }
}

void SoftwareGeBackend::on_prim(uint32_t, uint32_t, uint32_t, uint32_t) {
    ++prims_received_;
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
        }
    }
}

} // namespace anypsp::gpu
