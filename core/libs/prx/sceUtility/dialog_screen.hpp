#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace anypsp::prx {

/// A question that a system dialog shows on top of the program's picture.
struct DialogScreen {
    std::string title;
    std::string text; // wrapped to the box
    std::vector<std::string> choices;
    size_t selected = 0;
    std::string hint; // what the buttons do
};

enum class DialogAnswer { Pending, Confirm, Cancel };

/// Shows `screen` until the next call or hide_dialog().
void show_dialog(const DialogScreen& screen);
void hide_dialog();
bool dialog_shown();

/// Draws the current dialog, if there is one, over a finished picture of R8G8B8A8 pixels.
void draw_dialog(uint32_t* pixels, uint32_t width, uint32_t height);

/// Moves the selection with the buttons that were just pressed and tells what the user decided.
DialogAnswer answer_dialog(DialogScreen& screen, uint32_t pressed, bool cross_confirms);

} // namespace anypsp::prx
