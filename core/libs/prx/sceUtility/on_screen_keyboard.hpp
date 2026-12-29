#pragma once

#include "libs/prx/sceUtility/dialog_screen.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace anypsp::prx {

/// The input modes that a program lets the user choose with SELECT (`SceUtilityOskInputType`), Latin ones only.
/// 0 stands for all.
enum OskInput : uint32_t { kOskDigits = 1, kOskSymbols = 2, kOskSmall = 4, kOskCapitals = 8, kOskWeb = 0x80000 };

/// The PSP's on-screen keyboard. Keys, buttons and steps are those of the chapter "Using the on-screen keyboard"
/// in Sony's instruction manuals: keys with several characters, as on a telephone. A character that was just
/// typed can still be changed by pressing its key again, until it is confirmed. System software 5.00 added the
/// full-size layout.
///
/// Not known, and therefore left out: the symbols that the PSP offers beyond those printed on the keys, the
/// accented letters of each key, most of the shortcuts for web addresses, and the two keys at the right end of
/// the full-size layout. Japanese, Korean and Russian letters are missing too.
class OnScreenKeyboard {
public:
    enum class Mode { Letters, Numbers, Web, FullSize };

    /// `held`: the buttons that already are, which do nothing until they are released.
    void open(std::u16string text, size_t room, size_t lines, uint32_t held, uint32_t input_types = 0);
    /// Call once for every picture with the buttons that are held. Tells when the user has finished.
    DialogAnswer update(uint32_t held, bool cross_confirms);
    /// A character from the computer's keyboard.
    void type(char16_t c);
    void erase();

    const std::u16string& text() const { return text_; }
    Mode mode() const { return mode_; }
    KeyboardPicture picture(std::u16string description, bool cross_confirms) const;

private:
    using Choices = std::vector<std::u16string>;
    bool allowed(char16_t c) const;
    bool offers(Mode mode) const;
    void set_mode(Mode mode);
    Choices choices_of(const KeyPlace& key) const;
    std::u16string label_of(const KeyPlace& key) const;
    void move_selection(uint32_t pressed);
    void press_characters(const KeyPlace& key);
    void insert(std::u16string_view added);
    void drop_pending();
    void move_line(bool up);
    DialogAnswer press(const KeyPlace& key);

    std::u16string text_;
    size_t cursor_ = 0, room_ = 0, lines_ = 1;
    uint32_t types_ = 0;
    size_t selected_ = 0; // in keyboard_keys()
    Mode mode_ = Mode::Letters;
    bool capitals_ = false, shift_ = false;
    size_t pending_ = 0; // characters before the cursor that can still change
    size_t turn_ = 0;    // which of its key's choices they are
    size_t pending_key_ = 0;
    bool help_ = false;
    uint32_t held_ = 0, same_for_ = 0, pictures_ = 0;
};

} // namespace anypsp::prx
