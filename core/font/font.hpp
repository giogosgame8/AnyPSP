#pragma once

#include <cstdint>
#include <vector>

namespace anypsp::font {

/// Sizes that hold for all characters of a font, in 1/64 pixels.
struct Metrics {
    int32_t max_width = 0, max_height = 0;
    int32_t max_ascender = 0, max_descender = 0;
    int32_t max_left = 0, max_base = 0;
    int32_t min_center = 0, max_top = 0;
    int32_t max_advance_x = 0, max_advance_y = 0;
    uint16_t max_bitmap_width = 0, max_bitmap_height = 0;
};

/// One character: where it goes, in 1/64 pixels, and its picture.
struct Glyph {
    uint32_t width = 0, height = 0; ///< of the picture
    int32_t left = 0, top = 0;      ///< of the picture, from the pen, up is positive
    int32_t metric_width = 0, metric_height = 0;
    int32_t bearing_hx = 0, bearing_hy = 0;
    int32_t bearing_vx = 0, bearing_vy = 0;
    int32_t advance_h = 0, advance_v = 0;
    uint16_t shadow_flags = 0, shadow_id = 0;
    std::vector<uint8_t> pixels; ///< `width` * `height` values from 0 to 15, row by row
};

/// A font at one size.
class Font {
public:
    virtual ~Font() = default;
    virtual const Metrics& metrics() const = 0;
    virtual uint32_t glyph_count() const = 0;
    virtual int32_t bits_per_pixel() const { return 4; }
    /// Size in points and the resolution it was made for.
    virtual float point_size() const = 0;
    virtual float resolution() const = 0;

    enum class Result { Found, Missing, Empty };
    /// Looks up a character. `shadow` gives the picture of its shadow instead of its own.
    /// `Empty` is a character below the first one of the font, which has no size at all.
    virtual Result find(uint32_t code, bool shadow, Glyph& glyph) = 0;
};

} // namespace anypsp::font
