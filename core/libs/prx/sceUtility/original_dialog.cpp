// Draws messages and the list of saves as the PSP does: with the pictures, places, sizes and words of its own files
// (`savedata_utility.rco`, `system_plugin.rco` and `system_plugin_fg.rco`) and its font, all from the user's copy.
// What those files do not say was measured in the PSP's menu, which has the same list and messages: where the lines are, how
// high a message is, the light behind the chosen answer, how strong shadows are, and how the list moves. In a game the list
// and the title are 6 points further right, as PPSSPP documents it too.
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceUtility/dialog_screen.hpp"
#include "libs/prx/sceUtility/original_screen.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace anypsp::prx {
namespace {

using media::ResourceFile;
using Color = ScreenColor;

struct Original {
    std::unique_ptr<ResourceFile> saves, words, signs;
    ScreenFonts fonts;
    uint32_t opened = 0, drawn = 0; ///< vblanks
    float position = 0;             ///< of the list, which follows the chosen save
    bool listed = false;
};
Original g_original;

constexpr Color kWhite{}, kBlack{0, 0, 0}, kLine{0.95f, 0.95f, 0.95f};
constexpr float kTitleSize = 8.2f, kMessageSize = 7.605f, kSmallSize = 7.02f, kDetailSize = 6.435f; // points
constexpr float kShadowX = 2.0f, kShadowY = 2.5f, kTextShadow = 0.1f, kPictureShadow = 0.32f, kSignShadow = 0.26f, kDamagedShadow = 0.18f;
constexpr float kIconWidth = 144, kIconHeight = 80, kIconMiddle = 98, kMiddle = 136, kTitleLeft = 180, kTextLeft = 175;
constexpr uint32_t kFadeVblanks = 12, kPulseVblanks = 72;

// Numbers of texts in system_plugin.rco.
enum : size_t { kYes = 1, kNo = 2, kEnter = 3, kBack = 4, kOk = 9 };

std::unique_ptr<ResourceFile> open_file(const char* name) {
    std::vector<uint8_t> data;
    if (vfs_read_file("flash0:/vsh/resource/" + std::string(name) + ".rco", data) != 0) return nullptr;
    return ResourceFile::open(std::move(data));
}

std::u16string words(const ResourceFile& file, uint32_t language, size_t number) {
    std::u16string text = file.text(language, number);
    return text.empty() ? file.text(1, number) : text;
}

/// How strong the lights are now that come and go: 0 to 1.
float pulse() {
    constexpr float kHalf = kPulseVblanks / 2.0f;
    return 1 - std::abs(static_cast<float>(display_vblanks() % kPulseVblanks) - kHalf) / kHalf;
}

void shadowed(const OriginalScreen& screen, float x, float y, std::u16string_view text, float size, float amount = 1.0f) {
    screen.text_shadow(x + kShadowX, y + kShadowY, text, size, kTextShadow * amount);
    screen.text(x, y, text, size, kWhite, amount);
}

/// Cuts a text into lines of at most `width`, at spaces where there are any.
std::vector<std::u16string> lines_of(std::u16string_view text, float size, float width) {
    std::vector<std::u16string> lines(1);
    float used = 0;
    for (const char16_t c : text) {
        if (c == u'\r') continue;
        if (c == u'\n') {
            lines.emplace_back();
            used = 0;
            continue;
        }
        const float wide = g_original.fonts.width({&c, 1}, size);
        if (used + wide > width && !lines.back().empty() && c != u' ') {
            std::u16string& line = lines.back();
            const size_t space = line.rfind(u' ');
            std::u16string rest = space == std::u16string::npos ? std::u16string{} : line.substr(space + 1);
            if (space != std::u16string::npos) line.resize(space + 1);
            used = g_original.fonts.width(rest, size);
            lines.push_back(std::move(rest));
        }
        lines.back() += c;
        used += wide;
    }
    return lines;
}

/// The message between two lines, and the answers below it.
void draw_message(const OriginalScreen& screen, const std::u16string& text, float middle, float width, float most_wide,
                  const DialogScreen& dialog) {
    constexpr size_t kMostLines = 10;
    auto lines = lines_of(text, kMessageSize, most_wide);
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    if (lines.size() > kMostLines) lines.resize(kMostLines);
    const auto count = static_cast<float>(lines.size());
    const bool asks = dialog.choices.size() == 2;
    const float height = 23 + 20 * count + (asks ? 32 : 0), top = std::floor(135.5f - height / 2 + 0.5f);
    screen.box(middle - width / 2, top, width, 1, kLine);
    screen.box(middle - width / 2, top + height, width, 1, kLine);

    float wide = 0;
    for (const auto& line : lines) wide = std::max(wide, g_original.fonts.width(line, kMessageSize));
    float y = top + 26 + count;
    for (const auto& line : lines) {
        shadowed(screen, middle - wide / 2, y, line, kMessageSize);
        y += 18.5f;
    }
    if (!asks) return;
    y += 14.5f;
    float x = middle - 55.5f; // the box of the first answer begins here
    for (size_t i = 0; i < 2; ++i) {
        const std::u16string answer = words(*g_original.words, dialog.language, i == 0 ? kYes : kNo);
        const float box = g_original.fonts.width(answer, kMessageSize) + 10;
        if (const auto* light = g_original.words->picture("tex_default_text_focus"); light && dialog.selected == i) {
            // Its picture has empty edges: only 28 x 16 of the 60 x 18 points are filled.
            const float across = (box - 2) / 28, down = 17.0f / 16;
            screen.image(*light, x + 1.5f - 16 * across, y - 14 - down, 60 * across, 18 * down, pulse());
        }
        shadowed(screen, x + 5, y, answer, kMessageSize, dialog.selected == i ? 1.0f : 0.75f);
        x += box + 31;
    }
}

/// What the buttons do, at the bottom.
void draw_buttons(const OriginalScreen& screen, const DialogScreen& dialog, bool enter, bool back) {
    for (const bool cross : {true, false}) {
        const bool enters = cross == dialog.cross_confirms;
        if (enters ? !enter : !back) continue;
        const float x = cross ? 189.0f : 267.0f, y = 261;
        const auto sign = [&](const std::string& name, float moved, bool shadow) {
            const auto* p = g_original.signs->picture(name);
            if (!p) return;
            const auto width = static_cast<float>(p->width), height = static_cast<float>(p->height);
            screen.image(*p, x + moved - width / 2, y + moved - height / 2, width, height, shadow ? kSignShadow : 1, shadow);
        };
        sign(cross ? "tex_cross_shadow" : "tex_circle_shadow", 2, true);
        sign(cross ? "tex_cross" : "tex_circle", 0, false);
        shadowed(screen, x + 9, y + 5, words(*g_original.words, dialog.language, enters ? kEnter : kBack), kSmallSize);
    }
}

void draw_title(const OriginalScreen& screen, const std::u16string& title) {
    // The bar is a picture of 46 lines of which the upper half is outside of the screen.
    if (const auto* bar = g_original.signs->picture("tex_infobar")) {
        for (uint32_t y = 0; y < 22; ++y) {
            const uint32_t row = std::min((y + 24) * bar->height / 46, bar->height - 1);
            screen.box(0, static_cast<float>(y), 480, 1, {0.4f, 0.4f, 0.4f}, static_cast<float>(bar->pixels[row * bar->width] >> 24) / 255.0f);
        }
    }
    if (const auto* sign = g_original.saves->picture("tex_infobar_icon")) screen.image(*sign, 4, -2, 24, 24);
    screen.text(30, 17, title, kTitleSize, kWhite);
}

/// The picture of a save around a middle point. `chosen` is 1 for the chosen one and 0 for the others, `light` how much the
/// chosen one in the list shines.
void draw_icon(const OriginalScreen& screen, const SaveEntry& save, float x, float y, float width, float chosen, float light) {
    const float height = width * kIconHeight / kIconWidth, scale = width / kIconWidth;
    const bool broken = save.exists && save.broken;
    const auto around = [&](const char* name, float moved, float amount, bool shadow) {
        const auto* p = g_original.saves->picture(name);
        if (!p || amount <= 0) return;
        const float across = static_cast<float>(p->width) * scale, down = static_cast<float>(p->height) * scale;
        screen.image(*p, x + moved - across / 2, y + moved - down / 2, across, down, amount, shadow);
    };
    if (broken) { // it can be seen through, so only its sign has a shadow and a light
        around("tex_broken_data_s", 2 * scale, kDamagedShadow, true);
        around("tex_broken_data_f", 0, light, false);
        around("tex_broken_data", 0, 1, false);
        return;
    }
    if (const auto* shine = g_original.saves->picture("tex_f"); shine && light > 0) {
        const float edge = 21.1f * scale;
        screen.around_box(*shine, x - width / 2 - edge, y - height / 2 - edge, width + 2 * edge, height + 2 * edge, 1.165f * scale, light, false);
    }
    if (const auto* shadow = g_original.saves->picture("tex_s")) {
        const float edge = 7.3f * scale, moved = 0.16f + 0.84f * chosen; // the chosen one is further above the ground
        screen.around_box(*shadow, x - width / 2 - edge + 7 * moved, y - height / 2 - edge + 8.7f * moved, width + 2 * edge,
                          height + 2 * edge, 1.54f * scale, kPictureShadow, true);
    }
    if (save.icon && save.icon->height != 0) {
        const float across = std::min(height * static_cast<float>(save.icon->width) / static_cast<float>(save.icon->height), width);
        screen.box(x - across / 2, y - height / 2, across, height, kBlack);
        screen.image(*save.icon, x - across / 2, y - height / 2, across, height);
        return;
    }
    around(save.exists ? "tex_default_icon" : "tex_new", 0, 1, false); // these have an empty edge
}

void draw_list(const OriginalScreen& screen, const DialogScreen& dialog, uint32_t passed) {
    const auto& saves = dialog.save->entries;
    const auto target = static_cast<float>(dialog.selected);
    if (!std::exchange(g_original.listed, true)) g_original.position = target;
    for (uint32_t i = 0; i < std::min(passed, 60u); ++i) g_original.position += (target - g_original.position) / 3;
    const float away = std::abs(target - g_original.position);

    const auto draw = [&](size_t i) {
        constexpr float kStep = 75, kSmall = 81, kSmallHigh = 45;
        const float from = static_cast<float>(i) - g_original.position, distance = std::abs(from);
        const float y = std::copysign(distance < 1 ? distance * kStep : kStep + (distance - 1) * kSmallHigh, from) + kMiddle;
        if (y < -kIconHeight || y > 272 + kIconHeight) return;
        const float chosen = std::max(1 - distance, 0.0f);
        draw_icon(screen, saves[i], kIconMiddle, y, kSmall + (kIconWidth - kSmall) * chosen, chosen, chosen * pulse());
    };
    for (size_t i = 0; i < saves.size(); ++i) {
        if (i != dialog.selected) draw(i);
    }
    if (dialog.selected >= saves.size()) return;
    draw(dialog.selected);

    const float amount = std::clamp(1 - away * 10, 0.0f, 1.0f);
    if (amount <= 0) return;
    const SaveEntry& save = saves[dialog.selected];
    if (!save.exists || save.broken) { // "New" and "Corrupted Data"
        shadowed(screen, kTitleLeft, kMiddle + 6, words(*g_original.saves, dialog.language, save.broken ? 23 : 49), kTitleSize, amount);
        return;
    }
    if (const auto* line = g_original.saves->picture("tex_line_s")) screen.image(*line, kTitleLeft - 2, 128, 308, 20, 0.22f * amount, true);
    if (const auto* line = g_original.saves->picture("tex_line")) screen.image(*line, kTitleLeft, 134, 300, 4, 0.9f * amount);
    shadowed(screen, kTitleLeft, 131.2f, save.title, kTitleSize, amount);
    shadowed(screen, kTitleLeft, 151, save.time + u"  " + save.size, kDetailSize, amount);
    shadowed(screen, kTextLeft, 176, save.save_title, kMessageSize, amount);
    float y = 198;
    for (const auto& line : lines_of(save.detail, kDetailSize, 300)) {
        if (y > 245) break;
        shadowed(screen, kTextLeft, y, line, kDetailSize, amount);
        y += 14;
    }
}

void draw_save(const OriginalScreen& screen, const DialogScreen& dialog, uint32_t passed) {
    const SaveScreen& save = *dialog.save;
    const size_t title = save.action == SaveScreen::Action::Load ? 48 : save.action == SaveScreen::Action::Save ? 47 : 0;
    if (save.part == SaveScreen::Part::List) {
        draw_list(screen, dialog, passed);
    } else {
        g_original.listed = false;
        if (save.chosen < save.entries.size()) {
            const SaveEntry& one = save.entries[save.chosen];
            draw_icon(screen, one, kIconMiddle, kMiddle, kIconWidth, 1, 0);
            shadowed(screen, 5, 213, one.save_title, kSmallSize);
            shadowed(screen, 5, 230, one.time, kSmallSize);
            shadowed(screen, 5, 247, one.size, kSmallSize);
        }
        draw_message(screen, words(*g_original.saves, dialog.language, save.words), 333.5f, 264, 254, dialog);
    }
    const bool message = save.part == SaveScreen::Part::Message;
    if (save.part != SaveScreen::Part::Working) draw_buttons(screen, dialog, !message, true);
    draw_title(screen, words(*g_original.saves, dialog.language, title));
}

} // namespace

std::u16string utf16_of(std::string_view text) {
    std::u16string result;
    for (size_t i = 0; i < text.size();) {
        const auto first = static_cast<uint8_t>(text[i++]);
        const size_t more = first < 0x80 ? 0 : first >= 0xc2 && first < 0xe0 ? 1 : first >= 0xe0 && first < 0xf0 ? 2 : first >= 0xf0 && first < 0xf5 ? 3 : 4;
        uint32_t code = more == 0 ? first : more == 4 ? 0xfffdu : first & (0x3fu >> more);
        for (size_t k = 0; more < 4 && k < more; ++k) {
            if (i >= text.size() || (static_cast<uint8_t>(text[i]) & 0xc0) != 0x80) {
                code = 0xfffd;
                break;
            }
            code = code << 6 | (static_cast<uint8_t>(text[i++]) & 0x3fu);
        }
        if (code >= 0x10000) {
            result += static_cast<char16_t>(0xd800 + ((code - 0x10000) >> 10 & 0x3ff));
            code = 0xdc00 + (code & 0x3ff);
        }
        result += static_cast<char16_t>(code);
    }
    return result;
}

void load_original_dialogs() {
    g_original = {};
    g_original.opened = g_original.drawn = display_vblanks();
    auto saves = open_file("savedata_utility"), words_file = open_file("system_plugin"), signs = open_file("system_plugin_fg");
    if (!saves || !words_file || !signs || words(*words_file, 1, kBack).empty() || words(*saves, 1, 46).empty()) return;
    g_original.fonts.load();
    if (g_original.fonts.empty()) return;
    g_original.saves = std::move(saves);
    g_original.words = std::move(words_file);
    g_original.signs = std::move(signs);
}

bool draw_original_dialog(uint32_t* pixels, uint32_t width, uint32_t height, const DialogScreen& dialog) {
    if (!g_original.saves || width < 480 || height < 272) return false;
    const uint32_t now = display_vblanks(), passed = now - std::exchange(g_original.drawn, now);
    const size_t size = static_cast<size_t>(width) * height;
    const uint32_t shown = now - g_original.opened;
    const std::vector<uint32_t> before = shown < kFadeVblanks ? std::vector<uint32_t>(pixels, pixels + size) : std::vector<uint32_t>{};

    const OriginalScreen screen(pixels, width, height, *g_original.saves, g_original.fonts);
    screen.box(0, 0, static_cast<float>(width), static_cast<float>(height), kBlack, 0.125f);
    if (dialog.save) {
        draw_save(screen, dialog, passed);
    } else {
        draw_message(screen, utf16_of(dialog.text), 240, 360, 340, dialog);
        draw_buttons(screen, dialog, !dialog.choices.empty(), true);
    }
    for (size_t i = 0; i < before.size(); ++i) { // it appears slowly
        uint32_t result = 0xff000000u;
        for (uint32_t shift = 0; shift < 24; shift += 8) {
            const uint32_t from = before[i] >> shift & 0xffu, to = pixels[i] >> shift & 0xffu;
            result |= (from * (kFadeVblanks - shown) + to * shown) / kFadeVblanks << shift;
        }
        pixels[i] = result;
    }
    return true;
}

} // namespace anypsp::prx
