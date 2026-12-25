#pragma once

#include "gpu/ge_backend.hpp"

#include <cstdint>
#include <vector>

namespace anypsp::gpu {

/// Unswizzles a PSP 16-byte x 8-row block texture into linear row-major layout.
std::vector<uint8_t> unswizzle_16x8(const uint8_t* src, uint32_t row_bytes, uint32_t height);

/// Decodes a 4-bit paletted (GU_PSM_T4) texture to RGBA8888 using a 16-entry RGBA8888 CLUT.
std::vector<uint32_t> decode_clut_t4(const uint8_t* indices, uint32_t width, uint32_t height,
                                     const uint32_t* clut16);

/// Decodes an 8-bit paletted (GU_PSM_T8) texture to RGBA8888 using a 256-entry RGBA8888 CLUT.
std::vector<uint32_t> decode_clut_t8(const uint8_t* indices, uint32_t width, uint32_t height,
                                     const uint32_t* clut256);

/// Headless software rasterizer backend (default PSP resolution: 480x272 RGBA8888).
class SoftwareGeBackend final : public GeBackend {
public:
    explicit SoftwareGeBackend(uint32_t width = 480, uint32_t height = 272);

    void on_command(const GeCommand& cmd) override;
    void on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr,
                 uint32_t iaddr) override;
    void on_finish() override;

    void clear(uint32_t rgba);
    void set_pixel(int32_t x, int32_t y, uint32_t rgba);
    uint32_t get_pixel(int32_t x, int32_t y) const;
    void fill_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba);

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t prims_received() const { return prims_received_; }
    uint32_t frames_finished() const { return frames_finished_; }
    const std::vector<uint32_t>& framebuffer() const { return fb_; }

private:
    uint32_t width_ = 480;
    uint32_t height_ = 272;
    uint32_t prims_received_ = 0;
    uint32_t frames_finished_ = 0;
    uint32_t vertex_type_ = 0;
    std::vector<uint32_t> fb_;
};

} // namespace anypsp::gpu
