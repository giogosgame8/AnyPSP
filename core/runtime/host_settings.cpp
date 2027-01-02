#include "runtime/host_settings.hpp"
#include "runtime/home_network.hpp"
#include "runtime/host_internet.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

namespace anypsp {
namespace {

struct ActionInfo {
    HostAction action;
    std::string_view name;
    uint32_t button; // as in SceCtrlData, or 0
};
constexpr ActionInfo kActions[] = {
    {HostAction::Up, "up", 0x000010u},
    {HostAction::Right, "right", 0x000020u},
    {HostAction::Down, "down", 0x000040u},
    {HostAction::Left, "left", 0x000080u},
    {HostAction::Cross, "cross", 0x004000u},
    {HostAction::Circle, "circle", 0x002000u},
    {HostAction::Square, "square", 0x008000u},
    {HostAction::Triangle, "triangle", 0x001000u},
    {HostAction::L, "l", 0x000100u},
    {HostAction::R, "r", 0x000200u},
    {HostAction::Start, "start", 0x000008u},
    {HostAction::Select, "select", 0x000001u},
    {HostAction::Home, "home", 0x010000u},
    {HostAction::StickUp, "stick_up", 0},
    {HostAction::StickRight, "stick_right", 0},
    {HostAction::StickDown, "stick_down", 0},
    {HostAction::StickLeft, "stick_left", 0},
    {HostAction::FullScreen, "toggle_full_screen", 0},
    {HostAction::Pause, "toggle_pause", 0},
    {HostAction::VolumeUp, "volume_up", 0},
    {HostAction::VolumeDown, "volume_down", 0},
    {HostAction::Mute, "toggle_mute", 0},
    {HostAction::Screenshot, "screenshot", 0},
    {HostAction::Fast, "toggle_fast", 0},
    {HostAction::Slow, "toggle_slow", 0},
    {HostAction::ChangeDisc, "change_disc", 0},
};
static_assert(std::size(kActions) == kHostActionCount);

struct KeyName {
    std::string_view name;
    uint16_t code;
};
/// As people write them; capital letters make no difference.
constexpr KeyName kKeyNames[] = {
    {"Backspace", 0x08}, {"Tab", 0x09}, {"Enter", 0x0D}, {"Shift", 0x10}, {"Ctrl", 0x11}, {"Pause", 0x13},
    {"CapsLock", 0x14}, {"Escape", 0x1B}, {"Space", 0x20}, {"PageUp", 0x21}, {"PageDown", 0x22}, {"End", 0x23},
    {"Home", 0x24}, {"Left", 0x25}, {"Up", 0x26}, {"Right", 0x27}, {"Down", 0x28}, {"Insert", 0x2D},
    {"Delete", 0x2E}, {"Multiply", 0x6A}, {"Add", 0x6B}, {"Subtract", 0x6D}, {"Decimal", 0x6E}, {"Divide", 0x6F},
    {"Plus", 0xBB}, {"Comma", 0xBC}, {"Minus", 0xBD}, {"Period", 0xBE},
    {"PadA", kPadA}, {"PadB", kPadB}, {"PadX", kPadX}, {"PadY", kPadY}, {"PadLB", kPadLB}, {"PadRB", kPadRB},
    {"PadLT", kPadLT}, {"PadRT", kPadRT}, {"PadBack", kPadBack}, {"PadStart", kPadStart}, {"PadLS", kPadLS},
    {"PadRS", kPadRS}, {"PadUp", kPadUp}, {"PadRight", kPadRight}, {"PadDown", kPadDown}, {"PadLeft", kPadLeft},
    {"PadRSUp", kPadRSUp}, {"PadRSRight", kPadRSRight}, {"PadRSDown", kPadRSDown}, {"PadRSLeft", kPadRSLeft},
};

std::string clean(std::string_view text) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool parse_number(std::string_view text, uint32_t low, uint32_t high, uint32_t& out) {
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < low || value > high) return false;
    out = value;
    return true;
}

bool parse_yes_no(std::string_view text, bool& out) {
    if (text != "yes" && text != "no") return false;
    out = text == "yes";
    return true;
}

/// The code of a key by its name in small letters, or 0.
uint16_t key_code(std::string_view name) {
    if (name.size() == 1 && name[0] >= 'a' && name[0] <= 'z') return static_cast<uint16_t>(name[0] - 'a' + 'A');
    if (name.size() == 1 && name[0] >= '0' && name[0] <= '9') return static_cast<uint16_t>(name[0]);
    uint32_t number = 0;
    if (name.starts_with("f") && parse_number(name.substr(1), 1, 24, number)) return static_cast<uint16_t>(0x6Fu + number);
    if (name.starts_with("numpad") && parse_number(name.substr(6), 0, 9, number)) return static_cast<uint16_t>(0x60u + number);
    const auto* const found = std::find_if(std::begin(kKeyNames), std::end(kKeyNames),
                                           [&](const KeyName& key) { return clean(key.name) == name; });
    return found == std::end(kKeyNames) ? uint16_t{0} : found->code;
}

bool parse_keys(std::string_view text, std::vector<uint16_t>& out) {
    std::vector<uint16_t> keys;
    while (!text.empty()) {
        const size_t comma = std::min(text.find(','), text.size());
        const std::string name = clean(text.substr(0, comma));
        text.remove_prefix(std::min(comma + 1, text.size()));
        if (name == "none" || name.empty()) continue;
        const uint16_t code = key_code(name);
        if (code == 0) return false;
        keys.push_back(code);
    }
    out = std::move(keys);
    return true;
}

bool apply(HostSettings& settings, std::string_view name, std::string_view value) {
    if (name == "volume") return parse_number(value, 0, 100, settings.volume);
    if (name == "fast_speed") return parse_number(value, 100, 400, settings.fast_speed);
    if (name == "slow_speed") return parse_number(value, 10, 100, settings.slow_speed);
    if (name == "window_size") return parse_number(value, 1, 16, settings.window_size);
    if (name == "dead_zone") return parse_number(value, 0, 90, settings.dead_zone);
    if (name == "full_screen") return parse_yes_no(value, settings.full_screen);
    if (name == "whole_pixels") return parse_yes_no(value, settings.whole_pixels);
    if (name == "pause_in_background") return parse_yes_no(value, settings.pause_in_background);
    if (name == "home_network") return parse_yes_no(value, settings.home_network);
    if (name == "internet") return parse_yes_no(value, settings.internet);
    if (name == "use_graphics_card") return parse_yes_no(value, settings.use_graphics_card);
    if (name == "smooth_colors") return parse_yes_no(value, settings.smooth_colors);
    if (name == "smooth_edges") return parse_yes_no(value, settings.smooth_edges);
    if (name == "better_enlarging") return parse_yes_no(value, settings.better_enlarging);
    if (name == "save_textures") return parse_yes_no(value, settings.save_textures);
    if (name == "crispness") return parse_number(value, 0, 100, settings.crispness);
    if (name == "shaded_corners") return parse_number(value, 0, 100, settings.shaded_corners);
    if (name == "glow") return parse_number(value, 0, 100, settings.glow);
    if (name == "shadows") return parse_number(value, 0, 100, settings.shadows);
    if (name == "clear_textures") return parse_number(value, 1, 16, settings.clear_textures);
    if (name == "sharpness" && value == "auto") return settings.sharpness = 0, true;
    if (name == "sharpness") return parse_number(value, 1, 8, settings.sharpness);
    for (const ActionInfo& info : kActions) {
        if (info.name == name) return parse_keys(value, settings.keys[static_cast<size_t>(info.action)]);
    }
    return false;
}

std::atomic<uint32_t> g_volume{100};

} // namespace

uint32_t button_named(std::string_view name) {
    for (const ActionInfo& info : kActions) {
        if (info.name == name) return info.button;
    }
    return 0;
}

std::string default_settings_text() {
    return R"(# Settings of AnyPSP. A line that is missing keeps its default; delete the file to get all of them back.

# Picture and sound
volume = 100               # 0 to 100
window_size = 2            # times 480 x 272
full_screen = no
whole_pixels = no          # yes: enlarge only by 2, 3, 4 ... with a black border around
pause_in_background = no   # stop while another window is active
home_network = no          # yes: ad hoc multiplayer also with other computers in the same network
internet = no              # yes: the game may use this computer's internet connection
use_graphics_card = yes    # no: the CPU draws
sharpness = auto           # 1: as on a PSP, 2 to 8: more pixels, auto: what the window shows, up to 4
smooth_colors = yes        # no: colors with dots, as games draw them. This and sharpness need the graphics card
smooth_edges = no          # yes: slanted lines without steps
better_enlarging = no      # yes: follows the lines when the window has more pixels than the picture
crispness = 0              # 0 to 100: more contrast between neighboring pixels
shaded_corners = 0         # 0 to 100: 3D scenes get darker where things meet
shadows = 0                # 0 to 100: things in 3D scenes throw shadows, if the game has a light like the sun
glow = 0                   # 0 to 100: the bright places of 3D scenes shine into the dark ones around them
save_textures = no         # yes: writes the textures of the game into textures/saved, for those who make other ones
clear_textures = 1         # 1: as on a PSP, up to 16: textures such as roads stay clear in the distance

# The PSP's buttons. Each can have several keys, separated by commas.
# Keys: A to Z, 0 to 9, F1 to F24, Up, Down, Left, Right, Enter, Space, Tab, Backspace, Escape, Shift, Ctrl,
#   Insert, Delete, Home, End, PageUp, PageDown, Pause, CapsLock, Plus, Minus, Comma, Period, Numpad0 to
#   Numpad9, Add, Subtract, Multiply, Divide, Decimal, or None.
# Gamepad, with the names of an Xbox controller: PadA, PadB, PadX, PadY, PadLB, PadRB, PadLT, PadRT, PadBack,
#   PadStart, PadLS, PadRS, PadUp, PadDown, PadLeft, PadRight. Its left stick is the PSP's stick.
#   The right stick, for games that turn the view with buttons: PadRSUp, PadRSDown, PadRSLeft, PadRSRight.
#   On a DualSense, PadA is Cross, PadB Circle, PadX Square, PadY Triangle, PadBack Create and PadStart Options.
up = Up, PadUp
down = Down, PadDown
left = Left, PadLeft
right = Right, PadRight
cross = Z, PadA
circle = X, PadB
square = A, PadX
triangle = S, PadY
l = Q, PadLB, PadLT
r = W, PadRB, PadRT
start = Enter, PadStart
select = Space, PadBack
home = Home                # asks whether to quit the game
stick_up = I
stick_down = K
stick_left = J
stick_right = L
dead_zone = 20             # percent that the gamepad's stick may move without an effect

# This program. Alt+Enter also switches to full screen and back.
toggle_full_screen = F11
toggle_pause = F9, Pause
toggle_mute = F6
volume_down = F7
volume_up = F8
screenshot = F12           # into the folder "pictures" beside this file, with a check of the textures
toggle_fast = F4           # once more: normal again
toggle_slow = F3
change_disc = F5           # for games on several discs, when they ask for the next one
fast_speed = 200           # percent, 100 to 400. The sound gets higher, and slower computers may not reach it
slow_speed = 50            # percent, 10 to 100
)";
}

std::string key_name(uint16_t code) {
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return std::string(1, static_cast<char>(code));
    if (code >= 0x70 && code <= 0x87) return "F" + std::to_string(code - 0x6F);
    if (code >= 0x60 && code <= 0x69) return "Numpad" + std::to_string(code - 0x60);
    const auto* const found = std::find_if(std::begin(kKeyNames), std::end(kKeyNames), [&](const KeyName& key) { return key.code == code; });
    return found == std::end(kKeyNames) ? std::string() : std::string(found->name);
}

HostSettings HostSettings::defaults() {
    std::vector<std::string> problems;
    return parse_settings(default_settings_text(), problems);
}

HostSettings parse_settings(std::string_view text, std::vector<std::string>& problems) {
    static const std::string kDefaults = default_settings_text();
    HostSettings settings;
    if (text != kDefaults) settings = parse_settings(kDefaults, problems);
    for (size_t number = 1; !text.empty(); ++number) {
        const size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        line = line.substr(0, line.find('#'));
        if (clean(line).empty()) continue;
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos ||
            !apply(settings, clean(line.substr(0, equals)), clean(line.substr(equals + 1)))) {
            problems.push_back("line " + std::to_string(number) + " is not understood: " + clean(line));
        }
    }
    return settings;
}

HostSettings load_settings(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::ofstream(path) << default_settings_text(); // no harm if it cannot be written
        HostSettings settings = HostSettings::defaults();
        settings.folder = std::filesystem::path(path).parent_path().string();
        return settings;
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    std::vector<std::string> problems;
    HostSettings settings = parse_settings(text, problems);
    for (const auto& problem : problems) std::cerr << "[AnyPSP] " << path << ": " << problem << "\n";
    allow_home_network(settings.home_network);
    allow_internet(settings.internet);
    settings.folder = std::filesystem::path(path).parent_path().string();
    return settings;
}

void add_right_stick(HostKeys& down, float x, float y) {
    constexpr float kFar = 0.5f;
    if (y > kFar) down.set(kPadRSUp);
    if (y < -kFar) down.set(kPadRSDown);
    if (x > kFar) down.set(kPadRSRight);
    if (x < -kFar) down.set(kPadRSLeft);
}

HostInput map_input(const HostSettings& settings, const HostKeys& down, float stick_x, float stick_y) {
    const auto held = [&](HostAction action) {
        const auto& keys = settings.keys[static_cast<size_t>(action)];
        return std::any_of(keys.begin(), keys.end(), [&](uint16_t key) { return down.test(key); });
    };
    HostInput input;
    for (const ActionInfo& info : kActions) {
        if (info.button != 0 && held(info.action)) input.buttons |= info.button;
    }

    // Outside of the dead zone the stick starts from zero again.
    const float dead = static_cast<float>(settings.dead_zone) / 100.0f;
    const float length = std::sqrt(stick_x * stick_x + stick_y * stick_y);
    const float scale = length > dead ? std::min(1.0f, (length - dead) / (1.0f - dead)) / length : 0.0f;
    float x = stick_x * scale, y = stick_y * scale;
    const auto one = [&](HostAction action) { return held(action) ? 1.0f : 0.0f; };
    x = std::clamp(x + one(HostAction::StickRight) - one(HostAction::StickLeft), -1.0f, 1.0f);
    y = std::clamp(y + one(HostAction::StickUp) - one(HostAction::StickDown), -1.0f, 1.0f);
    // The PSP counts from 0 to 255, up and left being 0.
    const auto to_psp = [](float v) { return static_cast<uint8_t>(std::clamp(std::lround(128.0f + v * 128.0f), 0l, 255l)); };
    HostKeys beside_text = down;
    for (size_t key = 0; key < kPadA; ++key) {
        if (key < 0x25u || key > 0x28u) beside_text.reset(key);
    }
    const auto direction = [&](bool towards, HostAction action) {
        const auto& keys = settings.keys[static_cast<size_t>(action)];
        return towards || std::any_of(keys.begin(), keys.end(), [&](uint16_t key) { return beside_text.test(key); });
    };
    constexpr float kFar = 0.5f;
    for (const ActionInfo& info : kActions) {
        const bool towards = (info.action == HostAction::Up && stick_y > kFar) || (info.action == HostAction::Down && stick_y < -kFar) ||
                             (info.action == HostAction::Right && stick_x > kFar) || (info.action == HostAction::Left && stick_x < -kFar);
        if (info.button != 0 && direction(towards, info.action)) input.buttons_beside_text |= info.button;
    }
    input.lx = to_psp(x);
    input.ly = to_psp(-y);
    return input;
}

uint32_t host_volume() { return g_volume.load(std::memory_order_relaxed); }
void set_host_volume(uint32_t percent) { g_volume.store(std::min(percent, 100u), std::memory_order_relaxed); }

} // namespace anypsp
