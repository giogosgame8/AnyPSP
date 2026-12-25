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

/// Decodes a GE 16-bit RGB565 pixel (GU_PSM_5650 / CLUT 5650) to RGBA8888 (opaque).
uint32_t decode_rgb565(uint16_t raw);

/// Decodes a GE 16-bit RGBA5551 pixel (GU_PSM_5551 / CLUT 5551) to RGBA8888.
uint32_t decode_rgba5551(uint16_t raw);

/// Decodes a GE 16-bit RGBA4444 pixel (GU_PSM_4444 / CLUT 4444) to RGBA8888.
uint32_t decode_rgba4444(uint16_t raw);

/// Transforms a raw texel index with CLUTFORMAT's shift (bits 2-6), mask (bits 8-15) and
/// start position (bits 16-20, in 16-entry units), wrapping inside the 1 KiB CLUT buffer.
uint32_t transform_clut_index(uint32_t index, uint32_t clut_format);

struct GeVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint32_t color = 0xFFFFFFFFu;
    float u = 0.0f; // normalized texture coordinate (S)
    float v = 0.0f; // normalized texture coordinate (T)
    float inv_w = 1.0f; // reciprocal clip W for perspective-correct UV interpolation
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
    void set_scissor(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
        scissor_x0_ = x0; scissor_y0_ = y0; scissor_x1_ = x1; scissor_y1_ = y1;
    }
    bool blend_enabled() const { return blend_enabled_; }
    bool z_test_enabled() const { return z_test_enabled_; }
    bool texture_enabled() const { return texture_enabled_; }
    bool texture_valid() const { return texture_valid_; }
    uint32_t texture_width() const { return texture_width_; }
    uint32_t texture_height() const { return texture_height_; }
    const std::vector<uint32_t>& texture_rgba() const { return texture_rgba_; }

    /// Samples the currently decoded texture at normalized (u, v) with the GE wrap mode.
    bool sample_texture(float u, float v, uint32_t& rgba) const;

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
    void transform_and_draw_triangle_3d(const GeVertex& v0, const GeVertex& v1, const GeVertex& v2);
    uint32_t vertex_stride() const;
    uint32_t decode_color(uint32_t col_fmt, uint32_t raw) const;
    bool decode_texture();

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
    bool has_3d_transform_ = false;
    float vp_x_scale_ = 240.0f;
    float vp_y_scale_ = -136.0f;
    float vp_z_scale_ = 0.5f;
    float vp_x_pos_ = 2048.0f;
    float vp_y_pos_ = 2048.0f;
    float vp_z_pos_ = 0.5f;
    float offset_x_ = 1808.0f;
    float offset_y_ = 1912.0f;
    uint32_t tex_func_ = 0; // 0=modulate, 1=decal, 2=blend, 3=replace, 4=add
    std::function<uint32_t(uint32_t)> read_u32_;
    std::vector<uint32_t> fb_;
    std::vector<float> z_buf_;
    bool blend_enabled_ = false;
    bool z_test_enabled_ = false;
    int32_t scissor_x0_ = 0;
    int32_t scissor_y0_ = 0;
    int32_t scissor_x1_ = 479;
    int32_t scissor_y1_ = 271;

    // GE texture state (mip level 0).
    bool texture_enabled_ = false;
    uint32_t texaddr0_ = 0;      // TEXADDR0 low 24 bits (16-byte aligned)
    uint32_t texbufwidth0_ = 0;  // TEXBUFWIDTH0 raw: buf width | address upper bits << 16
    uint32_t texsize0_ = 0;      // TEXSIZE0 raw: log2(width) | log2(height) << 8
    uint32_t texformat_ = 0;     // TEXFORMAT bits 0-3
    uint32_t clutaddr_ = 0;      // CLUTADDR low 24 bits (16-byte aligned)
    uint32_t clutaddrupper_ = 0; // CLUTADDRUPPER raw (address upper bits << 16)
    uint32_t clutformat_ = 0;    // CLUTFORMAT raw (bits 0-1 = palette format)
    uint32_t texwrap_ = 0;       // bit 0 = clamp S, bit 8 = clamp T
    uint32_t texfilter_ = 0;     // raw (nearest sampling only)
    uint32_t texmode_ = 0;       // raw (linear texture layout only)
    uint32_t texmapmode_ = 0;    // raw (explicit UVs only)
    bool texture_dirty_ = true;
    bool texture_valid_ = false;
    uint32_t texture_width_ = 0;
    uint32_t texture_height_ = 0;
    std::vector<uint32_t> texture_rgba_;
};

} // namespace anypsp::gpu
