#pragma once

#include "gpu/ge_backend.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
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

struct GeVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint32_t color = 0xFFFFFFFFu;
};

/// Headless software rasterizer backend (default PSP resolution: 480x272 RGBA8888).
class SoftwareGeBackend final : public GeBackend {
public:
    explicit SoftwareGeBackend(uint32_t width = 480, uint32_t height = 272);

    /// Supplies a guest-memory word reader so on_prim() can decode real vertex/index buffers.
    void set_memory_reader(std::function<uint32_t(uint32_t)> read_u32);

    void on_command(const GeCommand& cmd) override;
    void on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr,
                 uint32_t iaddr) override;
    void on_finish() override;

    void clear(uint32_t rgba, float depth = 1.0f);
    void set_pixel(int32_t x, int32_t y, uint32_t rgba);
    void set_pixel_depth(int32_t x, int32_t y, float z, uint32_t rgba);
    void set_blend_enabled(bool enabled) { blend_enabled_ = enabled; }
    void set_z_test_enabled(bool enabled) { z_test_enabled_ = enabled; }
    bool blend_enabled() const { return blend_enabled_; }
    bool z_test_enabled() const { return z_test_enabled_; }
    uint32_t get_pixel(int32_t x, int32_t y) const;
    void fill_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba);
    void draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgba);
    void draw_triangle(const GeVertex& v0, const GeVertex& v1, const GeVertex& v2);
    bool save_ppm(const std::string& path) const;

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t prims_received() const { return prims_received_; }
    uint32_t frames_finished() const { return frames_finished_; }
    uint32_t pixels_written() const { return pixels_written_; }
    const std::vector<uint32_t>& framebuffer() const { return fb_; }
    const std::array<float, 12>& world_matrix() const { return world_mtx_; }
    const std::array<float, 12>& view_matrix() const { return view_mtx_; }
    const std::array<float, 16>& proj_matrix() const { return proj_mtx_; }

private:
    bool read_vertex(uint32_t addr, GeVertex& out, uint32_t& stride_bytes) const;
    uint32_t vertex_stride() const;
    uint32_t decode_color(uint32_t col_fmt, uint32_t raw) const;

    uint32_t width_ = 480;
    uint32_t height_ = 272;
    uint32_t prims_received_ = 0;
    uint32_t frames_finished_ = 0;
    uint32_t pixels_written_ = 0;
    uint32_t vertex_type_ = 0;
    uint32_t world_idx_ = 0;
    uint32_t view_idx_ = 0;
    uint32_t proj_idx_ = 0;
    std::array<float, 12> world_mtx_{};
    std::array<float, 12> view_mtx_{};
    std::array<float, 16> proj_mtx_{};
    std::function<uint32_t(uint32_t)> read_u32_;
    std::vector<uint32_t> fb_;
    std::vector<float> z_buf_;
    bool blend_enabled_ = false;
    bool z_test_enabled_ = false;
};

} // namespace anypsp::gpu
