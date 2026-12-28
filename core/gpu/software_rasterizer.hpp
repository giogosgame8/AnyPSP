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

/// Bytes per vertex (including all morph targets) for a VERTEXTYPE value.
uint32_t ge_vertex_size(uint32_t vertex_type);

struct GeVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint32_t color = 0xFFFFFFFFu;
    float u = 0.0f; // normalized texture coordinate (S)
    float v = 0.0f; // normalized texture coordinate (T)
    float inv_w = 1.0f; // reciprocal clip W for perspective-correct UV interpolation
    float nx = 0.0f;
    float ny = 0.0f;
    float nz = 0.0f;
    bool has_color = true; // false: use the material color
};

/// Software GE renderer. With set_host_memory() and a FRAMEBUFPTR command it draws
/// into the guest's own color/depth buffers in VRAM; otherwise it draws into an
/// internal RGBA8888 surface (default PSP resolution: 480x272).
class SoftwareGeBackend final : public GeBackend {
public:
    explicit SoftwareGeBackend(uint32_t width = 480, uint32_t height = 272);

    /// Supplies a guest-memory word reader so on_prim() can decode real vertex/index buffers.
    void set_memory_reader(std::function<uint32_t(uint32_t)> read_u32);

    /// Gives direct access to guest memory. The callback returns nullptr for ranges
    /// that are not mapped.
    void set_host_memory(std::function<uint8_t*(uint32_t, size_t)> host);
    bool renders_to_memory() const { return host_ && target_bound_; }

    void on_command(const GeCommand& cmd) override;
    void on_prim(uint32_t prim_type, uint32_t vertex_count, uint32_t vaddr,
                 uint32_t iaddr) override;
    void on_curve(bool spline, uint32_t data, uint32_t vaddr, uint32_t iaddr) override;
    bool on_bounding_box(uint32_t vertex_count, uint32_t vaddr, uint32_t iaddr) override;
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
    uint32_t texture_width() const { return mips_[0].width; }
    uint32_t texture_height() const { return mips_[0].height; }
    const std::vector<uint32_t>& texture_rgba() const { return mips_[0].rgba; }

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
    struct ClipVertex {
        float x = 0, y = 0, z = 0, w = 1;
        float u = 0, v = 0, q = 1;
        float fog = 1;
        std::array<float, 4> color{};
        std::array<float, 3> specular{};
    };
    /// Texture coordinates are premultiplied by q for perspective correction.
    struct ScreenVertex {
        float x = 0, y = 0, z = 0;
        float u = 0, v = 0, q = 1;
        float fog = 1;
        std::array<float, 4> color{};
        std::array<float, 3> specular{};
    };
    struct MipLevel {
        uint32_t width = 0; // stored texels, at most 512 in each direction
        uint32_t height = 0;
        std::vector<uint32_t> rgba;
    };
    /// How a primitive reads its texture. `level` counts sixteenths of a mip level.
    struct Sampling {
        int32_t level = 0;
        bool per_pixel = false; // the level changes inside the primitive
        std::array<float, 6> gradient{}; // of u, v and q in x, then in y
    };
    struct Target {
        uint8_t* color = nullptr; // null: internal surface
        uint8_t* depth = nullptr;
        uint32_t color_stride = 0; // bytes
        uint32_t depth_stride = 0; // bytes
        uint32_t format = 3;
        int32_t columns = 0;
        int32_t rows = 0;
    };

    bool fetch(uint32_t addr, void* dst, size_t size) const;
    bool store_bytes(uint32_t addr, const uint8_t* src, size_t size);
    void immediate_vertex(uint32_t data);
    bool in_drawing_space(const ScreenVertex& v) const;
    float reg_float(uint32_t index) const;
    bool shade_mode_set() const { return has_3d_transform_ && target_bound_; }
    uint32_t clut_address() const;
    void transfer_block();
    void bind_target();
    uint8_t* depth_pixel(int32_t x, int32_t y);
    bool read_vertex(uint32_t addr, GeVertex& out);
    bool read_vertices(uint32_t count, uint32_t vaddr, uint32_t iaddr, std::vector<GeVertex>& out);
    void draw_vertices(uint32_t prim_type, const std::vector<GeVertex>& verts);
    void light_vertex(const GeVertex& in, const std::array<float, 3>& world, const std::array<float, 3>& normal,
                      ClipVertex& out) const;
    ClipVertex to_clip(const GeVertex& in) const;
    ScreenVertex to_screen(const ClipVertex& c) const;
    ScreenVertex from_through(const GeVertex& in) const;
    static ScreenVertex blend_vertices(const ScreenVertex& a, const ScreenVertex& b, const ScreenVertex& c,
                                       float wa, float wb, float wc);
    void clip_triangle(const ClipVertex (&in)[3]);
    void fill_triangle(const ScreenVertex& a, const ScreenVertex& b, const ScreenVertex& c, bool cull);
    void fill_sprite(const ScreenVertex& a, const ScreenVertex& b);
    void fill_line(const ScreenVertex& a, const ScreenVertex& b);
    void draw_fragment(int32_t x, int32_t y, const ScreenVertex& f, const Sampling& sampling);
    void write_pixel(int32_t x, int32_t y, float z, uint32_t src);
    int32_t mip_level(float texels_per_pixel) const;
    uint32_t texture_color(float u, float v, int32_t level) const;
    uint32_t sample_mip(const MipLevel& mip, float u, float v, bool linear) const;
    uint32_t decode_color(uint32_t col_fmt, uint32_t raw) const;
    bool decode_texture();
    bool decode_mip(uint32_t level, MipLevel& mip) const;

    uint32_t width_ = 480;
    uint32_t height_ = 272;
    uint32_t prims_received_ = 0;
    uint32_t frames_finished_ = 0;
    uint32_t pixels_written_ = 0;
    uint32_t vertex_type_ = 0;
    uint32_t bone_idx_ = 0;
    uint32_t world_idx_ = 0;
    uint32_t view_idx_ = 0;
    uint32_t proj_idx_ = 0;
    uint32_t texgen_idx_ = 0;
    std::array<uint32_t, 256> regs_{}; // last 24-bit payload of every GE command
    std::array<float, 96> bone_mtx_{};
    std::array<float, 12> world_mtx_{};
    std::array<float, 12> view_mtx_{};
    std::array<float, 12> texgen_mtx_{};
    std::array<float, 16> proj_mtx_{};
    bool has_3d_transform_ = false;
    std::vector<ScreenVertex> immediate_; // vertices given by commands instead of memory
    uint32_t immediate_type_ = 0;
    bool through_ = false; // current primitive uses screen coordinates
    float vp_x_scale_ = 240.0f;
    float vp_y_scale_ = -136.0f;
    float vp_z_scale_ = 0.5f;
    float vp_x_pos_ = 2048.0f;
    float vp_y_pos_ = 2048.0f;
    float vp_z_pos_ = 0.5f;
    float offset_x_ = 1808.0f;
    float offset_y_ = 1912.0f;
    std::function<uint32_t(uint32_t)> read_u32_;
    std::function<uint8_t*(uint32_t, size_t)> host_;
    std::vector<uint32_t> fb_;
    std::vector<float> z_buf_;
    Target target_;
    uint32_t depth_block_ = 0; // address of the 32 bytes of depth used last
    uint8_t* depth_block_data_ = nullptr;
    bool target_bound_ = false;
    bool depth_bound_ = false;
    bool blend_enabled_ = false;
    bool z_test_enabled_ = false;
    int32_t scissor_x0_ = 0;
    int32_t scissor_y0_ = 0;
    int32_t scissor_x1_ = 479;
    int32_t scissor_y1_ = 271;

    std::array<uint8_t, 1024> clut_ram_{};
    bool clut_loaded_ = false;
    bool texture_enabled_ = false;
    bool texture_dirty_ = true;
    bool texture_valid_ = false;
    std::array<MipLevel, 8> mips_;
    uint32_t mip_count_ = 0;
    // Vertices without texture coordinates or normals use the last ones that were read.
    std::array<float, 2> last_uv_{};
    std::array<float, 3> last_normal_{0.0f, 0.0f, 1.0f};
};

} // namespace anypsp::gpu
