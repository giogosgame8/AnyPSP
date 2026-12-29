// Draws the on-screen keyboard with the pictures of the PSP's own (`osk_plugin.rco`) and its fonts, both from the user's
// copy of the PSP's files. Places and sizes are those written in that file. What the PSP's program does beyond the file
// is not known; these follow pictures of a real one: the height of the text field, the box of a key's characters, where
// the shadows of the keys are, and that the glow around the selected key stands still.
#include "font/pgf_font.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceUtility/dialog_screen.hpp"
#include "media/resource_file.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace anypsp::prx {
namespace {

using media::ResourceFile;
using Picture = ResourceFile::Picture;

struct Original {
    std::unique_ptr<ResourceFile> file;
    std::vector<std::unique_ptr<font::Font>> fonts; ///< the first one that has a character is used
    std::map<char16_t, std::pair<const font::Font*, font::Glyph>> glyphs;
};
Original g_original;

struct Color {
    float red = 1, green = 1, blue = 1;
};
constexpr Color kWhite{}, kText{0.47f, 0.47f, 0.47f}, kChoices{0.48f, 0.85f, 1.0f}, kPending{0.23f, 0.48f, 0.82f};
constexpr float kFieldSize = 8.2f, kChoiceSize = 7.605f; // points

class Screen {
public:
    Screen(uint32_t* pixels, uint32_t width, uint32_t height) : m_pixels(pixels), m_width(width), m_height(height) {}

    void box(float x, float y, float width, float height, Color color, float amount = 1.0f) const {
        const uint32_t rgb = pack(color);
        const int left = whole(x), top = whole(y), right = whole(x + width), bottom = whole(y + height);
        for (int row = top; row < bottom; ++row) {
            for (int column = left; column < right; ++column) mix(column, row, rgb, amount);
        }
    }
    /// Stretched to a size. Shadows are taken away from what is there instead of covering it.
    void picture(const std::string& name, float x, float y, float width, float height, bool shadow = false) const {
        draw(name, x, y, width, height, shadow, [](float at, float size, float from) { return at * from / size; });
    }
    void picture(const std::string& name, float x, float y) const {
        if (const Picture* p = find(name)) picture(name, x, y, static_cast<float>(p->width), static_cast<float>(p->height));
    }
    /// Only the middle is stretched, the edges keep their size.
    void frame(const std::string& name, float x, float y, float width, float height, bool shadow = false, bool turned = false) const {
        draw(name, x, y, width, height, shadow, [](float at, float size, float from) {
            const float half = std::floor(std::min(size, from) / 2.0f);
            return at < half ? at : at >= size - half ? from - (size - at) : from / 2.0f;
        }, turned);
    }
    static const Picture* find(const std::string& name) { return g_original.file->picture(name); }

    /// Returns where the text ends. `y` is the line on which the letters stand.
    float text(float x, float y, std::u16string_view text, float size, Color color) const {
        for (const char16_t c : text) {
            const auto& [font, glyph] = letter(c);
            if (!font) continue;
            const float scale = size / font->point_size();
            const float left = x + static_cast<float>(glyph.left) * scale, top = y - static_cast<float>(glyph.top) * scale;
            const int first_row = static_cast<int>(std::floor(top)), first = static_cast<int>(std::floor(left));
            const int rows = static_cast<int>(static_cast<float>(glyph.height) * scale) + 2;
            const int columns = static_cast<int>(static_cast<float>(glyph.width) * scale) + 2;
            for (int row = first_row; row < first_row + rows; ++row) {
                for (int column = first; column < first + columns; ++column) {
                    const float amount = coverage(glyph, (static_cast<float>(column) + 0.5f - left) / scale - 0.5f,
                                                  (static_cast<float>(row) + 0.5f - top) / scale - 0.5f);
                    if (amount > 0.0f) mix(column, row, pack(color), amount);
                }
            }
            x += static_cast<float>(glyph.advance_h) / 64.0f * scale;
        }
        return x;
    }
    static float width(std::u16string_view text, float size) {
        float result = 0;
        for (const char16_t c : text) {
            const auto& [font, glyph] = letter(c);
            if (font) result += static_cast<float>(glyph.advance_h) / 64.0f * size / font->point_size();
        }
        return result;
    }

private:
    static int whole(float value) { return static_cast<int>(std::lround(value)); }
    static uint32_t pack(Color c) {
        const auto part = [](float value) { return static_cast<uint32_t>(std::lround(value * 255.0f)); };
        return part(c.red) | part(c.green) << 8 | part(c.blue) << 16;
    }
    uint32_t* at(int x, int y) const {
        if (x < 0 || y < 0 || x >= static_cast<int>(m_width) || y >= static_cast<int>(m_height)) return nullptr;
        return &m_pixels[static_cast<size_t>(y) * m_width + static_cast<size_t>(x)];
    }
    void mix(int x, int y, uint32_t color, float amount) const {
        uint32_t* pixel = at(x, y);
        if (!pixel) return;
        uint32_t result = 0xff000000u;
        for (uint32_t shift = 0; shift < 24; shift += 8) {
            const float under = static_cast<float>(*pixel >> shift & 0xffu), over = static_cast<float>(color >> shift & 0xffu);
            result |= static_cast<uint32_t>(std::lround(under + (over - under) * std::min(amount, 1.0f))) << shift;
        }
        *pixel = result;
    }
    static const std::pair<const font::Font*, font::Glyph>& letter(char16_t c) {
        const auto [known, added] = g_original.glyphs.try_emplace(c);
        if (added) {
            for (const auto& font : g_original.fonts) {
                if (font->find(c, false, known->second.second) != font::Font::Result::Found) continue;
                known->second.first = font.get();
                break;
            }
        }
        return known->second;
    }
    static float coverage(const font::Glyph& glyph, float x, float y) {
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
    template <class Place>
    void draw(const std::string& name, float x, float y, float width, float height, bool shadow, const Place& place,
              bool turned = false) const {
        const Picture* p = find(name);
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
                if (!shadow) {
                    mix(left + column, top + row, color, static_cast<float>(color >> 24) / 255.0f);
                } else if (uint32_t* pixel = at(left + column, top + row)) {
                    uint32_t result = 0xff000000u;
                    for (uint32_t shift = 0; shift < 24; shift += 8) {
                        const uint32_t under = *pixel >> shift & 0xffu, less = color >> shift & 0xffu;
                        result |= (under > less ? under - less : 0u) << shift;
                    }
                    *pixel = result;
                }
            }
        }
    }

    uint32_t* m_pixels;
    uint32_t m_width, m_height;
};

/// The last letter in the names of pictures with words. The PSP has one set for both kinds of Chinese.
char letter_of(uint32_t language) {
    constexpr std::string_view kLetters = "JEFSDINPRKUU";
    return language < kLetters.size() ? kLetters[language] : 'E';
}

/// The picture on a key with characters.
std::string label_of(const KeyPlace& key, const KeyboardPicture& k, const std::u16string& label) {
    if (label.empty()) return {};
    if (label.size() > 1) return k.full_size ? "" : "LA" + std::to_string((key.number + 1) % 10);
    const char16_t c = label[0];
    if (c >= u'0' && c <= u'9') return {'L', static_cast<char>(c)};
    if (c >= u'A' && c <= u'Z') return {'Q', static_cast<char>(c)};
    if (c >= u'a' && c <= u'z') return {'Q', 'L', static_cast<char>(c - 32)};
    return c == u',' ? "QCO" : c == u'.' ? "QPE" : "";
}

/// Puts a picture in the middle of a key.
void draw_around(const Screen& screen, const KeyPlace& key, const std::string& name, float moved, bool shadow) {
    const Picture* p = Screen::find(name);
    if (!p) return;
    const auto width = static_cast<float>(p->width), height = static_cast<float>(p->height);
    screen.picture(name, static_cast<float>(key.x) + (static_cast<float>(key.width) - width) / 2 + moved,
                   static_cast<float>(key.y) + (static_cast<float>(key.height) - height) / 2 + moved, width, height, shadow);
}
/// Chooses the picture for the size of a key.
std::string for_size(const KeyPlace& key, const char* wide, const char* small, const char* full, const char* low) {
    return key.width > 60 ? wide : key.width < 40 ? small : key.height < 25 ? low : full;
}

void draw_key(const Screen& screen, const KeyPlace& key, const KeyboardPicture& k, const std::u16string& label, bool selected) {
    const auto x = static_cast<float>(key.x), y = static_cast<float>(key.y);
    const auto width = static_cast<float>(key.width), height = static_cast<float>(key.height);
    const bool wide = key.width > 60, low = key.height < 25;

    const std::string language(1, letter_of(k.language));
    std::string button = wide ? "WW" : low ? "MB5" : "MW5", sign, word;
    const bool web = k.mode == u"URL";
    switch (key.key) {
    case Key::Space: button = "WC"; sign = "A"; word = "SP" + language; break;
    case Key::Enter: button = "WG"; sign = "ST"; word = "EN" + language; break;
    case Key::Cancel: button = "WG"; sign = k.cross_confirms ? "O" : "X"; word = "CA" + language; break;
    case Key::Left: button = "AL"; break;
    case Key::Up: button = "AU"; break;
    case Key::Down: button = "AD"; break;
    case Key::Right: button = "AR"; break;
    case Key::Erase: button = "BS"; break;
    case Key::Help: button = "HL"; break;
    case Key::Case: button = "WC"; word = web ? "UH" : "AA"; break;
    case Key::Break:
        button = web || k.can_break ? "WC" : "WW";
        word = web ? "UC" : k.can_break ? "CR" : "";
        break;
    case Key::Shift: button = k.shift ? "SFP" : "SFT"; break;
    case Key::Caps: button = k.caps ? "CPP" : "CPS"; break;
    case Key::Characters: word = label_of(key, k, label); break;
    case Key::Blank: break;
    }
    screen.picture(button, x, y, width, height);
    screen.picture(sign, x + 3, y + 2);
    if (const Picture* p = Screen::find(word)) {
        const bool green = key.key == Key::Space || key.key == Key::Enter || key.key == Key::Cancel;
        const float side = green ? 4.0f : 3.0f, below = wide ? 3.0f : 1.0f;
        screen.picture(word, x + width - side - static_cast<float>(p->width), y + height - below - static_cast<float>(p->height));
    }
    if (selected) draw_around(screen, key, for_size(key, "FW", "FN", "F5A", "F5B"), 0, false);
}

void draw_text(const Screen& screen, const KeyboardPicture& k, float height) {
    constexpr float kLeft = 247, kRight = 449, kLine = 20, kFirst = 53;
    struct Place { float x; uint32_t line; };
    std::vector<Place> places; // of each character and the end
    Place next{kLeft, 0};
    for (const char16_t c : k.text) {
        const float width = c == u'\n' ? 0.0f : Screen::width({&c, 1}, kFieldSize);
        if (next.x + width > kRight) next = {kLeft, next.line + 1};
        places.push_back(next);
        next.x += width;
        if (c == u'\n') next = {kLeft, next.line + 1};
    }
    places.push_back(next);
    const auto shown = static_cast<uint32_t>((height - 6) / kLine);
    const Place cursor = places[std::min(k.cursor, k.text.size())];
    const uint32_t first = cursor.line >= shown ? cursor.line - shown + 1 : 0;
    for (size_t i = 0; i < places.size(); ++i) {
        const Place at = places[i];
        if (at.line < first || at.line >= first + shown) continue;
        const float y = kFirst + static_cast<float>(at.line - first) * kLine;
        if (i == k.text.size()) screen.text(at.x + 1, y, u"\u25c1", kFieldSize, {0.56f, 0.56f, 0.56f});
        else if (k.text[i] != u'\n') {
            const bool pending = i < k.cursor && i + k.pending >= k.cursor;
            screen.text(at.x, y, {&k.text[i], 1}, kFieldSize, pending ? kPending : kText);
        }
    }
    if (k.cursor_visible) {
        screen.box(cursor.x - 1, kFirst + static_cast<float>(cursor.line - first) * kLine - 14, 2, 16, {0.25f, 0.5f, 0.85f});
    }
}

void draw_choices(const Screen& screen, const KeyboardPicture& k) {
    constexpr float kLeft = 247, kRight = 457, kHeight = 80;
    screen.frame("MBS", 237, 126, 238, kHeight + 16, true);
    screen.box(243, 133, 222, kHeight, kChoices);
    screen.frame("MBX", 241, 131, 226, kHeight + 4);
    float x = kLeft + 3, y = 153;
    for (const auto& choice : k.choices) {
        const float width = Screen::width(choice, kChoiceSize);
        if (x + width > kRight) {
            x = kLeft + 3;
            y += 18;
        }
        if (y > 133 + kHeight) break;
        screen.text(x + 1, y + 1, choice, kChoiceSize, {0.27f, 0.66f, 0.86f});
        screen.text(x, y, choice, kChoiceSize, kWhite);
        x += width + 9;
    }
}

/// The page that explains the buttons, as it is in the file.
void draw_help(const Screen& screen, const KeyboardPicture& k) {
    screen.box(0, 0, 480, 272, {0, 0, 0}, 0.5f);
    for (const auto& element : g_original.file->page("GP")) {
        const Picture* p = Screen::find(element.picture);
        float width = element.width, height = element.height;
        if (p && width == 0) width = static_cast<float>(p->width);
        if (p && height == 0) height = static_cast<float>(p->height);
        float x = 240 + element.x, y = 136 - element.y;
        if (element.kind == ResourceFile::Kind::Text) {
            // The file explains the buttons for circle to confirm; the other way round, the two change places.
            constexpr size_t kCircle = 7, kCross = 14;
            size_t number = element.text;
            if (k.cross_confirms && (number == kCircle || number == kCross)) number = kCircle + kCross - number;
            std::u16string words = g_original.file->text(k.language, number);
            if (words.empty()) words = g_original.file->text(1, number);
            // The lines together are centered on the place; an empty last one counts.
            const float line = element.text_size * 128.0f / 72.0f + 2.0f;
            y += 5 - line / 2 * static_cast<float>(std::count(words.begin(), words.end(), u'\n'));
            for (size_t from = 0; from < words.size(); y += line) {
                const size_t to = std::min(words.find(u'\n', from), words.size());
                const std::u16string_view part = std::u16string_view(words).substr(from, to - from);
                screen.text(x + 1, y + 1, part, element.text_size, {0, 0, 0});
                screen.text(x, y, part, element.text_size, kWhite);
                from = to + 1;
            }
            continue;
        }
        // Shadows of upright lines are written lying down; the length of each is that of its line.
        const bool upright = element.start == "native:/SI3";
        if (upright) std::swap(width, height);
        x -= element.anchor & 1 ? 0.0f : element.anchor & 2 ? width : width / 2;
        y -= element.anchor & 0x10 ? 0.0f : element.anchor & 0x20 ? height : height / 2;
        const bool shadow = element.picture.ends_with('S');
        if (!p) screen.box(x, y, width, height, kWhite);
        else if (upright) screen.frame(element.picture, x, y, width, height, true, true);
        else if (element.keeps_edges) screen.frame(element.picture, x, y, width, height, shadow);
        else screen.picture(element.picture, x, y, width, height, shadow);
    }
}

} // namespace

void load_original_keyboard() {
    g_original = {};
    std::vector<uint8_t> data;
    if (vfs_read_file("flash0:/vsh/resource/osk_plugin.rco", data) != 0) return;
    auto file = ResourceFile::open(std::move(data));
    if (!file || !file->picture("WW") || !file->picture("TFB")) return;
    for (const char* name : {"ltn0", "jpn0", "kr0"}) {
        std::vector<uint8_t> letters;
        if (vfs_read_file("flash0:/font/" + std::string(name) + ".pgf", letters) != 0) continue;
        if (auto font = font::PgfFont::open(std::move(letters))) g_original.fonts.push_back(std::move(font));
    }
    if (!g_original.fonts.empty()) g_original.file = std::move(file);
}

bool draw_original_keyboard(uint32_t* pixels, uint32_t width, uint32_t height, const KeyboardPicture& k) {
    if (!g_original.file) return false;
    const Screen screen(pixels, width, height);
    if (k.help) {
        draw_help(screen, k);
        return true;
    }
    const auto& keys = keyboard_keys(k.full_size);
    const auto label = [&](size_t i) { return i < k.labels.size() ? k.labels[i] : std::u16string{}; };
    for (const auto& key : keys) draw_around(screen, key, for_size(key, "SHW", "SHN", "S5A", "S5A"), 2, true);
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i != k.selected) draw_key(screen, keys[i], k, label(i), false);
    }
    if (k.selected < keys.size()) draw_key(screen, keys[k.selected], k, label(k.selected), true);

    const float field = k.full_size ? 68.0f : k.choices.empty() ? 105.0f : 191.0f;
    screen.frame("GSH", 241, 33, 242, field + 7, true);
    screen.frame("TFB", 239, 31, 232, field);
    draw_text(screen, k, k.choices.empty() ? field : 98.0f);
    if (!k.choices.empty()) draw_choices(screen, k);

    std::u16string_view description = k.description;
    description = description.substr(0, description.find(u'\n'));
    const float start = std::max(240.0f, 470.0f - Screen::width(description, kChoiceSize));
    screen.text(start + 2, 239, description, kChoiceSize, {0, 0, 0});
    screen.text(start, 237, description, kChoiceSize, kWhite);
    screen.frame("MLS", 241, 238.5f, 234, 13, true);
    screen.box(240, 242, 230, 1, kWhite);

    screen.frame("MBS", 353, 248, 51, 30, true);
    screen.picture("MSE", 358, 255, 40, 14);
    const bool web = k.mode == u"URL";
    const std::string mode = web ? "MUR" : k.mode == u"A" ? "MA" : k.mode == u"a" ? "MLA" : "M0";
    const float wide = web ? 26.0f : 18.0f;
    screen.frame("MBS", 399, 248, wide + 12, 30, true);
    screen.frame("MBS", 396 + wide, 248, 30, 30, true);
    screen.frame("MBX", 404, 253, wide, 18);
    screen.frame("MBX", 401 + wide, 253, 18, 18);
    if (const Picture* p = Screen::find(mode)) {
        const float across = std::min(static_cast<float>(p->width), wide - 2);
        screen.picture(mode, 404 + (wide - across) / 2, 254, across, 16);
    }
    screen.picture("M0", 402 + wide, 254, 16, 16);
    return true;
}

} // namespace anypsp::prx
