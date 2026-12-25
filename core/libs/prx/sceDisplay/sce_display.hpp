#pragma once

#include <cstdint>

namespace anypsp {
class NativeWindow;
} // namespace anypsp

namespace anypsp::prx {

struct DisplayState {
    int32_t mode = 0;
    int32_t width = 480;
    int32_t height = 272;
    uint32_t fb_addr = 0x04000000u;
    int32_t buffer_width = 512;
    int32_t pixel_format = 3; // GU_PSM_8888
    int32_t sync = 0;
    uint32_t vblank_count = 0;
};

const DisplayState& get_display_state();
/// Optionally attach a live NativeWindow for automatic presentation & input polling on vblank.
void set_display_window(NativeWindow* window);

} // namespace anypsp::prx
