#include "libs/prx/sceFont/font_styles.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr float kResolution = 128.0f;

std::array<SystemFont, kSystemFonts> make_system_fonts() {
    std::array<SystemFont, kSystemFonts> fonts;
    const auto set = [&](size_t index, float size, uint16_t family, uint16_t style, uint16_t language, uint16_t country,
                         const char* name, const std::string& file, const font::Metrics& metrics, uint32_t glyphs,
                         uint32_t bytes) {
        auto& font = fonts[index];
        font.style.h = font.style.v = size;
        font.style.h_res = font.style.v_res = kResolution;
        font.style.family = family;
        font.style.style = style;
        font.style.language = language;
        font.style.country = country;
        font.style.name = name;
        font.style.file = file;
        font.metrics = metrics;
        font.glyph_count = glyphs;
        font.table_bytes = bytes;
    };
    // All numbers are what a PSP says about its fonts (pspautotests font/glyphs and font/open).
    set(0, 10.125f, 1, 103, 1, 1, "FTT-NewRodin Pro DB", "jpn0.pgf",
        {1161, 1251, 1013, -139, 1008, 1204, -580, 1151, 1198, 1152, 19, 20}, 9778, 145844);
    struct Latin {
        int32_t width, height, left, base, center, advance;
        uint16_t bitmap_width, bitmap_height;
        uint32_t bytes;
    };
    static constexpr Latin kLatin[] = {
        {1455, 1222, 195, 1202, -727, 1585, 23, 20, 16680}, {1455, 1175, 212, 1154, -727, 1585, 23, 20, 16920},
        {1541, 1222, 358, 1202, -770, 1585, 25, 20, 16872}, {1541, 1175, 305, 1154, -770, 1585, 25, 20, 17112},
        {1509, 1299, 185, 1271, -754, 1625, 24, 21, 16648}, {1509, 1210, 210, 1180, -754, 1625, 24, 20, 16928},
        {1622, 1299, 334, 1271, -811, 1625, 27, 21, 16792}, {1622, 1210, 276, 1180, -811, 1625, 27, 20, 17160},
        {970, 814, 130, 801, -485, 1057, 16, 14, 16192},    {970, 784, 141, 770, -485, 1057, 16, 14, 16476},
        {1028, 814, 239, 801, -514, 1057, 17, 14, 16300},   {1028, 784, 204, 770, -514, 1057, 17, 14, 16656},
        {1006, 865, 124, 847, -503, 1084, 17, 15, 16176},   {1006, 806, 140, 786, -503, 1084, 17, 14, 16436},
        {1082, 865, 223, 847, -541, 1084, 18, 15, 16272},   {1082, 806, 184, 786, -541, 1084, 18, 14, 16704},
    };
    static constexpr uint16_t kStyles[] = {1, 2, 5, 6};
    for (uint32_t i = 0; i < std::size(kLatin); ++i) {
        const auto& f = kLatin[i];
        const bool large = i < 8, serif = i % 2 != 0;
        const font::Metrics metrics{f.width,  f.height, large ? 863 : 576, large ? -196 : -131, f.left,         f.base,
                                    f.center, large ? 18 : 12, f.advance,  large ? 1094 : 730,  f.bitmap_width, f.bitmap_height};
        set(i + 1, large ? 10.125f : 7.0f, serif ? 2 : 1, kStyles[i / 2 % 4], 2, 1,
            serif ? "FTT-Matisse Pro Latin" : "FTT-NewRodin Pro Latin", "ltn" + std::to_string(i) + ".pgf", metrics, 324,
            f.bytes);
    }
    set(17, 10.125f, 1, 1, 3, 3, "AsiaNHH(512Johab)", "kr0.pgf",
        {1250, 1185, 1000, -250, 913, 971, -625, 58, 1250, 1365, 21, 20}, 11837, 51856);
    return fonts;
}

/// 0 stands for anything.
bool same(uint16_t wanted, uint16_t value) { return wanted == 0 || wanted == value; }

/// What fonts are compared by, the most important first.
constexpr bool (*kChecks[])(const FontStyle& wanted, const FontStyle& font) = {
    [](const FontStyle& wanted, const FontStyle& font) { return same(wanted.language, font.language); },
    [](const FontStyle& wanted, const FontStyle& font) { return same(wanted.country, font.country); },
    [](const FontStyle& wanted, const FontStyle& font) { return same(wanted.region, font.region); },
    [](const FontStyle& wanted, const FontStyle& font) {
        return same(wanted.family, font.family) && same(wanted.style, font.style);
    },
    [](const FontStyle& wanted, const FontStyle& font) { return same(wanted.style_sub, font.style_sub); },
};

/// The size that was asked for, in points at the resolution of the fonts. Only the width counts.
/// Together with a height, the resolutions count only when both are given.
float point_size(const FontStyle& wanted, float library_h_res) {
    float resolution = library_h_res;
    if (wanted.v > 0.0f) resolution = wanted.h_res > 0.0f && wanted.v_res > 0.0f ? wanted.h_res : kResolution;
    else if (wanted.h_res > 0.0f) resolution = wanted.h_res;
    return wanted.h * resolution / kResolution;
}

} // namespace

const std::array<SystemFont, kSystemFonts>& system_fonts() {
    static const auto fonts = make_system_fonts();
    return fonts;
}

int32_t find_font(const FontStyle& wanted, float library_h_res) {
    const auto& fonts = system_fonts();
    const auto matches = [&](const FontStyle& font) {
        for (const auto check : kChecks) {
            if (!check(wanted, font)) return false;
        }
        if (wanted.weight > 0.0f && wanted.weight != font.weight) return false;
        if (!wanted.name.empty() && wanted.name != font.name) return false;
        if (!wanted.file.empty() && wanted.file != font.file) return false;
        if (!(wanted.h > 0.0f) && !(wanted.v > 0.0f)) return true;
        // Nothing was ever found for a width and a height with only one resolution.
        if (wanted.v > 0.0f && (wanted.h_res > 0.0f) != (wanted.v_res > 0.0f)) return false;
        // Only the width counts. A height alone never matches.
        constexpr float kTolerance = 0.001f;
        const float size = point_size(wanted, library_h_res);
        return std::fabs(size - font.h) < size * kTolerance;
    };
    const auto found = std::find_if(fonts.begin(), fonts.end(), [&](const auto& font) { return matches(font.style); });
    return found == fonts.end() ? -1 : static_cast<int32_t>(found - fonts.begin());
}

int32_t find_optimum_font(const FontStyle& wanted, float library_h_res) {
    const auto& fonts = system_fonts();
    std::vector<int32_t> left;
    for (int32_t i = 0; i < static_cast<int32_t>(kSystemFonts); ++i) left.push_back(i);
    bool narrowed = false;
    // Keeps the fonts that match, or all when none does.
    const auto narrow = [&](const auto& matches) {
        std::vector<int32_t> kept;
        for (const int32_t i : left) {
            if (matches(fonts[static_cast<size_t>(i)].style)) kept.push_back(i);
        }
        if (kept.empty()) return false;
        narrowed = narrowed || kept.size() < left.size();
        left = std::move(kept);
        return true;
    };

    // A name must match, together with everything else.
    const bool named = !wanted.name.empty() || !wanted.file.empty();
    if (!wanted.name.empty() && !narrow([&](const auto& font) { return font.name == wanted.name; })) return 0;
    if (!wanted.file.empty() && !narrow([&](const auto& font) { return font.file == wanted.file; })) return 0;
    // Otherwise the first thing that no font has ends the search.
    for (const auto check : kChecks) {
        if (narrow([&](const auto& font) { return check(wanted, font); })) continue;
        if (named) return 0;
        break;
    }
    if (wanted.h > 0.0f || wanted.v > 0.0f) {
        const float size = point_size(wanted, library_h_res);
        // The nearest size, and the first font that has it.
        constexpr float kMiddle = (7.0f + 10.125f) / 2.0f;
        const bool large = size >= kMiddle;
        const auto nearest = std::find_if(left.begin(), left.end(), [&](int32_t i) {
            return (fonts[static_cast<size_t>(i)].style.h > kMiddle) == large;
        });
        return nearest != left.end() ? *nearest : left.front();
    }
    return narrowed ? left.back() : 0;
}

} // namespace anypsp::prx
