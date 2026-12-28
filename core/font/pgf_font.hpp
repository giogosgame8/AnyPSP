#pragma once

#include "font/font.hpp"

#include <functional>
#include <memory>
#include <string>

namespace anypsp::font {

/// Reads fonts in the PSP's own format (`PGF0`).
class PgfFont : public Font {
public:
    /// Gets `count` items of `size` bytes from a position in the file. Returns false on failure.
    using Reader = std::function<bool(uint32_t position, uint32_t size, uint32_t count, uint8_t* to)>;

    /// Returns null when the data is not a font that can be used.
    static std::unique_ptr<PgfFont> open(std::vector<uint8_t> file);
    /// Reads the tables now and each character when it is needed.
    static std::unique_ptr<PgfFont> open(const Reader& read);
    /// Where characters come from. Set before each use when the reader does not live as long.
    void set_reader(Reader read) { m_read = std::move(read); }

    const Metrics& metrics() const override { return m_metrics; }
    uint32_t glyph_count() const override { return static_cast<uint32_t>(m_pointers.size()); }
    int32_t bits_per_pixel() const override { return m_bits_per_pixel; }
    float point_size() const override { return m_point_size; }
    float resolution() const override { return m_resolution; }
    Result find(uint32_t code, bool shadow, Glyph& glyph) override;

    const std::string& name() const { return m_name; }
    /// Size of the header with all tables, which is what stays in memory on the PSP.
    uint32_t table_bytes() const { return m_table_bytes; }

private:
    struct Pair { int32_t h = 0, v = 0; };
    struct Range { uint32_t first = 0, count = 0; };

    bool load(const Reader& read);
    const std::vector<uint8_t>* glyph_data(uint32_t index);

    Reader m_read;
    Metrics m_metrics;
    std::string m_name;
    float m_point_size = 0.0f, m_resolution = 0.0f;
    int32_t m_bits_per_pixel = 4;
    uint32_t m_first = 0, m_glyph_start = 0, m_table_bytes = 0;
    std::vector<Pair> m_tables[4]; ///< size, bearing x, bearing y, advance
    std::vector<Range> m_ranges;   ///< of codes, in fonts that leave out unused ones
    std::vector<uint32_t> m_characters, m_pointers;
    std::vector<std::vector<uint8_t>> m_glyphs; ///< data of the characters used so far
};

} // namespace anypsp::font
