#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace anypsp {

/// What a key or a button of a gamepad can do.
enum class HostAction : uint8_t {
    Up, Right, Down, Left, Cross, Circle, Square, Triangle, L, R, Start, Select, Home,
    StickUp, StickRight, StickDown, StickLeft,
    FullScreen, Pause, VolumeUp, VolumeDown, Mute, Screenshot, Fast, Slow, ChangeDisc,
    Count
};
constexpr size_t kHostActionCount = static_cast<size_t>(HostAction::Count);

/// Codes of keys are the virtual key codes of Windows. The buttons of a gamepad follow them, named
/// after the ones of an Xbox controller.
enum HostKey : uint16_t {
    kPadA = 0x100, kPadB, kPadX, kPadY, kPadLB, kPadRB, kPadLT, kPadRT, kPadBack, kPadStart, kPadLS, kPadRS,
    kPadUp, kPadRight, kPadDown, kPadLeft,
    kPadRSUp, kPadRSRight, kPadRSDown, kPadRSLeft, // the right stick, which a PSP does not have
    kHostKeyCount
};
using HostKeys = std::bitset<kHostKeyCount>;

/// Adds the directions into which the right stick is pushed: -1 to 1, with up and right positive.
void add_right_stick(HostKeys& down, float x, float y);
/// The bit in SceCtrlData of a button named as in the settings file, or 0.
uint32_t button_named(std::string_view name);

/// What the user can choose, from a text file with lines like "cross = Z, PadA".
struct HostSettings {
    std::array<std::vector<uint16_t>, kHostActionCount> keys;
    uint32_t volume = 100;           ///< of this program, in percent
    uint32_t fast_speed = 200;       ///< of the game while it is sped up, in percent
    uint32_t slow_speed = 50;        ///< while it is slowed down
    uint32_t window_size = 2;        ///< times the size of the PSP's screen
    bool full_screen = false;
    bool whole_pixels = false;       ///< every pixel of the PSP gets the same size
    bool pause_in_background = false;
    bool home_network = false;       ///< ad hoc also with other computers
    bool internet = false;           ///< programs may use the computer's connection
    bool use_graphics_card = true;   ///< to draw, if it can
    bool smooth_colors = true;       ///< more than the 32768 of most games, without their dots
    uint32_t sharpness = 0;          ///< times the PSP's pixels in each direction; 0: what the window shows, up to 4
    bool smooth_edges = false;       ///< of the picture that is shown
    uint32_t crispness = 0;          ///< of the picture that is shown, in percent
    bool better_enlarging = false;   ///< when the window has more pixels than the picture
    uint32_t shaded_corners = 0;     ///< in 3D scenes, in percent
    uint32_t glow = 0;               ///< around the bright places of 3D scenes, in percent
    uint32_t shadows = 0;            ///< in 3D scenes with a light like the sun, in percent
    uint32_t clear_textures = 1;     ///< looks at a texture for each pixel in the distance
    bool save_textures = false;      ///< as files, for those who make other ones
    std::string folder;              ///< where the file is, from load_settings()
    uint32_t dead_zone = 20;         ///< of the stick, in percent

    /// The settings of default_settings_text().
    static HostSettings defaults();
};

/// A settings file with the defaults and explanations.
std::string default_settings_text();

/// What a settings file calls a key or a button of a gamepad, or nothing when it cannot be used.
std::string key_name(uint16_t code);

/// Reads settings. What the text leaves out keeps its default. Adds a message to `problems` for each
/// line that makes no sense.
HostSettings parse_settings(std::string_view text, std::vector<std::string>& problems);

/// Reads a settings file, or writes one with the defaults if there is none. Problems go to stderr.
HostSettings load_settings(const std::string& path);

/// The state of the PSP's controls.
struct HostInput {
    uint32_t buttons = 0; ///< as in SceCtrlData
    uint8_t lx = 128, ly = 128;
    /// The buttons again, but only from the gamepad and the arrow keys: letters may be text that the user types.
    /// The stick counts as directions.
    uint32_t buttons_beside_text = 0;
};

/// Works out what the keys mean. `stick_x` and `stick_y` are the stick of a gamepad, -1 to 1 with up
/// and right positive.
HostInput map_input(const HostSettings& settings, const HostKeys& down, float stick_x, float stick_y);

/// Volume of this program in percent, for whoever plays the sound.
uint32_t host_volume();
void set_host_volume(uint32_t percent);

} // namespace anypsp
