#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

/// The part of the software GE that turns shapes on the screen into pixels. Everything a shape
/// needs is in its DrawState, so shapes can be drawn later and by several threads.
namespace anypsp::gpu {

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
    uint32_t times = 1; // pictures of TextureFiles and of ShapeDrawer::copy_texture() can have more texels than the program knows
    std::vector<uint32_t> rgba; // empty while only the graphics card has it, see ShapeDrawer::copy_texture()
};

/// How a primitive reads its texture. `level` counts sixteenths of a mip level.
struct Sampling {
    int32_t level = 0;
    bool per_pixel = false; // the level changes inside the primitive
    std::array<float, 4> gradient{}; // of u and v in x, then in y
};

/// A value along a triangle in the whole numbers of the GE, times 1 << 14: base + kx * x + ky * y, where x and y count
/// sixteenths of a pixel. Modulo 1 << 32, which is enough for every pixel of the triangle.
struct Plane {
    uint32_t base = 0, kx = 0, ky = 0;

    int32_t at(int32_t x, int32_t y) const {
        return static_cast<int32_t>(base + kx * static_cast<uint32_t>(x) + ky * static_cast<uint32_t>(y)) >> 14;
    }
};

struct Target {
    uint8_t* color = nullptr; // null: internal surface
    uint8_t* depth = nullptr; // only tells that there is a depth buffer, see depth_pixel()
    uint32_t color_stride = 0; // bytes
    uint32_t depth_stride = 0; // bytes
    uint32_t format = 3;
    int32_t columns = 0;
    int32_t rows = 0;
};

using HostMemory = std::function<uint8_t*(uint32_t, size_t)>;

/// How a program looks at its 3D scene. A place that is `d` away from the eye is at
/// center + focal * (right, down) / d on the screen, with the depth depth_far + depth_part / d.
struct Eye {
    float focal_x = 0, focal_y = 0, center_x = 0, center_y = 0;
    float depth_far = 0, depth_part = 0; ///< depth_part 0: not known
    bool operator==(const Eye&) const = default;
};

/// Everything that does not change inside one draw.
struct DrawState {
    std::array<uint32_t, 256> regs{}; // last 24-bit payload of every GE command
    Target target;
    const HostMemory* host = nullptr;
    uint32_t* surface = nullptr;    // internal surface
    float* surface_depth = nullptr;
    uint32_t surface_width = 0;
    int32_t scissor_x0 = 0, scissor_y0 = 0, scissor_x1 = 0, scissor_y1 = 0;
    bool through = false; // screen coordinates
    bool blend = false;
    bool z_test = false;
    bool textured = false;
    Eye eye;
    std::array<float, 3> sun{}; ///< the way to a light that is far away: right, down, away from the eye. All 0: none
    bool sun_is_set = false;    ///< for this draw, not for an earlier one
    std::array<std::shared_ptr<const MipLevel>, 8> mips;
    uint32_t mip_count = 0;

    // Worked out from the registers by prepare().
    std::array<float, 8> mip_columns{}, mip_rows{}; // sizes that coordinates refer to
    uint32_t write_protect = 0;
    float depth_min = 0, depth_max = 0;
    bool clearing = false;
    bool plain = false;         // no tests but depth, and nothing after blending
    bool normal_blend = false;  // source alpha and its opposite, added

    void prepare();
};

struct Shape {
    enum class Kind : uint8_t { Point, Line, Triangle, Sprite };
    Kind kind = Kind::Point;
    const DrawState* state = nullptr;
    int32_t x0 = 0, x1 = -1, y0 = 0, y1 = -1; // pixels that it can touch, inclusive
    // Columns past the width of a row are in the memory of the next rows. Such a shape is drawn in pieces, one for each row that
    // its columns reach, and this is how far a piece lies from its place in memory.
    int32_t rows_down = 0, columns_back = 0;
    bool finish_color = false; // fog or highlights are added after the texture
    Sampling sampling;
    std::array<ScreenVertex, 3> v;

    /// The rows in memory.
    int32_t first_row() const { return y0 + rows_down; }
    int32_t last_row() const { return y1 + rows_down; }

    /// Pixels to look at, roughly.
    uint64_t cost() const;
};

/// Of a triangle: color, highlight, fog, depth.
std::array<Plane, 9> planes_of(const Shape& triangle);

/// Color, texture coordinates with q and depth, highlight and fog of one pixel.
using PixelValues = std::array<float, 12>;

/// A pixel of a line.
struct LinePixel {
    int32_t x = 0, y = 0;
    PixelValues values{};
};
/// Puts the pixels of a line into `out`, in the rows `first` to `last`.
void line_pixels(const Shape& line, int32_t first, int32_t last, std::vector<LinePixel>& out);

/// The planes of u and v times q, and of q, of a triangle or a sprite. Their values times `unit` are the numbers.
struct TexturePlanes {
    std::array<Plane, 3> planes;
    std::array<float, 3> unit{};
    std::array<float, 4> gradient{}; ///< see Sampling
    bool from_right = false;         ///< the GE draws the rows of a triangle from its long side
};
TexturePlanes texture_planes_of(const Shape& shape);

// Each of these returns false when the shape covers no pixel. Triangles are dropped by their
// winding when `cull` is set and the program asked for it.
bool make_point(const DrawState& state, const ScreenVertex& a, Shape& out);
bool make_line(const DrawState& state, const ScreenVertex& a, const ScreenVertex& b, Shape& out);
bool make_triangle(const DrawState& state, const ScreenVertex& a, const ScreenVertex& b, const ScreenVertex& c,
                   bool cull, Shape& out);
bool make_sprite(const DrawState& state, const ScreenVertex& a, const ScreenVertex& b, Shape& out);

/// Draws rows of shapes. Each thread has its own.
class PixelWriter {
public:
    /// Draws the rows `first` to `last` of a shape.
    void draw(const Shape& shape, int32_t first, int32_t last);
    void write_pixel(const DrawState& s, int32_t x, int32_t y, float z, uint32_t rgba);
    uint32_t written() const { return m_written; }

private:
    using Values = PixelValues;
    static Values values_of(const ScreenVertex& v);

    void draw_triangle(const Shape& shape, int32_t first, int32_t last);
    void draw_sprite(const Shape& shape, int32_t first, int32_t last);
    void draw_line(const Shape& shape, int32_t first, int32_t last);
    static uint32_t color_of(const Values& f);
    /// `level_q`: the q that chooses the mip level.
    void draw_fragment(const Shape& shape, int32_t x, int32_t y, const Values& f, uint32_t color, float level_q);
    void write_plain(const DrawState& s, int32_t x, int32_t y, float z, uint32_t rgba);
    uint8_t* depth_pixel(const DrawState& s, int32_t x, int32_t y);

    uint32_t m_depth_block = 0; // address of the 32 bytes of depth used last
    uint8_t* m_depth_data = nullptr;
    uint32_t m_written = 0;
    std::vector<LinePixel> m_line;
    float m_q = 1.0f, m_one_by_q = 1.0f; // of the last pixel
};

/// Reads one texel, or a mix of four, of a mip level.
uint32_t sample_mip(const DrawState& s, uint32_t level, float u, float v, bool linear);

} // namespace anypsp::gpu
