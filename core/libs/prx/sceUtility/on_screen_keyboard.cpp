#include "libs/prx/sceUtility/on_screen_keyboard.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace anypsp::prx {
namespace {

// The keys of the telephone layout in the order of their numbers.
constexpr std::array<std::u16string_view, 11> kPrinted = {u".@1",  u"ABC2",  u"DEF3", u"GHI4",  u"JKL5", u"MNO6",
                                                          u"PQRS7", u"TUV8", u"WXYZ9", u"/=0", u""};
constexpr std::u16string_view kFullSize = u"1234567890qwertyuiopasdfghjkl zxcvbnm,. "; // space: not known

/// The shortcuts for web addresses that the sources show: those of ABC2 in a photo, the others in the manuals.
std::vector<std::u16string> web_shortcuts(size_t number) {
    switch (number) {
    case 1: return {u".ac", u".asn", u".at", u".au/", u".be/", u".co", u".com", u".ca/", u".cgi", u".ch/", u".cn/"};
    case 3: return {u".gif", u".html"};
    case 4: return {u".jp/"};
    case 5: return {u".ne"};
    default: return {};
    }
}

bool is_small(char16_t c) { return c >= u'a' && c <= u'z'; }
bool is_capital(char16_t c) { return c >= u'A' && c <= u'Z'; }
bool is_digit(char16_t c) { return c >= u'0' && c <= u'9'; }
char16_t other_case(char16_t c) {
    return is_capital(c) ? static_cast<char16_t>(c + 32) : is_small(c) ? static_cast<char16_t>(c - 32) : c;
}

} // namespace

void OnScreenKeyboard::open(std::u16string text, size_t room, size_t lines, uint32_t held, uint32_t input_types) {
    *this = OnScreenKeyboard{};
    text_ = std::move(text);
    cursor_ = text_.size();
    room_ = room;
    lines_ = lines;
    held_ = held;
    // Without any Latin characters nothing could be entered here, so then all modes are offered.
    types_ = input_types & (kOskDigits | kOskSymbols | kOskSmall | kOskCapitals | kOskWeb);
    capitals_ = (types_ & kOskCapitals) && !(types_ & kOskSmall);
    set_mode(offers(Mode::Letters) ? Mode::Letters : offers(Mode::Numbers) ? Mode::Numbers : Mode::Web);
}

bool OnScreenKeyboard::allowed(char16_t c) const {
    // The mode with letters always has all of them, and digits too. A game that suggests a name in capitals asks for
    // small letters only.
    return offers(Mode::Letters) || offers(Mode::Web) || is_digit(c);
}

bool OnScreenKeyboard::offers(Mode mode) const {
    if (types_ == 0) return true;
    if (mode == Mode::Web) return (types_ & kOskWeb) != 0;
    if (mode == Mode::Numbers) return (types_ & kOskDigits) != 0;
    return (types_ & (kOskSmall | kOskCapitals | kOskSymbols)) != 0;
}

void OnScreenKeyboard::set_mode(Mode mode) {
    mode_ = mode;
    pending_ = 0;
    shift_ = false;
    selected_ = 9; // the first one with characters, in both layouts
}

OnScreenKeyboard::Choices OnScreenKeyboard::choices_of(const KeyPlace& key) const {
    Choices result;
    const auto add = [&](char16_t c) {
        if (c != u' ' && allowed(c)) result.emplace_back(1, c);
    };
    if (key.key == Key::Case && mode_ == Mode::Web) return {u"http://"};
    if (key.key == Key::Break && mode_ == Mode::Web) return {u".com"};
    if (key.key != Key::Characters) return result;
    if (mode_ == Mode::FullSize) {
        const char16_t c = kFullSize[key.number];
        add(capitals_ != shift_ ? other_case(c) : c);
        return result;
    }
    const std::u16string_view all = kPrinted[key.number];
    const char16_t digit = all.back();
    if (mode_ == Mode::Letters || mode_ == Mode::Web) {
        const bool capitals_first = capitals_ && mode_ == Mode::Letters;
        const auto letters = all.substr(0, all.size() - 1);
        for (const char16_t c : letters) add(capitals_first ? c : other_case(c));
        if (mode_ == Mode::Letters && is_capital(letters[0])) {
            for (const char16_t c : letters) add(capitals_first ? other_case(c) : c);
        }
    }
    add(digit);
    if (mode_ == Mode::Web) {
        for (auto& shortcut : web_shortcuts(key.number)) result.push_back(std::move(shortcut));
    }
    return result;
}

std::u16string OnScreenKeyboard::label_of(const KeyPlace& key) const {
    if (key.key == Key::Case && mode_ != Mode::Web) return u"a/A";
    if (key.key == Key::Shift) return u"Shift";
    if (key.key == Key::Caps) return u"Caps";
    if (key.key == Key::Characters && (mode_ == Mode::Letters || mode_ == Mode::Web)) return std::u16string(kPrinted[key.number]);
    const Choices choices = choices_of(key);
    return choices.empty() ? u"" : choices[0];
}

void OnScreenKeyboard::move_selection(uint32_t pressed) {
    const auto& keys = keyboard_keys(mode_ == Mode::FullSize);
    const uint32_t row = keys[selected_].row;
    if ((pressed & PSP_CTRL_LEFT) && selected_ > 0 && keys[selected_ - 1].row == row) --selected_;
    if ((pressed & PSP_CTRL_RIGHT) && selected_ + 1 < keys.size() && keys[selected_ + 1].row == row) ++selected_;
    const auto go = [&](uint32_t to) { // to the closest one of that row
        if (to == 1 && keys[selected_].width > 60) { // the PSP's file names these three
            constexpr std::array<size_t, 3> kBelow = {4, 5, 7};
            selected_ = kBelow[std::min<size_t>(keys[selected_].x / 77, 2)];
            return;
        }
        const auto middle = [](const KeyPlace& key) { return static_cast<int>(2 * key.x + key.width); };
        const int from = middle(keys[selected_]);
        int best = 1 << 20;
        for (size_t i = 0; i < keys.size(); ++i) {
            const int distance = std::abs(middle(keys[i]) - from);
            if (keys[i].row != to || distance >= best) continue;
            best = distance;
            selected_ = i;
        }
    };
    if ((pressed & PSP_CTRL_UP) && row > 0) go(row - 1);
    if ((pressed & PSP_CTRL_DOWN) && row < keys.back().row) go(row + 1);
}

void OnScreenKeyboard::insert(std::u16string_view added) {
    if (text_.size() + added.size() > room_) return;
    text_.insert(cursor_, added);
    cursor_ += added.size();
}

void OnScreenKeyboard::type(char16_t c) {
    pending_ = 0;
    if (allowed(c)) insert({&c, 1});
}

void OnScreenKeyboard::drop_pending() {
    cursor_ -= pending_;
    text_.erase(cursor_, pending_);
    pending_ = 0;
}

void OnScreenKeyboard::erase() {
    pending_ = 0;
    if (cursor_ > 0) text_.erase(--cursor_, 1);
}

void OnScreenKeyboard::press_characters(const KeyPlace& key) {
    const Choices choices = choices_of(key);
    if (choices.empty()) return;
    size_t next = 0;
    if (pending_ > 0 && pending_key_ == selected_) {
        next = (turn_ + 1) % choices.size();
        // Shortcuts that are too long for what is left are passed over; the first choice always fits.
        while (next != 0 && text_.size() - pending_ + choices[next].size() > room_) next = (next + 1) % choices.size();
        drop_pending();
    }
    const size_t size = text_.size();
    insert(choices[next]);
    // With one choice on the key there is nothing to change.
    pending_ = choices.size() > 1 ? text_.size() - size : 0;
    turn_ = next;
    pending_key_ = selected_;
    shift_ = false;
}

/// To the same place in the line above or below, or as far as that goes.
void OnScreenKeyboard::move_line(bool up) {
    const auto start_of = [&](size_t at) {
        const size_t line_break = at == 0 ? std::u16string::npos : text_.rfind(u'\n', at - 1);
        return line_break == std::u16string::npos ? size_t{0} : line_break + 1;
    };
    const size_t start = start_of(cursor_), across = cursor_ - start;
    const size_t end = std::min(text_.find(u'\n', cursor_), text_.size());
    if (up && start > 0) cursor_ = std::min(start_of(start - 1) + across, start - 1);
    if (!up && end < text_.size()) cursor_ = std::min(end + 1 + across, std::min(text_.find(u'\n', end + 1), text_.size()));
}

DialogAnswer OnScreenKeyboard::press(const KeyPlace& place) {
    const Key key = place.key;
    if (key == Key::Characters || (mode_ == Mode::Web && (key == Key::Case || key == Key::Break))) {
        press_characters(place);
        return DialogAnswer::Pending;
    }
    if (key == Key::Case) {
        capitals_ = !capitals_;
        // The choices of the key now start with the other case, so the same place is the same letter.
        if (pending_ == 1) text_[cursor_ - 1] = other_case(text_[cursor_ - 1]);
        return DialogAnswer::Pending;
    }
    const bool was_pending = pending_ > 0;
    if (key == Key::Cancel && was_pending) drop_pending(); // only what is not confirmed yet
    pending_ = 0;
    switch (key) {
    case Key::Space: type(u' '); break;
    case Key::Enter: return was_pending ? DialogAnswer::Pending : DialogAnswer::Confirm;
    case Key::Cancel: return was_pending ? DialogAnswer::Pending : DialogAnswer::Cancel;
    case Key::Left: cursor_ -= cursor_ > 0 ? 1u : 0u; break;
    case Key::Right: cursor_ += !was_pending && cursor_ < text_.size() ? 1u : 0u; break; // or confirms
    case Key::Up: move_line(true); break;
    case Key::Down: move_line(false); break;
    case Key::Erase: erase(); break;
    case Key::Help: help_ = true; break;
    case Key::Shift: shift_ = !shift_; break;
    case Key::Caps: capitals_ = !capitals_; break;
    case Key::Break:
        if (static_cast<size_t>(std::count(text_.begin(), text_.end(), u'\n')) + 1 < lines_) insert(u"\n");
        break;
    default: break;
    }
    return DialogAnswer::Pending;
}

DialogAnswer OnScreenKeyboard::update(uint32_t held, bool cross_confirms) {
    // Moving and deleting repeat while the button is held.
    constexpr uint32_t kRepeats = PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT | PSP_CTRL_SQUARE |
                                  PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER;
    constexpr uint32_t kFirstRepeat = 20, kNextRepeat = 5; // pictures
    uint32_t pressed = held & ~held_;
    same_for_ = held == held_ ? same_for_ + 1 : 0;
    if (same_for_ >= kFirstRepeat && (same_for_ - kFirstRepeat) % kNextRepeat == 0) pressed |= held & kRepeats;
    held_ = held;
    ++pictures_;
    if (help_) {
        if (pressed != 0) help_ = false;
        return DialogAnswer::Pending;
    }
    move_selection(pressed);
    if (pressed & PSP_CTRL_SELECT) {
        Mode next = mode_;
        do next = static_cast<Mode>((static_cast<int>(next) + 1) % 4);
        while (!offers(next) && next != mode_);
        if (next != mode_) set_mode(next);
    }
    const std::array<std::pair<uint32_t, Key>, 6> buttons = {{
        {PSP_CTRL_TRIANGLE, Key::Space},
        {PSP_CTRL_START, Key::Enter},
        {cross_confirms ? PSP_CTRL_CIRCLE : PSP_CTRL_CROSS, Key::Cancel},
        {PSP_CTRL_LTRIGGER, Key::Left},
        {PSP_CTRL_RTRIGGER, Key::Right},
        {PSP_CTRL_SQUARE, Key::Erase},
    }};
    for (const auto& [button, key] : buttons) {
        if (!(pressed & button)) continue;
        KeyPlace place;
        place.key = key;
        if (const DialogAnswer answer = press(place); answer != DialogAnswer::Pending) return answer;
    }
    if (!(pressed & (cross_confirms ? PSP_CTRL_CROSS : PSP_CTRL_CIRCLE))) return DialogAnswer::Pending;
    return press(keyboard_keys(mode_ == Mode::FullSize)[selected_]);
}

KeyboardPicture OnScreenKeyboard::picture(std::u16string description, bool cross_confirms) const {
    KeyboardPicture result;
    result.description = std::move(description);
    result.text = text_;
    result.cursor = cursor_;
    result.pending = pending_;
    result.cross_confirms = cross_confirms;
    result.can_break = lines_ > 1 && mode_ != Mode::Web;
    result.shift = shift_;
    result.caps = capitals_;
    result.help = help_;
    result.selected = selected_;
    result.full_size = mode_ == Mode::FullSize;
    result.cursor_visible = pictures_ / 30 % 2 == 0;
    result.mode = mode_ == Mode::Web ? u"URL" : mode_ == Mode::Numbers ? u"" : capitals_ != shift_ ? u"A" : u"a";
    const auto& keys = keyboard_keys(result.full_size);
    for (const auto& key : keys) result.labels.push_back(label_of(key));
    if (!result.full_size) result.choices = choices_of(keys[selected_]);
    return result;
}

} // namespace anypsp::prx
