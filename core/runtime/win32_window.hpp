#pragma once

#include <cstdint>
#include <string>

namespace anypsp {

/// Optional native live display window (Win32 on Windows, headless no-op on Linux).
class NativeWindow {
public:
    NativeWindow(uint32_t width = 480, uint32_t height = 272,
                 const std::string& title = "AnyPSP");
    ~NativeWindow();

    NativeWindow(const NativeWindow&) = delete;
    NativeWindow& operator=(const NativeWindow&) = delete;

    bool is_open() const { return open_; }
    bool pump_events();
    /// Characters typed since the last call.
    std::string take_text();
    void present_rgba(const uint32_t* rgba_pixels, uint32_t width, uint32_t height);
    uint32_t psp_buttons() const { return buttons_; }

private:
    uint32_t width_ = 480;
    uint32_t height_ = 272;
    uint32_t buttons_ = 0;
    bool open_ = false;
    void* hwnd_ = nullptr;
};

} // namespace anypsp
