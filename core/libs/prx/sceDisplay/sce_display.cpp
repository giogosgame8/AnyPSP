#include "libs/prx/sceAudio/sce_audio.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceKernel/load_exec.hpp"
#include "gpu/shape_drawer.hpp"
#include "gpu/texture_files.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/sceGe/sce_ge.hpp"
#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceMedia/impose_settings.hpp"
#include "libs/prx/sceUmd/sce_umd.hpp"
#include "runtime/cheats.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_settings.hpp"
#include "runtime/host_sleep.hpp"
#include "libs/prx/sceUtility/dialog_screen.hpp"
#include "runtime/win32_window.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

DisplayState g_display;
bool g_display_enabled = true;
int32_t g_hold_mode = 0;
uint64_t g_hcount_base = 0; // total_lines() at which the accumulated count was zero

// The display counts in thirds of a microsecond, so a frame of 1001/60000 s is exact. As
// measured by pspautotests display/vblankphase: the vblank interrupt comes when the line
// counter wraps to 0, and the vblank lasts 14 of the 286 lines.
constexpr uint64_t kFrame = 50050;
constexpr uint32_t kLines = 286;
constexpr uint32_t kBlankLines = 14;
constexpr uint32_t kVsyncLine = 12; // about 700 us after the interrupt
uint64_t display_clock() { return host_now_us() * 3u; }
uint64_t g_frame_start = display_clock(); // of the last vblank that was processed
uint64_t g_frame_lines = 0;               // lines before g_frame_start

/// Lines since the program started. Goes on while the vblank interrupt is held off.
uint64_t total_lines() { return g_frame_lines + (display_clock() - g_frame_start) * kLines / kFrame; }
uint32_t current_line() { return static_cast<uint32_t>(total_lines() % kLines); }
bool in_vblank() { return current_line() < kBlankLines; }

uint32_t g_latched_addr = 0x04000000u; // shown from the next vblank on
bool g_foreground = true;              // a frame buffer was set at the last vblank

// Codes from PSPSDK's public pspkerror.h (SCE_ERROR_*).
constexpr uint32_t ERR_PRIV_REQUIRED = 0x80000023u;
constexpr uint32_t ERR_INVALID_POINTER = 0x80000103u;
constexpr uint32_t ERR_INVALID_SIZE = 0x80000104u;
constexpr uint32_t ERR_INVALID_MODE = 0x80000107u;
constexpr uint32_t ERR_INVALID_FORMAT = 0x80000108u;
constexpr uint32_t ERR_INVALID_VALUE = 0x800001feu;

/// Writes results through optional pointers, or nothing at all if one is a kernel address.
void write_results(CpuContext* ctx, std::initializer_list<std::pair<uint32_t, uint32_t>> results) {
    for (const auto& [address, value] : results) {
        if (address & 0x80000000u) {
            ctx->r[2] = ERR_PRIV_REQUIRED;
            return;
        }
    }
    for (const auto& [address, value] : results) {
        if (ctx->mem && address != 0) ctx->mem->write_u32(address, value);
    }
    ctx->r[2] = 0;
}

bool g_pseudo_vsync = false;
void sceDisplaySetPseudoVsync(CpuContext* ctx) {
    g_pseudo_vsync = ctx->r[4] != 0;
    ctx->r[2] = 0;
}
void sceDisplayIsPseudoField(CpuContext* ctx) {
    ctx->r[2] = g_pseudo_vsync && (g_display.vblank_count & 1u);
}
void sceDisplayGetForegroundLevel(CpuContext* ctx) {
    ctx->r[2] = g_display_enabled && !g_hold_mode;
}
void sceDisplayGetVblankRest(CpuContext* ctx) {
    // Lines left in the vblank.
    const uint32_t line = current_line();
    ctx->r[2] = line < kBlankLines ? kBlankLines - line : 0xffffffffu;
}

void sceDisplayEnable(CpuContext* ctx) {
    g_display_enabled = true;
    ctx->r[2] = 0;
}
void sceDisplayDisable(CpuContext* ctx) {
    g_display_enabled = false;
    ctx->r[2] = 0;
}

NativeWindow* g_window = nullptr;
std::vector<uint32_t> g_present_buf;
uint32_t g_present_width = 0, g_present_height = 0;
std::string g_dump_ppm_path;
uint32_t g_dump_after_vblanks = 0;
uint32_t g_max_vblanks = 0;
bool g_dumped_frame = false;

uint32_t decode_fb_pixel(GuestMemory& mem, uint32_t byte_addr, int32_t fmt) {
    switch (fmt) {
    case 0: { // GU_PSM_5650
        const uint16_t p = mem.read_u16(byte_addr);
        const uint32_t r = ((p & 0x1Fu) * 255u) / 31u;
        const uint32_t g = (((p >> 5) & 0x3Fu) * 255u) / 63u;
        const uint32_t b = (((p >> 11) & 0x1Fu) * 255u) / 31u;
        return 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    case 1: { // GU_PSM_5551
        const uint16_t p = mem.read_u16(byte_addr);
        const uint32_t r = ((p & 0x1Fu) * 255u) / 31u;
        const uint32_t g = (((p >> 5) & 0x1Fu) * 255u) / 31u;
        const uint32_t b = (((p >> 10) & 0x1Fu) * 255u) / 31u;
        return 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    case 2: { // GU_PSM_4444
        const uint16_t p = mem.read_u16(byte_addr);
        const uint32_t r = (p & 0xFu) * 17u;
        const uint32_t g = ((p >> 4) & 0xFu) * 17u;
        const uint32_t b = ((p >> 8) & 0xFu) * 17u;
        return 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    default: // GU_PSM_8888
        return mem.read_u32(byte_addr) | 0xFF000000u;
    }
}

/// The displayed picture in video memory. False when it is somewhere else.
bool find_picture(gpu::ShapeDrawer::Picture& picture) {
    picture.start = GuestMemory::mask_addr(g_display.fb_addr) - VRAM_BASE;
    picture.format = static_cast<uint32_t>(g_display.pixel_format);
    picture.stride = static_cast<uint32_t>(std::max(g_display.buffer_width, g_display.width)) * (picture.format == 3u ? 4u : 2u);
    picture.width = static_cast<uint32_t>(std::max(1, g_display.width));
    picture.height = static_cast<uint32_t>(std::max(1, g_display.height));
    return picture.start < VRAM_SIZE && picture.format <= 3u;
}

/// The values of smooth_edges (0 or 1), crispness, clear_textures, shaded_corners, shadows and glow for saved pictures, like
/// "1,40,16,60,60,50".
gpu::ShapeDrawer::Look look_of_saved_frames() {
    unsigned edges = 0, crispness = 0, textures = 1, corners = 0, shadows = 0, glow = 0;
    if (const char* const request = std::getenv("ANYPSP_LOOK")) {
        std::sscanf(request, "%u,%u,%u,%u,%u,%u", &edges, &crispness, &textures, &corners, &shadows, &glow);
    }
    return {edges != 0u, crispness, textures, corners, 0, 0, shadows, glow};
}

/// The graphics card, set to draw as ANYPSP_SHARPNESS and ANYPSP_LOOK say. nullptr without them.
gpu::ShapeDrawer* prepare_sharp_frame(uint32_t& scale, const uint8_t*& vram) {
    static const char* const request = std::getenv("ANYPSP_SHARPNESS");
    if (!request) return nullptr;
    scale = static_cast<uint32_t>(std::atoi(request));
    gpu::ShapeDrawer* drawer = finished_drawer(scale, true, vram);
    if (drawer) drawer->set_look(look_of_saved_frames());
    return drawer;
}

/// Reads the picture with more pixels than a PSP shows, for save_requested_frame().
bool read_sharp_frame() {
    gpu::ShapeDrawer::Picture picture;
    if (!find_picture(picture) || dialog_shown()) return false;
    uint32_t scale = 1;
    const uint8_t* vram = nullptr;
    gpu::ShapeDrawer* drawer = prepare_sharp_frame(scale, vram);
    if (!drawer || !drawer->read_picture(picture, vram, g_present_buf)) return false;
    g_present_width = picture.width * scale;
    g_present_height = picture.height * scale;
    return true;
}

/// Reads the picture that the display shows into g_present_buf.
void read_frame(CpuContext* ctx) {
    const uint32_t w = static_cast<uint32_t>(std::max(1, g_display.width));
    const uint32_t h = static_cast<uint32_t>(std::max(1, g_display.height));
    const uint32_t stride = static_cast<uint32_t>(std::max(g_display.buffer_width, g_display.width));
    const uint32_t bpp = (g_display.pixel_format == 3) ? 4u : 2u;
    g_present_width = w;
    g_present_height = h;
    g_present_buf.resize(static_cast<size_t>(w) * h);
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t row_addr = g_display.fb_addr + y * stride * bpp;
        for (uint32_t x = 0; x < w; ++x) {
            g_present_buf[static_cast<size_t>(y) * w + x] =
                decode_fb_pixel(*ctx->mem, row_addr + x * bpp, g_display.pixel_format);
        }
    }
    draw_dialog(g_present_buf.data(), w, h);
}

bool g_window_closed = false;
uint32_t g_pictures_beside = 0; // shown while the program and its vblanks stood still

/// Vblanks since the user started the first program.
unsigned long vblanks_of_all() {
    const auto& request = start_request();
    return (request ? request->vblanks : 0u) + g_display.vblank_count + g_pictures_beside;
}

/// Splits `<vblank>:<text>,<vblank>:<text>...` and sorts it.
std::map<unsigned long, std::string> requests(const char* text) {
    std::map<unsigned long, std::string> out;
    std::istringstream in(text ? text : "");
    for (std::string part; std::getline(in, part, ',');) {
        char* rest = nullptr;
        const unsigned long vblank = std::strtoul(part.c_str(), &rest, 10);
        if (*rest == ':') out[vblank] = rest + 1;
    }
    return out;
}

/// For debugging: ANYPSP_PRESS=<vblank>:<button>,... presses buttons for a tenth of a second.
void press_requested_buttons() {
    static const auto wanted = requests(std::getenv("ANYPSP_PRESS"));
    constexpr unsigned long kFrames = 6;
    if (wanted.empty()) return;
    const unsigned long now = vblanks_of_all();
    uint32_t buttons = 0;
    for (const auto& [vblank, name] : wanted) {
        if (now >= vblank && now < vblank + kFrames) buttons |= button_named(name);
    }
    set_ctrl_state(buttons);
}

/// For debugging: ANYPSP_SAVE_FRAME=<vblank>:<file>,... writes the picture shown at that vblank as a
/// BMP file, and ends the program after the last one.
void save_requested_frame(CpuContext* ctx) {
    static auto wanted = [] {
        auto all = requests(std::getenv("ANYPSP_SAVE_FRAME"));
        // The programs before this one saved theirs. What this one has missed on a busy computer is saved late.
        if (const auto& request = start_request()) all.erase(all.begin(), all.upper_bound(request->vblanks));
        return all;
    }();
    const unsigned long now = vblanks_of_all();
    if (wanted.empty() || !ctx || !ctx->mem) return;
    const auto [vblank, path] = *wanted.begin();
    if (now < vblank) {
        if (now + 10u >= vblank) {
            uint32_t scale = 1;
            const uint8_t* vram = nullptr;
            prepare_sharp_frame(scale, vram);
        }
        return;
    }
    // The program's time stands still meanwhile, or pictures that are wanted soon after would all show the same moment.
    struct Pause {
        Pause() { host_clock_stop(); }
        ~Pause() { host_clock_resume(); }
    } pause;
    try {
        if (dialog_shown() || !read_sharp_frame()) read_frame(ctx);
    } catch (const MemoryAccessError&) {
        return;
    }
    const uint32_t w = g_present_width, height = g_present_height;
    const auto size = static_cast<uint32_t>(g_present_buf.size() * 4u);
    // File header from its third byte on, then BITMAPINFOHEADER for 32 bits per pixel.
    const uint32_t header[13] = {54u + size, 0, 54, 40, w, height, 1u | (32u << 16), 0, size, 0, 0, 0, 0};
    if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
        std::fwrite("BM", 1, 2, file);
        std::fwrite(header, 4, 13, file);
        std::vector<uint32_t> row(w);
        for (uint32_t y = height; y-- > 0;) {
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t p = g_present_buf[static_cast<size_t>(y) * w + x];
                row[x] = (p & 0xFF00FF00u) | ((p & 0xFFu) << 16) | ((p >> 16) & 0xFFu);
            }
            std::fwrite(row.data(), 4, w, file);
        }
        std::fclose(file);
    }
    wanted.erase(wanted.begin());
    if (!wanted.empty()) return;
    std::fflush(nullptr);
    std::exit(0);
}

/// Adds what was found about the card's textures to a text file beside the pictures. Damaged ones also become pictures.
void save_texture_check(const std::filesystem::path& folder, const std::string& name, const gpu::TextureCheck& check) {
    constexpr size_t kMostPictures = 4;
    std::ofstream(folder / "textures.txt", std::ios::app) << name << ": " << gpu::texture_report(check);
    for (size_t i = 0; i < std::min(check.damaged.size(), kMostPictures); ++i) {
        const auto& [place, texels, original, found] = check.damaged[i];
        const std::string number = std::to_string(i + 1u) + ".png";
        gpu::write_png(folder / (name + " damaged " + number), {original->width, original->height, found});
        gpu::write_png(folder / (name + " original " + number), {original->width, original->height, original->rgba});
    }
}

/// Saves the picture in the window, without its black borders, when the user has asked for it. For reports about
/// wrong pictures the textures on the card are checked as well.
void save_screenshot(CpuContext* ctx, bool shown_by_card) {
    static std::future<std::string> saving; // it takes longer than a frame
    if (saving.valid() && saving.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        g_window->show_note(saving.get());
    }
    if (!g_window->take_screenshot_request() || saving.valid()) return;
    gpu::TextureImage image;
    gpu::ShapeDrawer::Picture picture;
    gpu::TextureCheck check;
    if (shown_by_card) {
        uint32_t scale = g_window->picture_scale();
        const uint8_t* vram = nullptr;
        gpu::ShapeDrawer* drawer = finished_drawer(scale, g_window->settings().smooth_colors, vram);
        if (drawer && find_picture(picture) && !dialog_shown() &&
            drawer->read_picture(picture, vram, image.rgba, &image.width)) {
            image.height = static_cast<uint32_t>(image.rgba.size() / image.width);
        }
        if (drawer) check = drawer->check_textures();
    }
    if (image.rgba.empty()) {
        read_frame(ctx);
        image = {g_present_width, g_present_height, g_present_buf};
    }
    for (uint32_t& pixel : image.rgba) pixel |= 0xFF000000u;
    char name[40];
    const std::time_t now = std::time(nullptr);
    std::strftime(name, sizeof(name), "%Y-%m-%d %H.%M.%S", std::localtime(&now));
    const auto folder = std::filesystem::path(g_window->settings().folder) / "pictures";
    saving = std::async(std::launch::async, [folder, file = std::string(name), image = std::move(image), check = std::move(check)] {
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        auto path = folder / (file + ".png");
        for (int copy = 2; std::filesystem::exists(path, error); ++copy) path = folder / (file + " " + std::to_string(copy) + ".png");
        if (!gpu::write_png(path, image)) return std::string("the picture cannot be saved");
        save_texture_check(folder, path.stem().string(), check);
        if (check.damaged.empty()) return std::string("picture saved");
        return "picture saved, damaged textures: " + std::to_string(check.damaged.size());
    });
}

/// Puts another disc into the drive when the user wants it and the program is ready for one.
void change_disc_on_request() {
    if (!g_window->take_disc_request()) return;
    if (!disc_change_permitted()) return g_window->show_note("the game does not ask for another disc now");
    const std::string image = g_window->ask_for_disc();
    if (image.empty()) return;
    std::string error;
    g_window->show_note(change_disc(image, error) ? "another disc is in the drive" : "the disc stays: " + error);
}

/// Lets the graphics card show the picture, with as many pixels as the window has room for.
bool show_with_card(CpuContext* ctx) {
    gpu::ShapeDrawer::Picture picture;
    const bool in_video_memory = find_picture(picture);
    uint32_t scale = g_window->picture_scale();
    const uint8_t* vram = nullptr;
    gpu::ShapeDrawer* drawer = finished_drawer(scale, g_window->settings().smooth_colors, vram);
    if (!drawer) return false;
    const uint32_t* pixels = nullptr;
    if (!in_video_memory || dialog_shown()) {
        read_frame(ctx);
        pixels = g_present_buf.data();
    }
    const uint32_t times = g_window->picture_scale() == scale ? scale : 1u;
    const NativeWindow::Place at = g_window->place_of(picture.width * times, picture.height * times);
    const HostSettings& wanted = g_window->settings();
    gpu::ShapeDrawer::Look look{wanted.smooth_edges, wanted.crispness, wanted.clear_textures, wanted.shaded_corners, 0, 0,
                                wanted.shadows, wanted.glow};
    if (wanted.better_enlarging) {
        look.enlarged_width = static_cast<uint32_t>(std::max(0, at.width));
        look.enlarged_height = static_cast<uint32_t>(std::max(0, at.height));
    }
    drawer->set_look(look);
    if (!drawer->show_picture({at.window, at.window_width, at.window_height, at.x, at.y, at.width, at.height}, picture, pixels,
                              vram)) {
        return false;
    }
    g_window->shown_by_card();
    return true;
}

void present_current_frame(CpuContext* ctx) {
    press_requested_buttons();
    save_requested_frame(ctx);
    if (!g_window || !g_window->is_open() || !ctx || !ctx->mem)
        return;
    if (g_display_enabled && g_foreground && !g_hold_mode) {
        try {
            const bool card = show_with_card(ctx);
            if (!card) {
                read_frame(ctx);
                g_window->present_rgba(g_present_buf.data(), g_present_width, g_present_height);
            }
            save_screenshot(ctx, card);
            change_disc_on_request();
        } catch (const MemoryAccessError&) {
            // The address may lie beyond the memory of this model.
        }
    }
    if (!g_window->pump_events()) {
        g_window_closed = true;
        // The user closed the window. Recompiled code would not notice ctx->halted.
        std::fflush(nullptr);
        std::exit(0);
    } else {
        const HostInput& input = g_window->input();
        set_ctrl_state(input.buttons, input.lx, input.ly);
    }
}

/// The HOME button asks whether to quit. The program stands still meanwhile, and does not see the buttons. For
/// "Yes" the PSP calls the program's exit callback; without one, HOME does nothing.
void answer_home_button(CpuContext* ctx) {
    static bool held = false, asking = false;
    const bool before = std::exchange(held, (get_ctrl_buttons() & PSP_CTRL_HOME) != 0);
    if (!held || before || asking || !guest_runtime_active() || dialog_shown() || !home_question_wanted() || !tm_has_exit_callback()) return;
    asking = true;
    const bool cross = impose_cross_confirms();
    DialogScreen screen{"", "Do you want to quit the game?", {"Yes", "No"}, 1,
                        cross ? "X: confirm    O: cancel" : "O: confirm    X: cancel"};
    uint32_t buttons = get_ctrl_buttons();
    const auto show_again = [&] {
        host_clock_stop(); // the window's own pause may have ended
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        ++g_pictures_beside;
        present_current_frame(ctx);
        const uint32_t now = get_ctrl_buttons();
        return now & ~std::exchange(buttons, now);
    };
    auto answer = DialogAnswer::Pending;
    while (answer == DialogAnswer::Pending) {
        show_dialog(screen);
        answer = answer_dialog(screen, show_again(), cross);
    }
    hide_dialog();
    while (buttons != 0) show_again();
    host_clock_resume();
    asking = false;
    if (answer == DialogAnswer::Confirm && screen.selected == 0) tm_notify_exit_callback();
}

void wait_vblanks(CpuContext* ctx, uint32_t count, bool callbacks);

void sceDisplaySetMode(CpuContext* ctx) {
    if (ctx->r[4] != 0) {
        ctx->r[2] = ERR_INVALID_MODE;
        return;
    }
    if (ctx->r[5] != 480 || ctx->r[6] != 272) {
        ctx->r[2] = ERR_INVALID_SIZE;
        return;
    }
    if (guest_runtime_active() && guest_wait_error() == 0) wait_vblanks(ctx, 1, false);
    ctx->r[2] = 0;
}

void sceDisplayGetMode(CpuContext* ctx) {
    write_results(ctx, {{ctx->r[4], static_cast<uint32_t>(g_display.mode)},
                        {ctx->r[5], static_cast<uint32_t>(g_display.width)},
                        {ctx->r[6], static_cast<uint32_t>(g_display.height)}});
}

void vblank_reached(CpuContext* ctx);

/// Processes the vblanks that have started, so programs that flip or poll without
/// waiting for vblank still see the counter move and still get presented.
void catch_up_vblanks(CpuContext* ctx) {
    if (!guest_runtime_active() || guest_in_interrupt() || !cpu_interrupts_enabled()) return;
    const uint64_t elapsed = display_clock() - g_frame_start;
    if (elapsed < kFrame) return;
    const uint64_t missed = elapsed / kFrame;
    g_display.vblank_count += static_cast<uint32_t>(missed - 1);
    g_frame_start += missed * kFrame;
    g_frame_lines += missed * kLines;
    // The interrupt takes this long on hardware; programs measure the time from there.
    constexpr uint64_t kHandlersAt = 29, kLength = 67, kHandlerLength = 12;
    const uint64_t start = g_frame_start / 3u;
    const bool handlers = has_sub_interrupt_handler(kVblankInterrupt);
    if (handlers) host_sleep_until_us(start + kHandlersAt);
    vblank_reached(ctx);
    host_sleep_until_us(start + kLength + (handlers ? kHandlerLength : 0u));
}

/// Main memory (with room for the largest models) and VRAM, also uncached or as a kernel address.
bool valid_frame_address(uint32_t address) {
    const uint32_t segment = address >> 29;
    if (segment != 0 && segment != 2 && segment != 4 && segment != 5) return false;
    const uint32_t physical = address & 0x1fffffffu;
    return (address & 0xfu) == 0 && ((physical >= 0x04000000u && physical < 0x04800000u) ||
                                     (physical >= 0x08000000u && physical < 0x10000000u));
}

uint32_t frame_buffer_error(uint32_t address, int32_t stride, uint32_t format, uint32_t sync) {
    if (sync > 1) return ERR_INVALID_MODE;
    if (address != 0 && !valid_frame_address(address)) return ERR_INVALID_POINTER;
    if ((stride & 63) != 0 || (stride == 0 && address != 0)) return ERR_INVALID_SIZE;
    if (format > 3) return ERR_INVALID_FORMAT;
    // Only the address can change in the middle of a frame.
    if (sync == 0 && (stride != g_display.buffer_width ||
                      static_cast<int32_t>(format) != g_display.pixel_format)) return ERR_INVALID_MODE;
    return 0;
}

void sceDisplaySetFrameBuf(CpuContext* ctx) {
    catch_up_vblanks(ctx);
    const uint32_t address = ctx->r[4], format = ctx->r[6], sync = ctx->r[7];
    const auto stride = static_cast<int32_t>(ctx->r[5]);
    static const bool kTrace = (std::getenv("ANYPSP_TRACE_GFX") != nullptr);
    if (kTrace) {
        std::fprintf(stderr, "[TRACE_GFX] sceDisplaySetFrameBuf(fb=0x%08X, bufW=%d, fmt=%u, sync=%u)\n",
                     address, stride, format, sync);
    }
    ctx->r[2] = frame_buffer_error(address, stride, format, sync);
    if (ctx->r[2] != 0) return;
    g_latched_addr = address;
    g_display.buffer_width = stride;
    g_display.pixel_format = static_cast<int32_t>(format);
    g_display.sync = static_cast<int32_t>(sync);
    // Without the guest runtime no vblank would ever apply the address.
    if (sync == 0 || !guest_runtime_active()) g_display.fb_addr = address;
}

void sceDisplayGetFrameBuf(CpuContext* ctx) {
    catch_up_vblanks(ctx);
    if (ctx->r[4] == 0) {
        ctx->r[2] = ERR_INVALID_POINTER;
        return;
    }
    write_results(ctx, {{ctx->r[4], ctx->r[7] == 1u ? g_latched_addr : g_display.fb_addr},
                        {ctx->r[5], static_cast<uint32_t>(g_display.buffer_width)},
                        {ctx->r[6], static_cast<uint32_t>(g_display.pixel_format)}});
}

void dump_frame_to_ppm(CpuContext* ctx) {
    if (g_dump_ppm_path.empty() || g_dumped_frame || !ctx || !ctx->mem) return;
    const uint32_t w = static_cast<uint32_t>(std::max(1, g_display.width));
    const uint32_t h = static_cast<uint32_t>(std::max(1, g_display.height));
    const uint32_t stride = static_cast<uint32_t>(std::max(g_display.buffer_width, g_display.width));
    const uint32_t bpp = (g_display.pixel_format == 3) ? 4u : 2u;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3u);
    uint64_t nonzero = 0;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t row_addr = g_display.fb_addr + y * stride * bpp;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t p = decode_fb_pixel(*ctx->mem, row_addr + x * bpp, g_display.pixel_format);
            const uint8_t b = static_cast<uint8_t>((p >> 16) & 0xFFu);
            const uint8_t g = static_cast<uint8_t>((p >> 8) & 0xFFu);
            const uint8_t r = static_cast<uint8_t>(p & 0xFFu);
            if ((r | g | b) != 0) ++nonzero;
            const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
            rgb[idx + 0] = r;
            rgb[idx + 1] = g;
            rgb[idx + 2] = b;
        }
    }
    if (FILE* f = std::fopen(g_dump_ppm_path.c_str(), "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", w, h);
        std::fwrite(rgb.data(), 1, rgb.size(), f);
        std::fclose(f);
        std::fprintf(stderr, "[AnyPSP] Dumped frame %ux%u (fmt=%d fb=0x%08X nonzero=%llu) -> %s\n",
                     w, h, g_display.pixel_format, g_display.fb_addr,
                     static_cast<unsigned long long>(nonzero), g_dump_ppm_path.c_str());
    }
    g_dumped_frame = true;
}

void wait_vblanks(CpuContext* ctx, uint32_t count, bool callbacks) {
    if (guest_runtime_active()) {
        catch_up_vblanks(ctx);
        guest_wait_vblanks(ctx, count, callbacks);
        return;
    }
    g_frame_start = display_clock();
    g_frame_lines += kLines;
    vblank_reached(ctx);
    ctx->r[2] = 0;
}

void sceDisplayWaitVblankStart(CpuContext* ctx) { wait_vblanks(ctx, 1, false); }
void sceDisplayWaitVblankStartCB(CpuContext* ctx) { wait_vblanks(ctx, 1, true); }

/// Unlike the "Start" calls these return at once, with 1, inside a vblank.
void wait_vblank(CpuContext* ctx, bool callbacks) {
    if (guest_runtime_active()) {
        catch_up_vblanks(ctx);
        if (in_vblank()) {
            if (guest_wait_error() == 0) guest_last_vblank() = g_display.vblank_count;
            ctx->r[2] = 1;
            return;
        }
    }
    wait_vblanks(ctx, 1, callbacks);
}
void sceDisplayWaitVblank(CpuContext* ctx) { wait_vblank(ctx, false); }
void sceDisplayWaitVblankCB(CpuContext* ctx) { wait_vblank(ctx, true); }

/// The cheats that the user has switched on, from the file beside anypsp.ini.
Cheats load_cheats() {
    std::ifstream in(std::filesystem::path(get_vfs_root()) / "cheats.ini", std::ios::binary);
    if (!in) return Cheats();
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    Cheats cheats(text);
    for (const auto& cheat : cheats.all()) {
        if (cheat.on) std::cerr << "[AnyPSP] Cheat \"" << cheat.name << "\": " << (cheat.problem.empty() ? "on" : cheat.problem) << "\n";
    }
    return cheats;
}

void run_cheats(CpuContext* ctx) {
    constexpr uint32_t kVblanksBetween = 5; // about as often as PPSSPP does it
    static const Cheats cheats = load_cheats();
    if (!cheats.any_on() || g_display.vblank_count % kVblanksBetween != 0 || !ctx->mem) return;
    cheats.run(*ctx->mem, get_ctrl_buttons(), [&](uint32_t address, uint32_t size) {
        // It may have been code. Then the recompiled functions made from it are not used any more.
        if (ctx->dispatch_table && ctx->dispatch_table->has_code(address, size)) ctx->dispatch_table->check_code(*ctx->mem, address, size);
    });
}

void vblank_reached(CpuContext* ctx) {
    ++g_display.vblank_count;
    if (guest_runtime_active()) run_cheats(ctx);
    g_display.fb_addr = g_latched_addr;
    g_foreground = g_latched_addr != 0;
    present_current_frame(ctx);
    answer_home_button(ctx);
    if (guest_runtime_active()) service_disc_change(ctx, host_now_us());
    if (!g_dump_ppm_path.empty() && !g_dumped_frame && g_display.vblank_count >= g_dump_after_vblanks) {
        dump_frame_to_ppm(ctx);
    }
    if (g_max_vblanks > 0 && g_display.vblank_count >= g_max_vblanks) {
        ctx->halted = true;
        std::fflush(nullptr);
        std::exit(0);
    }
    if (guest_runtime_active()) raise_sub_interrupts(ctx, kVblankInterrupt);
}

void sceDisplayGetCurrentHcount(CpuContext* ctx) {
    ctx->r[2] = current_line();
}

void sceDisplayGetVcount(CpuContext* ctx) {
    catch_up_vblanks(ctx);
    ctx->r[2] = g_display.vblank_count;
}
void sceDisplayIsVblank(CpuContext* ctx) {
    ctx->r[2] = in_vblank() ? 1u : 0u;
}
void sceDisplayGetAccumulatedHcount(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(total_lines() - g_hcount_base) & 0x7fffffffu;
}
void sceDisplayGetFramePerSec(CpuContext* ctx) { ctx->f[0] = 60000.0f / 1001.0f; ctx->r[2] = 0; }
void sceDisplayIsForeground(CpuContext* ctx) {
    catch_up_vblanks(ctx);
    ctx->r[2] = g_display_enabled && g_foreground ? 1u : 0u;
}

int32_t g_brightness_level = 100;
int32_t g_resume_mode = 0;

void sceDisplayAdjustAccumulatedHcount(CpuContext* ctx) {
    // Despite its name this sets the count.
    if (static_cast<int32_t>(ctx->r[4]) < 0) {
        ctx->r[2] = ERR_INVALID_VALUE;
        return;
    }
    g_hcount_base = total_lines() - ctx->r[4];
    ctx->r[2] = 0;
}
void sceDisplayGetBrightness(CpuContext* ctx) {
    write_results(ctx, {{ctx->r[4], static_cast<uint32_t>(g_brightness_level)}, {ctx->r[5], 0u}});
}
void sceDisplaySetBrightness(CpuContext* ctx) {
    set_display_brightness(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}
void sceDisplayGetResumeMode(CpuContext* ctx) {
    write_results(ctx, {{ctx->r[4], static_cast<uint32_t>(g_resume_mode)}});
}
void sceDisplaySetResumeMode(CpuContext* ctx) {
    g_resume_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceDisplaySetHoldMode(CpuContext* ctx) {
    g_hold_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceDisplayIsVsync(CpuContext* ctx) {
    const uint32_t line = current_line();
    ctx->r[2] = line >= kVsyncLine && line < kBlankLines ? 1u : 0u;
}
void wait_vblanks_multi(CpuContext* ctx, bool callbacks) {
    const auto count = static_cast<int32_t>(ctx->r[4]);
    if (count <= 0) {
        ctx->r[2] = ERR_INVALID_VALUE;
        return;
    }
    if (guest_runtime_active()) {
        catch_up_vblanks(ctx);
        // Counts from the thread's last vblank wait, so a slow frame does not add a vblank.
        const int64_t passed = g_display.vblank_count - guest_last_vblank();
        wait_vblanks(ctx, static_cast<uint32_t>(std::max<int64_t>(count - passed, 1)), callbacks);
        return;
    }
    g_display.vblank_count += static_cast<uint32_t>(count);
    g_frame_start = display_clock();
    g_frame_lines += static_cast<uint64_t>(count) * kLines;
    ctx->r[2] = 0;
}
void sceDisplayWaitVblankStartMulti(CpuContext* ctx) { wait_vblanks_multi(ctx, false); }
void sceDisplayWaitVblankStartMultiCB(CpuContext* ctx) { wait_vblanks_multi(ctx, true); }

} // namespace

void service_vblanks(CpuContext* ctx) { catch_up_vblanks(ctx); }
uint64_t us_until_vblank() {
    const uint64_t now = display_clock();
    const uint64_t next = g_frame_start + kFrame;
    return next > now ? (next - now + 2u) / 3u : 0u;
}
uint64_t vblank_end_after(uint64_t time_us) {
    const uint64_t end = g_frame_start % kFrame + (kFrame * kBlankLines + kLines - 1) / kLines;
    const uint64_t time = time_us * 3u;
    const uint64_t frames = time < end ? 0u : (time - end) / kFrame + 1u;
    const uint64_t result = (end + frames * kFrame + 2u) / 3u;
    return result > time_us ? result : result + kFrame / 3u;
}
const DisplayState& get_display_state() { return g_display; }
int32_t get_display_brightness() { return g_brightness_level; }
void set_display_brightness(int32_t percent) { g_brightness_level = std::clamp(percent, 0, 100); }
void set_display_window(NativeWindow* window) {
    g_window = window;
    set_audio_output_enabled(window != nullptr); // whoever watches also wants to hear it
    const std::filesystem::path folder = window ? window->settings().folder : std::string{};
    draw_with_graphics_card(window && window->settings().use_graphics_card, folder.empty() ? folder : folder / "shaders.bin");
    if (!folder.empty()) use_texture_files(folder / "textures", window->settings().save_textures);
}
uint32_t display_vblanks() { return g_display.vblank_count + g_pictures_beside; }
bool display_window_closed() { return g_window_closed; }
bool has_display_window() { return g_window && g_window->is_open(); }
uint32_t buttons_beside_text() { return g_window ? g_window->input().buttons_beside_text : get_ctrl_buttons(); }
std::string take_window_text() { return g_window ? g_window->take_text() : std::string(); }
void set_display_dump_config(const char* ppm_path, uint32_t after_vblanks, uint32_t max_vblanks) {
    g_dump_ppm_path = ppm_path ? ppm_path : "";
    g_dump_after_vblanks = after_vblanks;
    g_max_vblanks = max_vblanks;
    g_dumped_frame = false;
}

void on_ctrl_poll_tick(CpuContext* ctx) {
    if (guest_runtime_active()) {
        catch_up_vblanks(ctx); // keeps input and the window alive without vsync waits
        return;
    }
    if (g_dump_ppm_path.empty() && g_max_vblanks == 0) return;
    if (g_display.vblank_count > 0) return; // app uses real vblanks
    static uint32_t g_ctrl_polls = 0;
    ++g_ctrl_polls;
    const uint32_t target = (g_max_vblanks > 0) ? g_max_vblanks : g_dump_after_vblanks;
    if (g_ctrl_polls >= std::max<uint32_t>(16u, target)) {
        present_current_frame(ctx);
        if (!g_dump_ppm_path.empty() && !g_dumped_frame) {
            dump_frame_to_ppm(ctx);
        }
        if (g_max_vblanks > 0) {
            ctx->halted = true;
            std::fflush(nullptr);
            std::exit(0);
        }
    }
}

void register_sce_display(nid::NidRegistry& reg) {
    reg.register_handler("sceDisplay", 0x69B53541u, "sceDisplayGetVblankRest",
                         &sceDisplayGetVblankRest, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetMode", &sceDisplaySetMode, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetMode", &sceDisplayGetMode, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetFrameBuf", &sceDisplaySetFrameBuf, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetFrameBuf", &sceDisplayGetFrameBuf, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblank", &sceDisplayWaitVblank, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankCB", &sceDisplayWaitVblankCB, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStart", &sceDisplayWaitVblankStart, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStartCB", &sceDisplayWaitVblankStartCB, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetCurrentHcount", &sceDisplayGetCurrentHcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetVcount", &sceDisplayGetVcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayIsVblank", &sceDisplayIsVblank, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetAccumulatedHcount", &sceDisplayGetAccumulatedHcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetFramePerSec", &sceDisplayGetFramePerSec, true);
    reg.register_by_name("sceDisplay", "sceDisplayIsForeground", &sceDisplayIsForeground, true);
    reg.register_by_name("sceDisplay", "sceDisplayAdjustAccumulatedHcount", &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetBrightness", &sceDisplayGetBrightness, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetBrightness", &sceDisplaySetBrightness, true);
    reg.register_by_name("sceDisplay", "sceDisplayGetResumeMode", &sceDisplayGetResumeMode, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetResumeMode", &sceDisplaySetResumeMode, true);
    reg.register_by_name("sceDisplay", "sceDisplaySetHoldMode", &sceDisplaySetHoldMode, true);
    reg.register_by_name("sceDisplay", "sceDisplayIsVsync", &sceDisplayIsVsync, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStartMulti", &sceDisplayWaitVblankStartMulti, true);
    reg.register_by_name("sceDisplay", "sceDisplayWaitVblankStartMultiCB", &sceDisplayWaitVblankStartMultiCB, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceDisplay_driver", 0x2F4E7DF1u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x575B0CC5u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x9DCC52A9u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xAB7A86FFu, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xF7774813u, "sceDisplayAdjustAccumulatedHcount",
                         &sceDisplayAdjustAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x090EA0E9u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x289E3C95u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x2A1826A2u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x33B620AFu, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x492F1836u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x681EE6A7u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xD4EF6579u, "sceDisplayDisable", &sceDisplayDisable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x117C3E2Cu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x26FAB0BBu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x432D133Fu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xA20A245Eu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xA70E2B3Cu, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xB19B0DC2u, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0xC3B837E6u, "sceDisplayEnable", &sceDisplayEnable,
                         true);
    reg.register_handler("sceDisplay_driver", 0x2F06E30Bu, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x55ABAE06u, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x7A3E7402u, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xBBC7D1BEu, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0xD9E92E8Bu, "sceDisplayGetAccumulatedHcount",
                         &sceDisplayGetAccumulatedHcount, true);
    reg.register_handler("sceDisplay_driver", 0x1A1A282Fu, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x3A5621E0u, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x43BA0974u, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x8252BD8Au, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x84382BBDu, "sceDisplayGetBrightness",
                         &sceDisplayGetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x1C6135B2u, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0x1C93147Au, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0x7448FC95u, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0xA87F508Du, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0xD428C253u, "sceDisplayGetCurrentHcount",
                         &sceDisplayGetCurrentHcount, true);
    reg.register_handler("sceDisplay_driver", 0x08A10838u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x64EE9BF2u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x77C32A60u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xA9ABB1F3u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xD8D2FD35u, "sceDisplayGetFrameBuf",
                         &sceDisplayGetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x0D3248C1u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0x6ED9CDA2u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0x834E1E75u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0xD41F8847u, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0xF698156Cu, "sceDisplayGetFramePerSec",
                         &sceDisplayGetFramePerSec, true);
    reg.register_handler("sceDisplay_driver", 0x29A9BA8Eu, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xC7449A61u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xE1B2D7D3u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xFA4AE329u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xFAFF79B3u, "sceDisplayGetResumeMode",
                         &sceDisplayGetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x21F912F4u, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x34E00E94u, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x543B7FBCu, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x82DE8125u, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0xFE630CDBu, "sceDisplayGetVcount",
                         &sceDisplayGetVcount, true);
    reg.register_handler("sceDisplay_driver", 0x181BD8B4u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0x2D859B86u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0x4E57C019u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0xB550528Bu, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0xBE113A99u, "sceDisplayIsForeground",
                         &sceDisplayIsForeground, true);
    reg.register_handler("sceDisplay_driver", 0x1FE44ED4u, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0x59456A3Eu, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0xA71B480Au, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0xBB8FD5C9u, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0xC60BC112u, "sceDisplayIsVblank",
                         &sceDisplayIsVblank, true);
    reg.register_handler("sceDisplay_driver", 0x25E5D20Cu, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x4E6526A4u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x53B15CE0u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x800E01C6u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0xA1431AE2u, "sceDisplayIsVsync", &sceDisplayIsVsync,
                         true);
    reg.register_handler("sceDisplay_driver", 0x3EBB7138u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x5E55F138u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x60112E07u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x89FD2128u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0xD8C3A433u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0xFF5A5D52u, "sceDisplaySetBrightness",
                         &sceDisplaySetBrightness, true);
    reg.register_handler("sceDisplay_driver", 0x041D4C9Eu, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x37533141u, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xA231DB56u, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xBA0BDA3Du, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0xCC3F5ECBu, "sceDisplaySetFrameBuf",
                         &sceDisplaySetFrameBuf, true);
    reg.register_handler("sceDisplay_driver", 0x3E6CDD52u, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x73CA5F45u, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x92C26DAFu, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x9998581Au, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0xC7161CF7u, "sceDisplaySetHoldMode",
                         &sceDisplaySetHoldMode, true);
    reg.register_handler("sceDisplay_driver", 0x234D3818u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x3DABE438u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x84793E73u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xAAC50D73u, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0xDAB3B3ADu, "sceDisplaySetResumeMode",
                         &sceDisplaySetResumeMode, true);
    reg.register_handler("sceDisplay_driver", 0x072413AEu, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x4E279920u, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xB6C8FD75u, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xECFADEABu, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xFBDA7A1Eu, "sceDisplayWaitVblank",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x01BC0BC1u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0x0DC95FF8u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0x770DF790u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0xA10EABE8u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0xFE14E0D7u, "sceDisplayWaitVblankCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0x2B4FF881u, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x2C21C28Eu, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x61CEBA97u, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x63CA4B93u, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0xC30D327Du, "sceDisplayWaitVblankStart",
                         &sceDisplayWaitVblankStart, true);
    reg.register_handler("sceDisplay_driver", 0x0F82D90Au, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0x19D6669Au, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0x3E4B1B28u, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0xAEF4D2C8u, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStartCB, true);
    reg.register_handler("sceDisplay_driver", 0xE2D3104Eu, "sceDisplayWaitVblankStartCB",
                         &sceDisplayWaitVblankStartCB, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceDisplay_driver", "sceDisplayAdjustAccumulatedHcount",
                          &sceDisplayAdjustAccumulatedHcount,
                          {0xA86C2E86u, 0xD0AF0979u, 0xE727AFDAu});
    reg.register_variants("sceDisplay_driver", "sceDisplayDisable", &sceDisplayDisable,
                          {0x1A4E0C25u, 0x32B67781u, 0xDB98F049u});
    reg.register_variants("sceDisplay_driver", "sceDisplayEnable", &sceDisplayEnable,
                          {0x7E67BFCFu, 0x946155FDu, 0xEB6C2BA3u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetAccumulatedHcount",
                          &sceDisplayGetAccumulatedHcount, {0x34662DEAu, 0xA99B94A3u, 0xCAC9C43Du});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetBrightness", &sceDisplayGetBrightness,
                          {0x14C854AAu, 0x1CB8CB47u, 0xB0B1C399u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetCurrentHcount",
                          &sceDisplayGetCurrentHcount, {0x51CE9C76u, 0x689C0CC2u, 0xDB559C60u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetForegroundLevel",
                          &sceDisplayGetForegroundLevel,
                          {0x45FC50F8u, 0x4E7E51FCu, 0x4F57737Au, 0x5118C462u, 0x8059136Au,
                           0x968BC266u, 0xAC14F1FFu, 0xC167F967u, 0xC1BEE043u, 0xF3C6C317u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetFrameBuf", &sceDisplayGetFrameBuf,
                          {0x3749CDA0u, 0xC28EFAA7u, 0xE56B11BAu});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetFramePerSec",
                          &sceDisplayGetFramePerSec, {0x13AA96B7u, 0x1EF4432Au, 0x4D1414AFu});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetResumeMode", &sceDisplayGetResumeMode,
                          {0x17998022u, 0x4BE9B40Bu, 0xC3C340AFu});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetVblankRest", &sceDisplayGetVblankRest,
                          {0x2F701A85u, 0x3737A23Bu, 0x3F945436u, 0x4DF74B6Eu, 0x93596B96u,
                           0x93CA8A9Bu, 0xB19F6AD7u, 0xE7397E7Au, 0xEA1852F2u});
    reg.register_variants("sceDisplay_driver", "sceDisplayGetVcount", &sceDisplayGetVcount,
                          {0x34C316C4u, 0x8ECE75CDu, 0xE8466BC2u});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsForeground", &sceDisplayIsForeground,
                          {0x044FF282u, 0x2D634972u, 0x6668FCDFu});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsPseudoField", &sceDisplayIsPseudoField,
                          {0x0B2CB2A3u, 0x28B0525Eu, 0x2DFD5B55u, 0x34516323u, 0x615B3FDFu,
                           0x8003EB9Du, 0x823F72B2u, 0x92C8F8B7u, 0xEBAB853Eu, 0xEE7FEFBEu});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsVblank", &sceDisplayIsVblank,
                          {0x760DBE90u, 0x8BE19BF8u, 0xE18FD694u});
    reg.register_variants("sceDisplay_driver", "sceDisplayIsVsync", &sceDisplayIsVsync,
                          {0x4B213264u, 0xA26AAF53u, 0xD7027B58u});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetBrightness", &sceDisplaySetBrightness,
                          {0x1380A62Eu, 0x267BF9F7u, 0x776ADFDBu});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetFrameBuf", &sceDisplaySetFrameBuf,
                          {0x3E954D17u, 0x4AB7497Fu, 0xCFB91094u});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetHoldMode", &sceDisplaySetHoldMode,
                          {0x2E6AA0ABu, 0x906281D5u, 0xB0D487B3u});
    reg.register_variants(
        "sceDisplay_driver", "sceDisplaySetPseudoVsync", &sceDisplaySetPseudoVsync,
        {0x10B1710Bu, 0x2960A167u, 0x3A0E2277u, 0xA44B9FFCu, 0xAE0E8972u, 0xCB034E7Du,
         0xE97E9718u});
    reg.register_variants("sceDisplay_driver", "sceDisplaySetResumeMode", &sceDisplaySetResumeMode,
                          {0x9555B7DAu, 0xE1AEC441u, 0xE4AB9AB5u});
    reg.register_variants("sceVshBridge", "vshDisplayIsPseudoField", &sceDisplayIsPseudoField,
                          {0x0CC334ADu, 0x172C990Eu, 0x200330F1u, 0x420E0F9Au, 0x58262F32u,
                           0x5B323D8Bu, 0x65692F57u, 0x6DDF0045u, 0xA6F9D9A6u, 0xBA75FF3Fu});
    reg.register_variants("sceVshBridge", "vshDisplaySetHoldMode", &sceDisplaySetHoldMode,
                          {0x07BF376Fu, 0x0E10922Au, 0x2027E829u, 0x5A491347u, 0x6DBC2EB7u,
                           0x77E6E39Au, 0x7B85B850u, 0x7D1C13B5u, 0x985568E8u, 0xE8DD6140u});
    reg.register_variants("sceVshBridge", "vshDisplaySetMode", &sceDisplaySetMode,
                          {0x243B7C57u, 0x49681407u, 0x5D307BD9u, 0x6A5AD13Bu, 0x7BA977D1u,
                           0x84A4738Eu, 0xB3E8E4EBu, 0xC1B2013Du, 0xF702FC07u, 0xF7B64D82u});
    reg.register_variants("sceVshBridge", "vshDisplaySetPseudoVsync", &sceDisplaySetPseudoVsync,
                          {0x17A5DEFCu, 0x1B0EBBD9u, 0x21EAE798u, 0x223840C5u, 0x22971D45u,
                           0x29B895D2u, 0x787A8BCDu, 0xA6A8B89Bu, 0xAE743835u, 0xDFB85AB2u});
}

} // namespace anypsp::prx
