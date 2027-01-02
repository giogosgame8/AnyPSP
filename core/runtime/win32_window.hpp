#pragma once

#include "runtime/host_settings.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace anypsp {

/// Shows the picture in a window and reads the keyboard and a gamepad. Windows only; on other
/// systems the window never opens.
class NativeWindow {
public:
    NativeWindow(uint32_t width = 480, uint32_t height = 272, const std::string& title = "AnyPSP",
                 const HostSettings& settings = HostSettings::defaults());
    ~NativeWindow();

    NativeWindow(const NativeWindow&) = delete;
    NativeWindow& operator=(const NativeWindow&) = delete;

    bool is_open() const;
    /// Handles what happened to the window. While the program is paused this does not return, and the
    /// guest's clock stands still. False when the window was closed.
    bool pump_events();
    /// Whether the user has asked for a picture of the game since the last call.
    bool take_screenshot_request();
    /// Whether the user wants to put another disc into the drive.
    bool take_disc_request();
    /// Lets the user choose a disc image (UTF-8), or nothing. The guest's clock stands still meanwhile.
    std::string ask_for_disc();
    /// Shows a short message for a moment.
    void show_note(const std::string& text);
    /// Characters typed since the last call.
    std::string take_text();
    void present_rgba(const uint32_t* rgba_pixels, uint32_t width, uint32_t height);
    /// What the user chose.
    const HostSettings& settings() const { return settings_; }
    /// The system's handle of the window with its size, and where in it a picture of this size goes.
    struct Place {
        void* window = nullptr;
        int32_t window_width = 0, window_height = 0;
        int32_t x = 0, y = 0, width = 0, height = 0;
    };
    Place place_of(uint32_t width, uint32_t height) const;
    /// The graphics card shows the pictures from now on, until the next present_rgba().
    void shown_by_card();
    /// How many times the PSP's pixels a picture should have in each direction.
    uint32_t picture_scale() const;
    /// The controls as of the last pump_events().
    const HostInput& input() const { return input_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    HostInput input_;
    HostSettings settings_;
};

} // namespace anypsp
