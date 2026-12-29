#pragma once

#include <cstdint>
#include <string>

namespace anypsp {
class NativeWindow;
struct CpuContext;
} // namespace anypsp

namespace anypsp::prx {

/// Processes vblanks that are due, including their interrupt handlers.
void service_vblanks(CpuContext* ctx);
/// Microseconds until the next vblank.
uint64_t us_until_vblank();
/// Time of the first end of a vblank after `time_us`, both as in host_now_us().
uint64_t vblank_end_after(uint64_t time_us);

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
int32_t get_display_brightness();
void set_display_brightness(int32_t percent);
/// Optionally attach a live NativeWindow for automatic presentation & input polling on vblank.
void set_display_window(NativeWindow* window);
bool has_display_window();
/// Whether the user has closed the window, also after it is gone.
bool display_window_closed();
/// How many vblanks this program has been shown for, also while it stood still.
uint32_t display_vblanks();
/// What was typed in the window since the last call, with \r, \b and escape as characters.
std::string take_window_text();
/// Buttons that are held, without the keys that also type text.
uint32_t buttons_beside_text();
/// Optionally dump the guest VRAM framebuffer as a P6 PPM image after N vblanks (0 = off).
void set_display_dump_config(const char* ppm_path, uint32_t after_vblanks, uint32_t max_vblanks = 0);
/// Fallback tick for homebrew that polls sceCtrlReadBufferPositive without calling sceDisplayWaitVblankStart.
void on_ctrl_poll_tick(CpuContext* ctx);

} // namespace anypsp::prx
