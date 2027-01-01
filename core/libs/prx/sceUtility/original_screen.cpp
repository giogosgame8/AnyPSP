#include "libs/prx/sceUtility/original_screen.hpp"
#include "font/pgf_font.hpp"
#include "libs/prx/sceIo/sce_io.hpp"

#include <algorithm>
#include <cmath>

namespace anypsp::prx {
namespace {

int whole(float value) { return static_cast<int>(std::lround(value)); }

uint32_t pack(ScreenColor c) {
    const auto part = [](float value) { return static_cast<uint32_t>(std::lround(value * 255.0f)); };
    return part(c.red) | part(c.green) << 8 | part(c.blue) << 16;
}

/// The value between the four nearest points; nothing is outside.
float coverage(const font::Glyph& glyph, float x, float y) {
    const float column = std::floor(x), row = std::floor(y);
    float result = 0;
    for (int i = 0; i < 4; ++i) {
        const int px = static_cast<int>(column) + i % 2, py = static_cast<int>(row) + i / 2;
        if (px < 0 || py < 0 || px >= static_cast<int>(glyph.width) || py >= static_cast<int>(glyph.height)) continue;
        const float weight = (i % 2 ? x - column : 1 - x + column) * (i / 2 ? y - row : 1 - y + row);
        result += weight * static_cast<float>(glyph.pixels[static_cast<size_t>(py) * glyph.width + static_cast<size_t>(px)]) / 15.0f;
    }
    return result;
}

} // namespace

void ScreenFonts::load() {
    m_fonts.clear();
    m_letters.clear();
    for (const char* name : {"ltn0", "jpn0", "kr0"}) {
        std::vector<uint8_t> letters;
        if (vfs_read_file("flash0:/font/" + std::string(name) + ".pgf", letters) != 0) continue;
        if (auto font = font::PgfFont::open(std::move(letters))) m_fonts.push_back(std::move(font));
    }
}

const ScreenFonts::Letter& ScreenFonts::letter(char16_t c) const {
    const auto [known, added] = m_letters.try_emplace(c);
    if (added) {
        for (const auto& font : m_fonts) {
            if (font->find(c, false, known->second.glyph) != font::Font::Result::Found) continue;
            font->find(c, true, known->second.shadow);
            known->second.font = font.get();
            break;
        }
    }
    return known->second;
}

float ScreenFonts::width(std::u16string_view text, float size) const {
    float result = 0;
    for (const char16_t c : text) {
        const Letter& one = letter(c);
        if (one.font) result += static_cast<float>(one.glyph.advance_h) / 64.0f * size / one.font->point_size();
    }
    return result;
}

void OriginalScreen::box(float x, float y, float width, float height, ScreenColor color, float amount) const {
    const uint32_t rgb = pack(color);
    const int left = whole(x), top = whole(y), right = whole(x + width), bottom = whole(y + height);
    for (int row = top; row < bottom; ++row) {
        for (int column = left; column < right; ++column) mix(column, row, rgb, amount);
    }
}

void OriginalScreen::picture(const std::string& name, float x, float y, float width, float height, bool shadow) const {
    draw(name, x, y, width, height, shadow, [](float at, float size, float from) { return at * from / size; });
}

void OriginalScreen::picture(const std::string& name, float x, float y) const {
    if (const Picture* p = m_file->picture(name)) picture(name, x, y, static_cast<float>(p->width), static_cast<float>(p->height));
}

void OriginalScreen::frame(const std::string& name, float x, float y, float width, float height, bool shadow, bool turned) const {
    draw(name, x, y, width, height, shadow, [](float at, float size, float from) {
        const float half = std::floor(std::min(size, from) / 2.0f);
        return at < half ? at : at >= size - half ? from - (size - at) : from / 2.0f;
    }, turned);
}

void OriginalScreen::image(const Picture& p, float x, float y, float width, float height, float amount, bool shadow) const {
    smooth(p, x, y, width, height, amount, shadow, [](float at, float size, float from) { return at * from / size; });
}

void OriginalScreen::around_box(const Picture& p, float x, float y, float width, float height, float scale, float amount,
                                bool shadow) const {
    smooth(p, x, y, width, height, amount, shadow, [scale](float at, float size, float from) {
        const float half = std::min(from / 2, size / 2 / scale);
        return at < half * scale ? at / scale : at > size - half * scale ? from - (size - at) / scale : from / 2;
    });
}

template <class Place>
void OriginalScreen::smooth(const Picture& p, float x, float y, float width, float height, float amount, bool shadow,
                            const Place& place) const {
    if (p.pixels.empty() || width <= 0 || height <= 0) return;
    const auto from_width = static_cast<float>(p.width), from_height = static_cast<float>(p.height);
    const int left = whole(x), top = whole(y), right = whole(x + width), bottom = whole(y + height);
    for (int row = std::max(top, 0); row < std::min(bottom, static_cast<int>(m_height)); ++row) {
        for (int column = std::max(left, 0); column < std::min(right, static_cast<int>(m_width)); ++column) {
            const float u = place(static_cast<float>(column) + 0.5f - x, width, from_width) - 0.5f;
            const float v = place(static_cast<float>(row) + 0.5f - y, height, from_height) - 0.5f;
            const float first = std::floor(u), above = std::floor(v);
            float sums[4]{};
            for (int i = 0; i < 4; ++i) {
                const int px = std::clamp(static_cast<int>(first) + i % 2, 0, static_cast<int>(p.width) - 1);
                const int py = std::clamp(static_cast<int>(above) + i / 2, 0, static_cast<int>(p.height) - 1);
                const float weight = (i % 2 ? u - first : 1 - u + first) * (i / 2 ? v - above : 1 - v + above);
                const uint32_t color = p.pixels[static_cast<size_t>(py) * p.width + static_cast<size_t>(px)];
                for (uint32_t part = 0; part < 4; ++part) sums[part] += weight * static_cast<float>(color >> 8 * part & 0xffu);
            }
            uint32_t color = 0;
            for (uint32_t part = 0; part < 3; ++part) color |= static_cast<uint32_t>(std::lround(sums[part])) << 8 * part;
            if (shadow) darken(column, row, color, amount);
            else mix(column, row, color, amount * sums[3] / 255.0f);
        }
    }
}

float OriginalScreen::text(float x, float y, std::u16string_view text, float size, ScreenColor color, float amount) const {
    for (const char16_t c : text) {
        const auto& one = m_fonts->letter(c);
        if (!one.font) continue;
        const float scale = size / one.font->point_size();
        letter(one.glyph, x + static_cast<float>(one.glyph.left) * scale, y - static_cast<float>(one.glyph.top) * scale, scale,
               pack(color), amount, false);
        x += static_cast<float>(one.glyph.advance_h) / 64.0f * scale;
    }
    return x;
}

void OriginalScreen::text_shadow(float x, float y, std::u16string_view text, float size, float amount) const {
    for (const char16_t c : text) {
        const auto& one = m_fonts->letter(c);
        if (!one.font) continue;
        const float scale = size / one.font->point_size();
        letter(one.shadow, x + static_cast<float>(one.shadow.left) * 2 * scale, y - static_cast<float>(one.shadow.top) * 2 * scale,
               2 * scale, 0xffffffu, amount, true);
        x += static_cast<float>(one.glyph.advance_h) / 64.0f * scale;
    }
}

uint32_t* OriginalScreen::at(int x, int y) const {
    if (x < 0 || y < 0 || x >= static_cast<int>(m_width) || y >= static_cast<int>(m_height)) return nullptr;
    return &m_pixels[static_cast<size_t>(y) * m_width + static_cast<size_t>(x)];
}

void OriginalScreen::mix(int x, int y, uint32_t color, float amount) const {
    uint32_t* pixel = at(x, y);
    if (!pixel) return;
    uint32_t result = 0xff000000u;
    for (uint32_t shift = 0; shift < 24; shift += 8) {
        const float under = static_cast<float>(*pixel >> shift & 0xffu), over = static_cast<float>(color >> shift & 0xffu);
        result |= static_cast<uint32_t>(std::lround(under + (over - under) * std::min(amount, 1.0f))) << shift;
    }
    *pixel = result;
}

void OriginalScreen::darken(int x, int y, uint32_t color, float amount) const {
    uint32_t* pixel = at(x, y);
    if (!pixel) return;
    uint32_t result = 0xff000000u;
    for (uint32_t shift = 0; shift < 24; shift += 8) {
        const uint32_t under = *pixel >> shift & 0xffu;
        const auto less = static_cast<uint32_t>(std::lround(static_cast<float>(color >> shift & 0xffu) * amount));
        result |= (under > less ? under - less : 0u) << shift;
    }
    *pixel = result;
}

void OriginalScreen::letter(const font::Glyph& glyph, float left, float top, float scale, uint32_t color, float amount,
                            bool shadow) const {
    if (glyph.pixels.empty()) return;
    const int first_row = static_cast<int>(std::floor(top)), first = static_cast<int>(std::floor(left));
    const int rows = static_cast<int>(static_cast<float>(glyph.height) * scale) + 2;
    const int columns = static_cast<int>(static_cast<float>(glyph.width) * scale) + 2;
    for (int row = first_row; row < first_row + rows; ++row) {
        for (int column = first; column < first + columns; ++column) {
            const float part = coverage(glyph, (static_cast<float>(column) + 0.5f - left) / scale - 0.5f,
                                        (static_cast<float>(row) + 0.5f - top) / scale - 0.5f);
            if (part <= 0.0f) continue;
            if (shadow) darken(column, row, color, part * amount);
            else mix(column, row, color, part * amount);
        }
    }
}

template <class Place>
void OriginalScreen::draw(const std::string& name, float x, float y, float width, float height, bool shadow, const Place& place,
                          bool turned) const {
    const Picture* p = m_file->picture(name);
    if (!p || width <= 0 || height <= 0) return;
    const int left = whole(x), top = whole(y), columns = whole(width), rows = whole(height);
    const auto source = [&](int i, int size, uint32_t from) {
        const float at = place(static_cast<float>(i) + 0.5f, static_cast<float>(size), static_cast<float>(from));
        return static_cast<size_t>(std::clamp(static_cast<int>(at), 0, static_cast<int>(from) - 1));
    };
    for (int row = 0; row < rows; ++row) {
        const size_t down = source(row, rows, turned ? p->width : p->height);
        for (int column = 0; column < columns; ++column) {
            const size_t across = source(column, columns, turned ? p->height : p->width);
            const uint32_t color = p->pixels[turned ? across * p->width + down : down * p->width + across];
            if (shadow) darken(left + column, top + row, color, 1.0f);
            else mix(left + column, top + row, color, static_cast<float>(color >> 24) / 255.0f);
        }
    }
}

} // namespace anypsp::prx
