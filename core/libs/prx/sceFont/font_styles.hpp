#pragma once

#include "font/font.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace anypsp::prx {

/// `SceFontStyle`: what a program asks for, and what each font of the PSP is.
struct FontStyle {
    static constexpr uint32_t kSize = 168;

    float h = 0.0f, v = 0.0f;         ///< size in points
    float h_res = 0.0f, v_res = 0.0f; ///< dots per inch
    float weight = 0.0f;
    uint16_t family = 0;   ///< 1: without serifs, 2: with serifs
    uint16_t style = 0;    ///< 1: regular, 2: italic, 5: bold, 6: bold italic, 103: semi-bold
    uint16_t style_sub = 0;
    uint16_t language = 0; ///< 1: Japanese, 2: Latin, 3: Korean
    uint16_t region = 0;
    uint16_t country = 0;
    std::string name, file;
    uint32_t attributes = 0, expire = 0;
};

/// A font that every PSP has.
struct SystemFont {
    FontStyle style;
    font::Metrics metrics;
    uint32_t glyph_count = 0;
    uint32_t table_bytes = 0; ///< memory that the PSP asks the program for
};

constexpr uint32_t kSystemFonts = 18;
const std::array<SystemFont, kSystemFonts>& system_fonts();

/// The first font that is exactly as asked, or -1.
int32_t find_font(const FontStyle& wanted, float library_h_res);
/// The font that is most like what was asked for.
int32_t find_optimum_font(const FontStyle& wanted, float library_h_res);

} // namespace anypsp::prx
