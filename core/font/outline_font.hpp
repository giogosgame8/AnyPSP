#pragma once

#include "font/font.hpp"

#include <memory>
#include <string>

namespace anypsp::font {

/// The outlines of a TrueType font (`.ttf`, or the first one of a `.ttc`).
class Outlines {
public:
    struct Point { float x = 0.0f, y = 0.0f; };
    /// Closed lines, in units where the size of the font is 1.
    using Shape = std::vector<std::vector<Point>>;

    /// Returns null when the data is not a font that can be used.
    static std::shared_ptr<const Outlines> open(std::vector<uint8_t> file);

    /// Number of the character's shape, 0 when it has none.
    uint32_t index(uint32_t code) const;
    float advance(uint32_t index) const;
    Shape shape(uint32_t index) const;

private:
    struct Table { uint32_t offset = 0, length = 0; };

    uint32_t u8(uint64_t at) const;
    uint32_t u16(uint64_t at) const;
    uint32_t u32(uint64_t at) const;
    int32_t s16(uint64_t at) const;
    Table table(uint32_t start, const char* name) const;
    void add_shape(uint32_t index, const float (&matrix)[6], uint32_t depth, Shape& shape) const;

    std::vector<uint8_t> m_file;
    Table m_loca, m_glyf, m_hmtx;
    uint32_t m_map = 0, m_map_format = 0, m_glyphs = 0, m_advances = 0;
    float m_units = 1.0f;
    bool m_long_offsets = false;
};

/// A filled shape as a picture with smooth edges.
struct Drawing {
    int left = 0, top = 0; ///< of the picture, from the shape's origin, up is positive
    uint32_t width = 0, height = 0;
    std::vector<float> coverage; ///< 0 to 1, row by row
};
/// Draws a shape in the given numbers of pixels for its unit.
Drawing draw(const Outlines::Shape& shape, float across, float up);

/// Looks like one of the PSP's own fonts as closely as the fonts of this computer allow.
struct Look {
    enum class Script { Latin, Japanese, Korean };
    Script script = Script::Latin;
    bool serif = false, bold = false, italic = false;
};

/// Draws the characters of fonts installed on this computer, in the size that `metrics` was
/// recorded for. Characters that no font has are missing; without any font they are boxes.
class OutlineFont : public Font {
public:
    OutlineFont(std::vector<std::shared_ptr<const Outlines>> sources, const Metrics& metrics, float point_size,
                float resolution, uint32_t glyph_count);

    const Metrics& metrics() const override { return m_metrics; }
    uint32_t glyph_count() const override { return m_glyph_count; }
    float point_size() const override { return m_point_size; }
    float resolution() const override { return m_resolution; }
    Result find(uint32_t code, bool shadow, Glyph& glyph) override;

private:
    std::vector<std::shared_ptr<const Outlines>> m_sources;
    Metrics m_metrics;
    float m_point_size, m_resolution;
    uint32_t m_glyph_count;
};

/// Finds fonts of this computer for a look, best first. The environment variable ANYPSP_FONT can
/// name a TrueType file to try before all others.
std::vector<std::shared_ptr<const Outlines>> installed_fonts(const Look& look);

} // namespace anypsp::font
