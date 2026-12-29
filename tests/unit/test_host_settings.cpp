// The user's settings, what keys and gamepads do, and the clock that stops while a program is paused.
#include "libs/prx/sceAudio/audio_mixer.hpp"
#include "runtime/dualsense.hpp"
#include "runtime/host_settings.hpp"
#include "runtime/host_sleep.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <initializer_list>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using anypsp::HostAction;
using anypsp::HostInput;
using anypsp::HostKeys;
using anypsp::HostSettings;

constexpr uint32_t kUp = 0x10, kCross = 0x4000, kCircle = 0x2000, kL = 0x100;

HostSettings parse(const std::string& text, size_t expected_problems) {
    std::vector<std::string> problems;
    HostSettings settings = anypsp::parse_settings(text, problems);
    EXPECT_EQ(problems.size(), expected_problems);
    return settings;
}

HostInput input(const HostSettings& settings, std::initializer_list<size_t> down, float x = 0, float y = 0) {
    HostKeys keys;
    for (const size_t key : down) keys.set(key);
    return anypsp::map_input(settings, keys, x, y);
}

void test_parsing() {
    const HostSettings defaults = parse(anypsp::default_settings_text(), 0);
    EXPECT_EQ(defaults.volume, 100u);
    EXPECT_EQ(defaults.window_size, 2u);
    EXPECT_TRUE(!defaults.home_network && parse("home_network = yes", 0).home_network);
    EXPECT_TRUE(!defaults.internet && parse("internet = yes", 0).internet);
    EXPECT_TRUE(!defaults.pause_in_background && !defaults.full_screen && !defaults.whole_pixels);
    EXPECT_TRUE(defaults.use_graphics_card && !parse("use_graphics_card = no", 0).use_graphics_card);
    EXPECT_EQ(defaults.sharpness, 0u);
    EXPECT_TRUE(defaults.smooth_colors && !parse("smooth_colors = no", 0).smooth_colors);
    EXPECT_EQ(parse("sharpness = 3", 0).sharpness, 3u);
    EXPECT_EQ(parse("sharpness = 3\nsharpness = Auto", 0).sharpness, 0u);
    EXPECT_EQ(parse("sharpness = 9", 1).sharpness, 0u);
    // Without a choice, a game looks as on a PSP.
    EXPECT_TRUE(!defaults.smooth_edges && !defaults.better_enlarging && defaults.crispness == 0u && defaults.clear_textures == 1u && defaults.shaded_corners == 0u && defaults.shadows == 0u && defaults.glow == 0u && !defaults.save_textures);
    const HostSettings better = parse("smooth_edges = yes\nbetter_enlarging = yes\ncrispness = 40\nclear_textures = 16\nshaded_corners = 60\nshadows = 70\nglow = 30\nsave_textures = yes", 0);
    EXPECT_TRUE(better.smooth_edges && better.better_enlarging && better.crispness == 40u && better.clear_textures == 16u && better.shaded_corners == 60u && better.shadows == 70u && better.glow == 30u && better.save_textures);
    // Every button but Home has a key, and no key does two things.
    HostKeys used;
    for (size_t action = 0; action < anypsp::kHostActionCount; ++action) {
        EXPECT_EQ(defaults.keys[action].empty(), action == static_cast<size_t>(HostAction::Home));
        for (const uint16_t key : defaults.keys[action]) {
            EXPECT_TRUE(!used.test(key));
            used.set(key);
        }
    }

    const HostSettings changed = parse("volume=40 # quiet\r\n\r\n  FULL_SCREEN = Yes\r\ncross = c, Numpad5,PadY\r\nup = none", 0);
    EXPECT_EQ(changed.volume, 40u);
    EXPECT_TRUE(changed.full_screen);
    EXPECT_EQ(input(changed, {'C'}).buttons, kCross);
    EXPECT_EQ(input(changed, {0x65}).buttons, kCross);
    EXPECT_EQ(input(changed, {anypsp::kPadY}).buttons, kCross | 0x1000u); // still triangle as well
    EXPECT_EQ(input(changed, {'Z'}).buttons, 0u);
    EXPECT_EQ(input(changed, {0x26}).buttons, 0u);
    EXPECT_EQ(input(changed, {'X'}).buttons, kCircle);

    // Lines that make no sense change nothing.
    const HostSettings wrong = parse("volume = 101\nvolume\nfull_screen = 1\ncross = Z, Zebra\nsound = 3\nl = F25\nup = F0", 7);
    EXPECT_EQ(wrong.volume, 100u);
    EXPECT_EQ(input(wrong, {'Z'}).buttons, kCross);
    EXPECT_EQ(input(wrong, {'Q'}).buttons, kL);
}

void test_input() {
    const HostSettings settings = HostSettings::defaults(); // dead zone of 20 percent
    HostInput in = input(settings, {0x26, 'Z', anypsp::kPadB, anypsp::kPadLT});
    EXPECT_EQ(in.buttons, kUp | kCross | kCircle | kL);
    EXPECT_EQ(in.lx, 128u);
    EXPECT_EQ(in.ly, 128u);
    in = input(settings, {}, 0.15f, -0.1f);
    EXPECT_TRUE(in.lx == 128 && in.ly == 128);
    in = input(settings, {}, 1.0f, 0.0f);
    EXPECT_TRUE(in.lx == 255 && in.ly == 128);
    in = input(settings, {}, 0.0f, 1.0f);
    EXPECT_TRUE(in.lx == 128 && in.ly == 0);
    in = input(settings, {}, -0.6f, 0.0f); // half of the way that is left
    EXPECT_TRUE(in.lx == 64 && in.ly == 128);
    in = input(settings, {'J', 'K'});
    EXPECT_TRUE(in.lx == 0 && in.ly == 255 && in.buttons == 0);
    in = input(settings, {'J', 'L'});
    EXPECT_EQ(in.lx, 128u);
}

void test_clock() {
    const auto pause = [] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); };
    anypsp::host_clock_stop();
    const uint64_t stopped = anypsp::host_now_us();
    pause();
    EXPECT_EQ(anypsp::host_now_us(), stopped);
    anypsp::host_clock_stop(); // once more changes nothing
    // A thread that sleeps goes on sleeping.
    uint64_t woken = 0;
    std::thread sleeper([&] {
        anypsp::host_sleep_until_us(stopped + 1000u);
        woken = anypsp::host_now_us();
    });
    pause();
    anypsp::host_clock_resume();
    const uint64_t resumed = anypsp::host_now_us();
    EXPECT_TRUE(resumed >= stopped && resumed < stopped + 25000u);
    sleeper.join();
    EXPECT_TRUE(woken >= stopped + 1000u);
    anypsp::host_clock_resume();
    EXPECT_TRUE(anypsp::host_now_us() >= resumed);

    anypsp::host_clock_only_waits();
    const uint64_t start = anypsp::host_now_us();
    pause();
    EXPECT_EQ(anypsp::host_now_us(), start);
    anypsp::host_sleep_until_us(start + 5'000'000u);
    anypsp::host_sleep_until_us(start); // over already
    EXPECT_EQ(anypsp::host_now_us(), start + 5'000'000u);
    anypsp::host_clock_resume();
    pause();
    EXPECT_TRUE(anypsp::host_now_us() > start + 5'000'000u);
}

void test_speed() {
    using namespace anypsp;
    using Real = std::chrono::steady_clock;
    // Real microseconds until the clock has moved on by `passes`, and how far the date has moved on.
    const auto measure = [](uint32_t speed, uint64_t passes, uint64_t& date) {
        host_clock_set_speed(speed);
        const uint64_t start = host_now_us(), first_date = host_date_us();
        const auto real = Real::now();
        host_sleep_until_us(start + passes);
        date = host_date_us() - first_date;
        return std::chrono::duration_cast<std::chrono::microseconds>(Real::now() - real).count();
    };
    const uint64_t before = host_now_us();
    uint64_t date = 0;
    const auto fast = measure(400, 200'000, date);
    EXPECT_TRUE(fast >= 49'900 && fast < 150'000);
    EXPECT_TRUE(date >= 199'000u);
    const auto slow = measure(50, 20'000, date);
    EXPECT_TRUE(slow >= 39'900);
    EXPECT_TRUE(date >= 19'900u);
    // Changing the speed itself does not move the clock.
    host_clock_stop();
    const uint64_t stopped = host_now_us();
    const int64_t ahead = host_clock_ahead_us();
    host_clock_set_speed(100);
    EXPECT_EQ(host_now_us(), stopped);
    EXPECT_EQ(host_clock_ahead_us(), ahead);
    host_clock_resume();
    EXPECT_TRUE(host_now_us() >= stopped && stopped >= before + 220'000u);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_EQ(host_clock_ahead_us(), ahead);
    host_clock_set_speed(0);
    EXPECT_EQ(host_clock_speed(), 1u);
    host_clock_set_speed(100);
}

void test_stretched_sound() {
    const std::vector<int16_t> from = {0, 0, 100, -100, 200, -200, 300, -300};
    std::vector<int16_t> longer(16), shorter(4);
    anypsp::prx::stretch_sound(from, longer.data(), 8);
    EXPECT_TRUE(longer == std::vector<int16_t>({0, 0, 50, -50, 100, -100, 150, -150, 200, -200, 250, -250, 300, -300, 300, -300}));
    anypsp::prx::stretch_sound(from, shorter.data(), 2);
    EXPECT_TRUE(shorter == std::vector<int16_t>({0, 0, 200, -200}));
    const std::vector<int16_t> loud = {32767, -32768, -32768, 32767};
    anypsp::prx::stretch_sound(loud, longer.data(), 8); // no overflow
    EXPECT_TRUE(longer[0] == 32767 && longer[4] == 0 && longer[8] == -32768);
}

} // namespace

void test_dualsense() {
    using namespace anypsp;
    struct Form {
        size_t size, stick, buttons;
        uint8_t id;
    };
    for (const Form& form : {Form{64, 1, 8, 0x01}, Form{78, 1, 5, 0x01}, Form{78, 2, 9, 0x31}}) {
        std::vector<uint8_t> report(form.size);
        report[0] = form.id;
        const auto read = [&](uint8_t first, uint8_t second, uint8_t right, uint8_t low, float& x, float& y) {
            report[form.stick] = right;
            report[form.stick + 1] = low;
            report[form.stick + 2] = report[form.stick + 3] = 0x80;
            report[form.buttons] = first;
            report[form.buttons + 1] = second;
            HostKeys down;
            EXPECT_TRUE(read_dualsense_report(report, down, x, y));
            return down;
        };
        float x = 0.0f, y = 0.0f;
        EXPECT_TRUE(read(0x08, 0x00, 0x80, 0x7F, x, y).none());
        EXPECT_TRUE(x > -0.01f && x < 0.01f && y > -0.01f && y < 0.01f);
        HostKeys expected;
        expected.set(kPadUp).set(kPadLeft).set(kPadA).set(kPadRB).set(kPadStart); // up and left, Cross, R1, Options
        EXPECT_TRUE(read(0x27, 0x22, 0xFF, 0x00, x, y) == expected);
        EXPECT_TRUE(x == 1.0f && y == 1.0f);
        expected.reset().set(kPadRight).set(kPadDown).set(kPadX).set(kPadB).set(kPadY).set(kPadLT).set(kPadBack);
        EXPECT_TRUE(read(0xD3, 0x14, 0x00, 0xFF, x, y) == expected);
        EXPECT_TRUE(x == -1.0f && y == -1.0f);
        report[form.stick + 2] = 0xF0; // the right stick to the right and up
        report[form.stick + 3] = 0x10;
        HostKeys down;
        EXPECT_TRUE(read_dualsense_report(report, down, x, y));
        EXPECT_TRUE(down == HostKeys(expected).set(kPadRSRight).set(kPadRSUp));
    }
    HostKeys down;
    float x = 0.0f, y = 0.0f;
    EXPECT_TRUE(!read_dualsense_report({}, down, x, y));
    EXPECT_TRUE(!read_dualsense_report(std::vector<uint8_t>(10, 1), down, x, y));
}

void test_key_names() {
    using namespace anypsp;
    size_t named = 0;
    for (uint16_t code = 1; code < kHostKeyCount; ++code) {
        const std::string name = key_name(code);
        if (name.empty()) continue;
        ++named;
        std::vector<std::string> problems;
        const HostSettings settings = parse_settings("cross = " + name, problems);
        EXPECT_TRUE(problems.empty() && settings.keys[static_cast<size_t>(HostAction::Cross)] == std::vector<uint16_t>{code});
    }
    EXPECT_EQ(named, size_t{26 + 10 + 24 + 10 + 28 + 20});
    EXPECT_EQ(key_name(kPadStart), std::string("PadStart"));
    EXPECT_EQ(key_name(0x5B), std::string());
}

void test_buttons_beside_text() {
    using namespace anypsp;
    const HostSettings settings = HostSettings::defaults();
    HostKeys down;
    down.set('Z').set(0x28); // Cross and down
    const HostInput typed = map_input(settings, down, 0.0f, 0.0f);
    EXPECT_EQ(typed.buttons, 0x4040u);
    EXPECT_EQ(typed.buttons_beside_text, 0x40u);
    HostKeys right_stick;
    anypsp::add_right_stick(right_stick, -0.4f, -0.8f);
    EXPECT_TRUE(right_stick == HostKeys().set(kPadRSDown));
    std::vector<std::string> problems;
    EXPECT_EQ(map_input(parse_settings("r = PadRSDown", problems), right_stick, 0.0f, 0.0f).buttons, 0x200u);
    const HostInput pad = map_input(settings, HostKeys().set(kPadA), -0.9f, 0.0f);
    EXPECT_EQ(pad.buttons, 0x4000u);
    EXPECT_EQ(pad.buttons_beside_text, 0x4080u);
}

void run_host_settings_tests() {
    test_dualsense();
    test_buttons_beside_text();
    test_key_names();
    std::cout << "Running tests for the settings of the user...\n";
    test_parsing();
    test_input();
    test_clock();
    test_speed();
    test_stretched_sound();
}
