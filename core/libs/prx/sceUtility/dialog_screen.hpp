#pragma once

#include "media/resource_file.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace anypsp::prx {

enum class Key { Space, Enter, Cancel, Left, Up, Down, Right, Erase, Help, Case, Break, Shift, Caps, Blank, Characters };

/// A key of the on-screen keyboard and where it is on the PSP's screen.
struct KeyPlace {
    Key key = Key::Blank;
    size_t number = 0; ///< among those with characters
    uint32_t row = 0, x = 0, y = 0, width = 0, height = 0;
};
/// The keys row by row: as on a telephone, or in full size.
const std::vector<KeyPlace>& keyboard_keys(bool full_size);

/// What the on-screen keyboard shows, see OnScreenKeyboard.
struct KeyboardPicture {
    uint32_t language = 1; ///< of the words, numbered as in the system settings
    std::u16string description; ///< from the program
    std::u16string text;
    size_t cursor = 0;
    size_t pending = 0;   ///< characters before the cursor that can still change
    size_t selected = 0;  ///< in keyboard_keys()
    bool full_size = false;
    std::vector<std::u16string> labels;  ///< of each key that has no fixed one
    std::vector<std::u16string> choices; ///< what the selected key can enter
    std::u16string mode;                 ///< in the box next to SELECT
    bool cursor_visible = true;
    bool cross_confirms = true;
    bool can_break = false; ///< more than one line
    bool shift = false, caps = false; ///< which of the two keys are on
    bool help = false;      ///< shows what the buttons do instead
};

/// A save as the dialog for saved data shows it.
struct SaveEntry {
    bool exists = false, broken = false;
    std::u16string title, save_title, detail; ///< of the game, of the save, and what the game writes about it
    std::u16string time, size;
    std::shared_ptr<const media::ResourceFile::Picture> icon;
};
struct SaveScreen {
    enum class Action { Load, Save, Delete };
    enum class Part { List, Question, Working, Message };
    Action action = Action::Load;
    Part part = Part::List;
    std::vector<SaveEntry> entries;
    size_t chosen = 0; ///< outside of the list
    size_t words = 0;  ///< number of the message in `savedata_utility.rco`
};

/// A question that a system dialog shows on top of the program's picture.
struct DialogScreen {
    std::string title;
    std::string text; // wrapped to the box
    std::vector<std::string> choices;
    size_t selected = 0;
    std::string hint; // what the buttons do
    std::shared_ptr<const SaveScreen> save = nullptr; ///< for the PSP's own look
    uint32_t language = 1;
    bool cross_confirms = true;
};

enum class DialogAnswer { Pending, Confirm, Cancel };

/// Shows `screen` until the next call or hide_dialog().
void show_dialog(const DialogScreen& screen);
void show_keyboard(const KeyboardPicture& picture);
void hide_dialog();
bool dialog_shown();

/// Draws the current dialog, if there is one, over a finished picture of R8G8B8A8 pixels.
void draw_dialog(uint32_t* pixels, uint32_t width, uint32_t height);

/// For keyboard_screen.cpp: the keyboard itself, and the small letters that need no font of the computer.
void draw_keyboard(uint32_t* pixels, uint32_t width, uint32_t height, const KeyboardPicture& picture);
/// The same with Sony's own pictures and font, from the user's copy of the PSP's files. False when they are missing.
bool draw_original_keyboard(uint32_t* pixels, uint32_t width, uint32_t height, const KeyboardPicture& picture);
/// Looks for those files in flash0. Call when a keyboard opens.
void load_original_keyboard();
void draw_small_text(uint32_t* pixels, uint32_t width, uint32_t height, uint32_t x, uint32_t y, const std::string& text,
                     uint32_t color);

/// A message or the saved data with the user's copy of the PSP's files. False when they are missing.
bool draw_original_dialog(uint32_t* pixels, uint32_t width, uint32_t height, const DialogScreen& dialog);
/// Looks for those files in flash0. Call when a dialog opens.
void load_original_dialogs();
/// Text of a program, which is UTF-8. What is none becomes U+FFFD.
std::u16string utf16_of(std::string_view text);

/// Moves the selection with the buttons that were just pressed and tells what the user decided.
DialogAnswer answer_dialog(DialogScreen& screen, uint32_t pressed, bool cross_confirms);

} // namespace anypsp::prx
