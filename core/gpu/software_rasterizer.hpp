#pragma once

#include "gpu/ge_backend.hpp"
#include "gpu/ge_timing.hpp"
#include "gpu/pixel_pipeline.hpp"
#include "gpu/texture_files.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <string>
#include <vector>

namespace anypsp::gpu {

/// Unswizzles a PSP 16-byte x 8-row block texture into linear row-major layout.
/// `wide_bytes`, a multiple of 16, is for textures wider than their rows, which go on in the next ones.
std::vector<uint8_t> unswizzle_16x8(const uint8_t* src, uint32_t row_bytes, uint32_t height, uint32_t wide_bytes = 0);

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

/// Where the parts of a vertex are, in bytes.
struct VertexLayout {
    uint32_t weight_count = 0, weight_fmt = 0, tex_fmt = 0, color_fmt = 0, normal_fmt = 0, pos_fmt = 0;
    uint32_t weight_off = 0, tex_off = 0, color_off = 0, normal_off = 0, pos_off = 0;
    uint32_t morph_count = 1;
    uint32_t morph_stride = 0; // one morph target
    uint32_t stride = 0;       // the whole vertex
};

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
///
/// Vertices are worked out at once and turn into shapes. With set_deferred() shapes wait until
/// flush() or until their pixels are needed, so that several threads can draw them together.
class WorkerPool;
class ShapeDrawer;

class SoftwareGeBackend final : public GeBackend {
public:
    /// Four numbers with their exponents as they are stored.
    struct Factors {
        std::array<double, 4> value{};
        std::array<int32_t, 4> exponent{-1000, -1000, -1000, -1000}; // of 0
    };

    struct CurveStep;

    explicit SoftwareGeBackend(uint32_t width = 480, uint32_t height = 272);
    ~SoftwareGeBackend() override;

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
    void flush() override;
    /// Before others look at a part of video memory or write to it. What is drawn there comes first. True when everything is done,
    /// so that they can do what they want until the next display list.
    bool touch_memory(uint32_t start, uint32_t size);

    void set_deferred(bool deferred) { deferred_ = deferred; }
    /// Depth values change places in memory inside aligned blocks of this many bytes (a power of two).
    void set_depth_block(uint32_t bytes) { depth_block_ = bytes; }
    /// Width of the lines that depth memory is arranged for, see GuestMemory::set_vram_translation().
    void set_depth_width(uint32_t bytes) { depth_width_ = bytes; }
    /// Lets a graphics card draw what goes to guest memory. nullptr: the CPU.
    void set_drawer(std::unique_ptr<ShapeDrawer> drawer);
    bool has_drawer() const { return drawer_ != nullptr; }
    /// Pictures for the textures that come from now on. nullptr: none.
    void set_texture_files(std::unique_ptr<TextureFiles> files);
    /// The graphics card, ready to show what was drawn so far with this quality, see
    /// ShapeDrawer::set_quality(). nullptr when only the CPU draws. `vram` is video memory.
    ShapeDrawer* finished_drawer(uint32_t& scale, bool smooth, const uint8_t*& vram);
    /// Are there shapes to draw, or pixels that are not in guest memory yet?
    bool is_waiting() const;
    /// Looks at the texture again before the next draw. Unless `data_changed`, memory is most likely the same.
    void check_textures(bool data_changed) {
        texture_dirty_ = true;
        if (data_changed) fingerprints_.clear();
    }
    /// How long a PSP would need for what came since the last call, see GeTiming::take().
    double take_time() { return timing_.take(); }
    /// Threads that draw, the caller included. By default half of the processors, at most 8.
    void set_threads(uint32_t threads);

    void clear(uint32_t rgba, float depth = 1.0f);
    void set_pixel(int32_t x, int32_t y, uint32_t rgba);
    void set_pixel_depth(int32_t x, int32_t y, float z, uint32_t rgba);
    void set_blend_enabled(bool enabled) { blend_enabled_ = enabled; state_changed_ = true; }
    void set_z_test_enabled(bool enabled) { z_test_enabled_ = enabled; state_changed_ = true; }
    void set_scissor(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
        scissor_x0_ = x0; scissor_y0_ = y0; scissor_x1_ = x1; scissor_y1_ = y1;
        state_changed_ = true;
    }
    bool blend_enabled() const { return blend_enabled_; }
    bool z_test_enabled() const { return z_test_enabled_; }
    bool texture_enabled() const { return texture_enabled_; }
    bool texture_valid() const { return texture_valid_; }
    uint32_t texture_width() const { return mips_[0] ? mips_[0]->width : 0; }
    uint32_t texture_height() const { return mips_[0] ? mips_[0]->height : 0; }
    /// Only while texture_valid().
    const std::vector<uint32_t>& texture_rgba() const { return mips_[0]->rgba; }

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
    /// A vertex on the screen.
    struct Corner {
        ScreenVertex screen;
        uint32_t sides = 0; // of the view volume that it lies outside of
        bool behind = false; // the near plane
        bool in_space = false;
    };
    struct Range {
        uint32_t start = 0, end = 0;
    };
    struct TextureKey {
        std::array<uint32_t, 4> settings{};
        std::array<uint64_t, 2> data{}, palette{};
        auto operator<=>(const TextureKey&) const = default;
    };
    struct CachedMip {
        std::shared_ptr<const MipLevel> mip;
        uint32_t last_use = 0; // value of frames_finished_
        std::shared_ptr<const TextureFiles::Picture> file; // takes the place of the mip once it is read
    };

    bool fetch(uint32_t addr, void* dst, size_t size);
    const uint8_t* direct(uint32_t addr, size_t size);
    void finish_drawing_to(uint32_t addr, size_t size);
    void draw_waiting_in(uint32_t start, size_t size);
    bool store_bytes(uint32_t addr, const uint8_t* src, size_t size);
    void immediate_vertex(uint32_t data);
    bool in_drawing_space(const ScreenVertex& v) const;
    float reg_float(uint32_t index) const;
    bool shade_mode_set() const { return has_3d_transform_ && target_bound_; }
    uint32_t clut_address() const;
    void transfer_block();
    Target find_target() const;
    void begin_draw(bool through);
    void end_draw();
    void draw_in_groups();
    void draw_waiting();
    bool draw_on_card();
    void read_back(uint32_t start, uint32_t end);
    void add(const Shape& shape);
    void add_piece(const Shape& shape);
    void add_point(const ScreenVertex& a);
    void add_line(const ScreenVertex& a, const ScreenVertex& b);
    void add_sprite(const ScreenVertex& a, const ScreenVertex& b);
    void add_triangle(const ScreenVertex& a, const ScreenVertex& b, const ScreenVertex& c, bool cull);
    Range color_range() const;
    Range depth_range() const;
    void decode_vertex(const VertexLayout& layout, const uint8_t* raw, GeVertex& out);
    bool read_vertices(uint32_t count, uint32_t vaddr, uint32_t iaddr, std::vector<GeVertex>& out);
    void draw_vertices(uint32_t prim_type, const std::vector<GeVertex>& verts);
    /// The direction a surface faces, as long as the world matrix leaves it, and 1 / its length.
    struct Facing {
        std::array<float, 3> normal{};
        float one_by_length = 1.0f;
    };
    /// What stays the same about a light for all vertices of a draw.
    struct Light {
        bool on = false, far = false, is_spot = false;
        uint32_t component = 0, ambient = 0, diffuse = 0, specular = 0;
        std::array<float, 3> direction{}; ///< of a light that is infinitely far away
        std::array<Factors, 4> way{};     ///< times the place of the vertex: the way from it to the light
        Factors falloff{}, axis{};
        float axis_one_by_length = 0.0f, cutoff = 0.0f, exponent = 0.0f;
    };
    void draw_surface(const std::vector<GeVertex>& points, uint32_t columns, const std::vector<CurveStep>& u_steps,
                      const std::vector<CurveStep>& v_steps, uint32_t patch_width);
    void prepare_lights();
    std::array<float, 3> light_direction(const Light& light, const Factors& place, float& distance, float& square) const;
    void light_vertex(const GeVertex& in, const Factors& place, const Facing& facing,
                      ClipVertex& out) const;
    void combine_matrices();
    ClipVertex to_clip(const GeVertex& in) const;
    ScreenVertex to_screen(const ClipVertex& c) const;
    ScreenVertex from_through(const GeVertex& in) const;
    static ClipVertex near_crossing(const ClipVertex& inside, const ClipVertex& outside);
    void clip_triangle(const ClipVertex (&in)[3]);
    uint32_t decode_color(uint32_t col_fmt, uint32_t raw) const;
    bool decode_texture();
    std::shared_ptr<const MipLevel> find_mip(uint32_t level);
    void drop_old_textures();
    std::array<uint64_t, 2> fingerprint(uint32_t addr, const uint8_t* data, size_t size);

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
    std::array<float, 3> sun_{}; ///< the way to the last light like the sun, in the world of the program
    int32_t right_ = 0;          ///< last column of the waiting shapes
    uint32_t sun_seen_ = 0;      ///< value of frames_finished_
    std::array<float, 12> texgen_mtx_{};
    std::array<float, 16> proj_mtx_{};
    std::array<Factors, 4> to_clip_mtx_{}; ///< all three in one, see combine_matrices()
    Factors eye_depth_{};
    std::array<Factors, 4> normal_mtx_{}, texgen_rows_{};
    std::array<Light, 4> lights_{};
    std::array<float, 3> viewer_{}; ///< the direction to the eye
    float shine_exponent_ = 0.0f;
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
    // Shapes that wait to be drawn, all on the same target, and the states they use.
    std::vector<Shape> shapes_;
    std::vector<std::unique_ptr<DrawState>> states_;
    std::vector<std::unique_ptr<DrawState>> spare_states_; // to use again
    void forget_states();
    bool state_changed_ = true;
    bool deferred_ = false;
    GeTiming timing_;
    uint64_t waiting_cost_ = 0;
    std::array<int32_t, 2> rows_{}; // first and last
    const uint8_t* depth_ = nullptr;
    uint32_t depth_start_ = 0;
    uint32_t depth_stride_ = 0;
    uint32_t depth_block_ = 0x10000; // the largest one
    std::vector<std::vector<uint32_t>> groups_; // shapes in each group of rows
    std::unique_ptr<WorkerPool> pool_;
    WorkerPool& pool();
    std::unique_ptr<ShapeDrawer> drawer_;
    uint32_t depth_width_ = 0x400;
    bool target_bound_ = false;
    bool depth_bound_ = false;
    bool blend_enabled_ = false;
    bool z_test_enabled_ = false;
    int32_t scissor_x0_ = 0;
    int32_t scissor_y0_ = 0;
    int32_t scissor_x1_ = 479;
    int32_t scissor_y1_ = 271;
    int32_t region_x1_ = 1023; // the end of the picture; pixels stop there too
    int32_t region_y1_ = 1023;

    std::array<uint8_t, 1024> clut_ram_{};
    bool clut_loaded_ = false;
    struct Palette {
        std::vector<uint32_t> colors;
        std::array<uint64_t, 2> hash{};
    };
    std::map<std::array<uint64_t, 3>, Palette> palettes_; // by clut_hash_ and how it is read
    std::array<uint64_t, 2> clut_hash_{};
    bool clut_hashed_ = false;
    bool texture_enabled_ = false;
    bool texture_dirty_ = true;
    bool texture_valid_ = false;
    std::array<std::shared_ptr<const MipLevel>, 8> mips_;
    std::map<TextureKey, CachedMip> textures_;
    size_t texture_bytes_ = 0;
    struct Fingerprint {
        std::array<uint64_t, 2> hash{};
        uint64_t sample = 0; // of a few words only
    };
    std::map<std::pair<uint32_t, size_t>, Fingerprint> fingerprints_; // by address and size
    uint32_t mip_count_ = 0;
    std::unique_ptr<TextureFiles> texture_files_;
    size_t most_texture_bytes() const { return texture_files_ && !texture_files_->empty() ? 512u << 20 : 128u << 20; }
    // Vertices without texture coordinates or normals use the last ones that were read.
    std::array<float, 2> last_uv_{};
    std::array<float, 3> last_normal_{0.0f, 0.0f, 1.0f};
};

} // namespace anypsp::gpu
