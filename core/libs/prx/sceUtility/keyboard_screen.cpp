// Draws the on-screen keyboard. Places, sizes and colours were measured in pictures of the PSP's own: the ones in
// Sony's instruction manuals, two screenshots of the telephone layout and photos of the web address mode and the
// full-size layout. All shapes are drawn here; the letters come from the fonts of this computer.
#include "font/outline_font.hpp"
#include "libs/prx/sceUtility/dialog_screen.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <tuple>

namespace anypsp::prx {
namespace {

using Point = font::Outlines::Point;
using Shape = font::Outlines::Shape;

constexpr uint32_t rgb(uint32_t c) { return 0xff000000u | (c & 0xffu) << 16 | (c & 0xff00u) | (c >> 16 & 0xffu); }

constexpr uint32_t kWhite = rgb(0xffffff), kBlack = rgb(0x000000), kInk = rgb(0x1f5f9c), kText = rgb(0x707070);
constexpr uint32_t kPendingText = rgb(0x3a7ad0);
constexpr uint32_t kFieldX = 240, kFieldY = 32, kFieldWidth = 230;

uint32_t mix(uint32_t under, uint32_t over, float amount) {
    uint32_t result = 0xff000000u;
    for (uint32_t shift = 0; shift < 24; shift += 8) {
        const float a = static_cast<float>(under >> shift & 0xffu), b = static_cast<float>(over >> shift & 0xffu);
        result |= static_cast<uint32_t>(std::lround(a + (b - a) * std::clamp(amount, 0.0f, 1.0f))) << shift;
    }
    return result;
}

struct Letters {
    float size = 14.0f;    ///< in pixels
    float stretch = 1.0f;  ///< in width
    bool bold = false;
};
constexpr Letters kKeyLetters{14.5f, 0.74f, false}, kWordLetters{14.0f, 1.06f, false}, kFieldLetters{17.0f, 1.1f, true};
constexpr Letters kChoiceLetters{14.5f, 1.1f, true}, kDescriptionLetters{14.5f, 1.14f, false};
constexpr Letters kButtonLetters{8.5f, 0.95f, false}, kHelpLetters{13.0f, 1.0f, false};

/// A shape between two outlines, the inner one the other way round.
Shape ring(const std::vector<Point>& outer, std::vector<Point> inner) {
    std::reverse(inner.begin(), inner.end());
    Shape shape{outer, std::move(inner)};
    for (auto& line : shape) line.push_back(line.front());
    return shape;
}
Shape filled(std::vector<Point> line) {
    line.push_back(line.front());
    return {std::move(line)};
}

struct Glyph {
    font::Drawing drawing;
    float advance = 0.0f;
};

class Painter {
public:
    Painter(uint32_t* pixels, uint32_t width, uint32_t height) : pixels_(pixels), width_(width), height_(height) {}

    void dot(int x, int y, uint32_t color, float amount = 1.0f) const {
        if (x < 0 || y < 0 || x >= static_cast<int>(width_) || y >= static_cast<int>(height_)) return;
        uint32_t& pixel = pixels_[static_cast<size_t>(y) * width_ + static_cast<size_t>(x)];
        pixel = mix(pixel, color, amount);
    }
    void box(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color, float amount = 1.0f) const {
        for (uint32_t i = 0; i < width * height; ++i) {
            dot(static_cast<int>(x + i % width), static_cast<int>(y + i / width), color, amount);
        }
    }
    void frame(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) const {
        box(x, y, width, 1, color);
        box(x, y + height - 1, width, 1, color);
        box(x, y + 1, 1, height - 2, color);
        box(x + width - 1, y + 1, 1, height - 2, color);
    }
    /// The soft shadow of a box, to the right and below.
    void shadow(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const {
        for (uint32_t i = 0; i < 4; ++i) box(x + i, y + i + 1, width + 3 - i, height + 2 - i, kBlack, 0.25f);
    }
    void picture(const font::Drawing& drawing, int x, int y, uint32_t color) const {
        for (uint32_t i = 0; i < drawing.coverage.size(); ++i) {
            dot(x + drawing.left + static_cast<int>(i % drawing.width), y - drawing.top + static_cast<int>(i / drawing.width),
                color, drawing.coverage[i]);
        }
    }
    /// A shape whose unit is a pixel; y goes up.
    void shape(const Shape& shape, uint32_t x, uint32_t y, uint32_t color) const {
        picture(font::draw(shape, 1.0f, 1.0f), static_cast<int>(x), static_cast<int>(y), color);
    }

    /// Writes from `x` with the feet of the letters on `y`. Returns where the text ends.
    float text(float x, uint32_t y, std::u16string_view text, const Letters& letters, uint32_t color, bool shaded = false) const {
        if (fonts(letters.bold).empty()) {
            std::string plain;
            for (const char16_t c : text) plain += c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?';
            if (x >= 0.0f && y >= 8) draw_small_text(pixels_, width_, height_, static_cast<uint32_t>(x), y - 7, plain, color);
            return x + 6.0f * static_cast<float>(text.size());
        }
        for (const char16_t c : text) {
            const Glyph& glyph = find(c, letters);
            const int at = static_cast<int>(std::lround(x)), feet = static_cast<int>(y);
            if (shaded) {
                picture(glyph.drawing, at + 2, feet + 2, mix(color, kBlack, 0.7f));
                picture(glyph.drawing, at + 1, feet + 1, mix(color, kBlack, 0.7f));
            }
            picture(glyph.drawing, at, feet, color);
            x += glyph.advance;
        }
        return x;
    }
    static float width(std::u16string_view text, const Letters& letters) {
        if (fonts(letters.bold).empty()) return 6.0f * static_cast<float>(text.size());
        float result = 0.0f;
        for (const char16_t c : text) result += find(c, letters).advance;
        return result;
    }

private:
    using Fonts = std::vector<std::shared_ptr<const font::Outlines>>;
    static const Fonts& fonts(bool bold) {
        static const auto load = [](bool wanted) {
            font::Look look;
            look.bold = wanted;
            Fonts result = font::installed_fonts(look);
            look.script = font::Look::Script::Japanese; // for what Latin fonts lack
            for (auto& more : font::installed_fonts(look)) result.push_back(std::move(more));
            return result;
        };
        static const Fonts plain = load(false), strong = load(true);
        return bold ? strong : plain;
    }
    static const Glyph& find(char16_t c, const Letters& letters) {
        static std::map<std::tuple<char16_t, float, float, bool>, Glyph> known;
        if (known.size() > 2000) known.clear();
        const auto [entry, added] = known.try_emplace({c, letters.size, letters.stretch, letters.bold});
        if (!added) return entry->second;
        const Fonts& sources = fonts(letters.bold);
        auto source = std::find_if(sources.begin(), sources.end(), [&](const auto& font) { return font->index(c) != 0; });
        if (source == sources.end()) source = sources.begin(); // shows its sign for a missing character
        const uint32_t index = (*source)->index(c);
        const float across = letters.size * letters.stretch;
        entry->second = {font::draw((*source)->shape(index), across, letters.size), (*source)->advance(index) * across};
        return entry->second;
    }

    uint32_t* pixels_;
    uint32_t width_, height_;
};

// Symbols, from their lower left corner.
Shape triangle_symbol() { return ring({{0, 0}, {10, 0}, {5, 9}}, {{2.2f, 1.3f}, {7.8f, 1.3f}, {5, 6.3f}}); }
Shape square_symbol() { return ring({{0, 0}, {9, 0}, {9, 9}, {0, 9}}, {{1.4f, 1.4f}, {7.6f, 1.4f}, {7.6f, 7.6f}, {1.4f, 7.6f}}); }
Shape circle_symbol() {
    std::vector<Point> outer, inner;
    for (int i = 0; i < 32; ++i) {
        const float angle = static_cast<float>(i) * 6.2831853f / 32.0f, x = std::cos(angle), y = std::sin(angle);
        outer.push_back({4.75f + 4.75f * x, 4.75f + 4.75f * y});
        inner.push_back({4.75f + 3.3f * x, 4.75f + 3.3f * y});
    }
    return ring(outer, inner);
}
Shape cross_symbol() {
    return filled({{0, 1}, {1, 0}, {4.5f, 3.5f}, {8, 0}, {9, 1}, {5.5f, 4.5f}, {9, 8}, {8, 9}, {4.5f, 5.5f}, {1, 9}, {0, 8}, {3.5f, 4.5f}});
}
Shape erase_symbol() { // an arrow to a wall
    Shape shape = filled({{3, 5}, {8, 0}, {8, 3.2f}, {14, 3.2f}, {14, 6.8f}, {8, 6.8f}, {8, 10}});
    shape.push_back({{0, 0}, {2, 0}, {2, 10}, {0, 10}, {0, 0}});
    return shape;
}
Shape break_symbol() {
    return filled({{0, 3.5f}, {5, 0}, {5, 2.6f}, {15, 2.6f}, {15, 8}, {13.2f, 8}, {13.2f, 4.4f}, {5, 4.4f}, {5, 7}});
}

uint32_t color_of(Key key) {
    switch (key) {
    case Key::Enter:
    case Key::Cancel: return rgb(0xa6d12f);
    case Key::Left:
    case Key::Up:
    case Key::Down:
    case Key::Right: return rgb(0x94bae6);
    case Key::Characters: return rgb(0xf3f3f3);
    default: return rgb(0xa5e6ed);
    }
}

/// A name of a button in a box.
void button_name(const Painter& paint, uint32_t x, uint32_t y, uint32_t width, std::u16string_view name) {
    paint.frame(x, y, width, 11, kWhite);
    const float start = static_cast<float>(x) + (static_cast<float>(width) - Painter::width(name, kButtonLetters)) / 2.0f;
    paint.text(start, y + 9, name, kButtonLetters, kWhite);
}

void draw_key(const Painter& paint, const KeyPlace& key, bool selected, bool white) {
    uint32_t base = white ? rgb(0xf3f3f3) : color_of(key.key);
    if (selected) base = mix(base, rgb(0x7070b0), 0.45f);
    paint.shadow(key.x, key.y, key.width, key.height);
    const float across = static_cast<float>(key.width), down = static_cast<float>(key.height);
    for (uint32_t i = 0; i < key.width * key.height; ++i) {
        const uint32_t x = i % key.width, y = i / key.width;
        // A slanted band that is a little darker, and light edges.
        const float place = (static_cast<float>(x) + static_cast<float>(y) * 1.5f) / (across + down * 1.5f);
        const float band = std::max(0.0f, 1.0f - std::fabs(place - 0.38f) / 0.3f);
        uint32_t color = mix(base, rgb(0x8080a0), 0.32f * band);
        if (y == 0) color = mix(color, rgb(0xa0c0e0), 0.25f);
        else if (x + 1 == key.width || y + 1 == key.height) color = mix(color, kWhite, 0.45f);
        paint.dot(static_cast<int>(key.x + x), static_cast<int>(key.y + y), color);
    }
}

void label_key(const Painter& paint, const KeyPlace& key, const KeyboardPicture& k, const std::u16string& label) {
    using Language = KeyboardPicture::Language;
    static const std::array<std::array<const char16_t*, 3>, 3> kWords = {{
        {u"Space", u"Enter", u"Cancel"},
        {u"Espace", u"Entrer", u"Annuler"},
        {u"\u7a7a\u767d", u"\u78ba\u5b9a", u"\u4e2d\u6b62"},
    }};
    const uint32_t right = key.x + key.width - 5, feet = key.y + key.height - 6;
    const auto word = [&](std::u16string_view text, const Letters& letters, uint32_t color) {
        paint.text(static_cast<float>(right) - Painter::width(text, letters), feet, text, letters, color);
    };
    const auto& words = kWords[static_cast<size_t>(k.language)];
    Letters letters = kWordLetters;
    if (k.language == Language::Japanese) letters = {12.0f, 1.0f, false};
    const auto arrow = [&](std::vector<Point> points) { paint.shape(filled(std::move(points)), key.x + 19, key.y + 24, rgb(0x0070b8)); };
    switch (key.key) {
    case Key::Space:
        paint.shape(triangle_symbol(), key.x + 4, key.y + 12, kWhite);
        word(words[0], letters, kInk);
        break;
    case Key::Enter:
        button_name(paint, key.x + 3, key.y + 2, 31, u"START");
        word(words[1], letters, kWhite);
        break;
    case Key::Cancel:
        paint.shape(k.cross_confirms ? circle_symbol() : cross_symbol(), key.x + 4, key.y + 12, kWhite);
        word(words[2], letters, kWhite);
        break;
    case Key::Left:
        button_name(paint, key.x + 4, key.y + 3, 11, u"L");
        arrow({{0, 5}, {9, 0}, {9, 10}});
        break;
    case Key::Right:
        button_name(paint, key.x + 4, key.y + 3, 11, u"R");
        arrow({{0, 0}, {9, 5}, {0, 10}});
        break;
    case Key::Up: arrow({{0, 0}, {10, 0}, {5, 9}}); break;
    case Key::Down: arrow({{0, 9}, {10, 9}, {5, 0}}); break;
    case Key::Erase:
        paint.shape(square_symbol(), key.x + 4, key.y + 12, kWhite);
        paint.shape(erase_symbol(), key.x + 15, key.y + 25, kInk);
        break;
    case Key::Help: word(u"?", {15.0f, 1.0f, true}, kInk); break;
    case Key::Break:
        if (k.can_break) paint.shape(break_symbol(), key.x + 51, key.y + 24, kInk);
        else word(label, kKeyLetters, kInk);
        break;
    default: word(label, k.full_size ? kWordLetters : kKeyLetters, kInk); break;
    }
}

void draw_help(const Painter& paint, const KeyboardPicture& k) {
    paint.box(8, 32, 462, 210, kBlack, 0.6f);
    const std::array<std::pair<Shape, std::u16string_view>, 4> symbols = {{
        {k.cross_confirms ? cross_symbol() : circle_symbol(), u"Press the selected key"},
        {k.cross_confirms ? circle_symbol() : cross_symbol(), u"Cancel"},
        {square_symbol(), u"Delete the character to the left of the cursor"},
        {triangle_symbol(), u"Space"},
    }};
    uint32_t y = 60;
    for (const auto& [symbol, text] : symbols) {
        paint.shape(symbol, 40, y, kWhite);
        paint.text(100.0f, y, text, kHelpLetters, kWhite);
        y += 22;
    }
    const std::array<std::pair<std::u16string_view, std::u16string_view>, 4> names = {{
        {u"L", u"Move the cursor to the left"},
        {u"R", u"Confirm the character, or move the cursor to the right"},
        {u"START", u"Enter"},
        {u"SELECT", u"Change the input mode"},
    }};
    for (const auto& [name, text] : names) {
        button_name(paint, 40, y - 10, name.size() == 1 ? 11 : 39, name);
        paint.text(100.0f, y, text, kHelpLetters, kWhite);
        y += 22;
    }
}

/// The text in its field, with the lines around the cursor.
void draw_text(const Painter& paint, const KeyboardPicture& k, uint32_t field_height) {
    constexpr float kLeft = 247.0f, kRight = 456.0f;
    constexpr uint32_t kLineHeight = 20;
    std::vector<std::pair<float, uint32_t>> places; // of each character and the end
    float x = kLeft;
    uint32_t line = 0;
    for (const char16_t c : k.text) {
        const float width = c == u'\n' ? 0.0f : Painter::width({&c, 1}, kFieldLetters);
        if (x + width > kRight) {
            x = kLeft;
            ++line;
        }
        places.emplace_back(x, line);
        x += width;
        if (c == u'\n') {
            x = kLeft;
            ++line;
        }
    }
    places.emplace_back(x, line);
    const uint32_t shown = (field_height - 4) / kLineHeight;
    const auto [cursor_x, cursor_line] = places[std::min(k.cursor, k.text.size())];
    const uint32_t first = cursor_line >= shown ? cursor_line - shown + 1 : 0;
    const auto feet = [&](uint32_t at) { return kFieldY + 20 + (at - first) * kLineHeight; };
    for (size_t i = 0; i < places.size(); ++i) {
        const auto [at, row] = places[i];
        if (row < first || row >= first + shown) continue;
        if (i == k.text.size()) { // a small triangle marks the end
            paint.shape(ring({{0, 6}, {10, 0}, {10, 12}}, {{2.3f, 6}, {8.8f, 2.1f}, {8.8f, 9.9f}}),
                        static_cast<uint32_t>(std::lround(at)) + 2, feet(row), rgb(0x909090));
        } else if (k.text[i] != u'\n') {
            const bool pending = i < k.cursor && i + k.pending >= k.cursor;
            paint.text(at, feet(row), {&k.text[i], 1}, kFieldLetters, pending ? kPendingText : kText);
        }
    }
    if (k.cursor_visible) {
        paint.box(static_cast<uint32_t>(std::lround(cursor_x)) - 1, feet(cursor_line) - 13, 2, 15, rgb(0x4080d8));
    }
}

void draw_choices(const Painter& paint, const KeyboardPicture& k) {
    constexpr uint32_t kX = 242, kY = 132, kWidth = 224, kHeight = 82;
    for (uint32_t row = 0; row < kHeight; ++row) {
        const float place = std::min(1.0f, static_cast<float>(row) / 24.0f);
        paint.box(kX, kY + row, kWidth, 1, mix(rgb(0x5dd1ff), rgb(0x78d9ff), place));
    }
    paint.frame(kX, kY, kWidth, kHeight, rgb(0x6e6e6e));
    float x = 252.0f;
    uint32_t y = 153;
    for (const auto& choice : k.choices) {
        const float width = Painter::width(choice, kChoiceLetters);
        if (x + width > 460.0f) {
            x = 252.0f;
            y += 18;
        }
        if (y > kY + kHeight) break;
        paint.text(x + 1.0f, y + 2, choice, kChoiceLetters, rgb(0x46a8dc));
        paint.text(x, y, choice, kChoiceLetters, kWhite);
        x += width + 9.0f;
    }
}

} // namespace

const std::vector<KeyPlace>& keyboard_keys(bool full_size) {
    static const auto make = [](bool full) {
        std::vector<KeyPlace> keys;
        const std::array<Key, 3> first = {Key::Space, Key::Enter, Key::Cancel};
        const std::array<uint32_t, 3> wide = {7, 84, 161};
        for (size_t i = 0; i < 3; ++i) keys.push_back({first[i], 0, 0, wide[i], 32, 72, 29});
        const std::array<Key, 6> second = {Key::Left, Key::Up, Key::Down, Key::Right, Key::Erase, Key::Help};
        const std::array<uint32_t, 6> small = {7, 46, 84, 123, 161, 200};
        for (size_t i = 0; i < 6; ++i) keys.push_back({second[i], 0, 1, small[i], 68, 33, 29});
        size_t number = 0;
        if (!full) {
            for (uint32_t i = 0; i < 12; ++i) {
                const Key key = i == 9 ? Key::Case : i == 11 ? Key::Break : Key::Characters;
                keys.push_back({key, number, 2 + i / 3, wide[i % 3], 104 + i / 3 * 36, 72, 29});
                if (key == Key::Characters) ++number;
            }
            return keys;
        }
        for (uint32_t i = 0; i < 40; ++i) {
            const uint32_t column = i % 10, x = column < 5 ? 7 + column * 46 : 240 + (column - 5) * 47;
            keys.push_back({Key::Characters, number++, 2 + i / 10, x, 104 + i / 10 * 28, 42, 23});
        }
        for (uint32_t i = 0; i < 5; ++i) {
            keys.push_back({i == 0 ? Key::Shift : i == 1 ? Key::Caps : Key::Blank, 0, 6, 7 + i * 46, 216, 42, 23});
        }
        return keys;
    };
    static const std::vector<KeyPlace> telephone = make(false), full = make(true);
    return full_size ? full : telephone;
}

void draw_keyboard(uint32_t* pixels, uint32_t width, uint32_t height, const KeyboardPicture& k) {
    const Painter paint(pixels, width, height);
    if (k.help) {
        draw_help(paint, k);
        return;
    }
    const auto& keys = keyboard_keys(k.full_size);
    for (size_t i = 0; i < keys.size(); ++i) {
        const std::u16string label = i < k.labels.size() ? k.labels[i] : std::u16string{};
        // The key for a line break is an ordinary one when there is only one line.
        draw_key(paint, keys[i], i == k.selected, keys[i].key == Key::Break && !k.can_break);
        label_key(paint, keys[i], k, label);
    }
    const uint32_t field = k.full_size ? 65 : k.choices.empty() ? 102 : 188;
    paint.shadow(kFieldX, kFieldY, kFieldWidth, field);
    paint.box(kFieldX, kFieldY, kFieldWidth, field, rgb(0xe3e9ed));
    paint.box(kFieldX + 2, kFieldY + 2, kFieldWidth - 4, field - 4, rgb(0xf5f5f5));
    draw_text(paint, k, k.choices.empty() ? field : 98);
    if (!k.choices.empty()) draw_choices(paint, k);

    std::u16string_view description = k.description;
    description = description.substr(0, description.find(u'\n'));
    const float length = Painter::width(description, kDescriptionLetters);
    paint.text(std::max(static_cast<float>(kFieldX), 469.0f - length), 238, description, kDescriptionLetters, kWhite, true);
    paint.box(kFieldX + 1, 243, kFieldWidth, 1, kBlack, 0.5f);
    paint.box(kFieldX, 242, kFieldWidth, 1, kWhite);

    paint.box(358, 255, 40, 14, kBlack, 0.6f);
    paint.frame(358, 255, 40, 14, kWhite);
    paint.text(361.0f, 266, u"SELECT", {9.5f, 0.95f, false}, kWhite);
    const uint32_t first = k.mode.size() > 1 ? 24 : 16;
    paint.box(405, 254, first + 16, 16, kBlack, 0.6f);
    paint.frame(405, 254, first, 16, kWhite);
    paint.frame(404 + first, 254, 16, 16, kWhite);
    const Letters letters{12.0f, k.mode.size() > 1 ? 0.8f : 1.0f, false};
    paint.text(405.0f + (static_cast<float>(first) - Painter::width(k.mode, letters)) / 2.0f, 266, k.mode, letters, kWhite);
    paint.text(409.0f + static_cast<float>(first), 266, u"0", {12.0f, 1.0f, false}, kWhite);
}

} // namespace anypsp::prx
