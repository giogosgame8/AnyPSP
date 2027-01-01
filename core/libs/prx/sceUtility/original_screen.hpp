#pragma once

#include "font/font.hpp"
#include "media/resource_file.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace anypsp::prx {

struct ScreenColor {
    float red = 1, green = 1, blue = 1;
};

/// The PSP's own fonts, from the user's copy of its files.
class ScreenFonts {
public:
    /// Looks for them in flash0.
    void load();
    bool empty() const { return m_fonts.empty(); }
    float width(std::u16string_view text, float size) const;

    struct Letter {
        const font::Font* font = nullptr; ///< the first one that has the character
        font::Glyph glyph, shadow;        ///< the shadow is soft and half as large
    };
    const Letter& letter(char16_t c) const;

private:
    std::vector<std::unique_ptr<font::Font>> m_fonts;
    mutable std::map<char16_t, Letter> m_letters;
};

/// Draws pictures and letters of the PSP's system software into a picture of R8G8B8A8 pixels.
class OriginalScreen {
public:
    using Picture = media::ResourceFile::Picture;

    OriginalScreen(uint32_t* pixels, uint32_t width, uint32_t height, const media::ResourceFile& file, const ScreenFonts& fonts)
        : m_pixels(pixels), m_width(width), m_height(height), m_file(&file), m_fonts(&fonts) {}

    void box(float x, float y, float width, float height, ScreenColor color, float amount = 1.0f) const;
    /// Stretched to a size. Shadows are taken away from what is there instead of covering it.
    void picture(const std::string& name, float x, float y, float width, float height, bool shadow = false) const;
    void picture(const std::string& name, float x, float y) const;
    /// Only the middle is stretched, the edges keep their size.
    void frame(const std::string& name, float x, float y, float width, float height, bool shadow = false, bool turned = false) const;
    /// Any picture at any place and size, smoothly.
    void image(const Picture& picture, float x, float y, float width, float height, float amount = 1.0f, bool shadow = false) const;
    /// The soft shadow of a box or the light around it, from a picture of which only the middle is stretched. Its edges are
    /// `scale` times as large.
    void around_box(const Picture& picture, float x, float y, float width, float height, float scale, float amount, bool shadow) const;
    /// Returns where the text ends. `y` is the line on which the letters stand.
    float text(float x, float y, std::u16string_view text, float size, ScreenColor color, float amount = 1.0f) const;
    /// The soft shadow of a text at the same place.
    void text_shadow(float x, float y, std::u16string_view text, float size, float amount = 1.0f) const;

private:
    uint32_t* at(int x, int y) const;
    void mix(int x, int y, uint32_t color, float amount) const;
    void darken(int x, int y, uint32_t color, float amount) const;
    void letter(const font::Glyph& glyph, float left, float top, float scale, uint32_t color, float amount, bool shadow) const;
    template <class Place>
    void draw(const std::string& name, float x, float y, float width, float height, bool shadow, const Place& place,
              bool turned = false) const;
    template <class Place>
    void smooth(const Picture& picture, float x, float y, float width, float height, float amount, bool shadow, const Place& place) const;

    uint32_t* m_pixels;
    uint32_t m_width, m_height;
    const media::ResourceFile* m_file;
    const ScreenFonts* m_fonts;
};

} // namespace anypsp::prx
