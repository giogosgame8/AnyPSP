#include "runtime/win32_window.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "runtime/host_gamepad.hpp"
#include "runtime/host_sleep.hpp"

#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace anypsp {
namespace {

constexpr char kWindowClass[] = "AnyPSPWindowClass";
constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;

} // namespace

struct NativeWindow::Impl {
    HWND hwnd = nullptr;
    std::string title;
    HostSettings settings;
    bool open = false;
    bool active = true;       // the user works with this window
    bool paused = false;      // by the user
    bool held_by_system = false; // while the window is moved or a menu is open
    bool full_screen = false;
    bool shown_by_card = false;
    WINDOWPLACEMENT placement{};
    uint32_t volume = 100, volume_before_mute = 100;
    bool wants_screenshot = false, wants_disc = false;
    std::string note;
    ULONGLONG note_end = 0;
    HostKeys down;            // keys held now
    HostKeys pressed;         // since the last look, maybe released already
    HostKeys pad_before;
    std::string typed;
    std::vector<uint32_t> picture; // the last one, as Windows wants it
    uint32_t picture_width = 0, picture_height = 0;
    HostGamepad gamepad;

    bool stopped() const { return paused || (settings.pause_in_background && !active); }

    void show_state() {
        std::string text = title;
        if (paused) text += " (paused)";
        if (const uint32_t speed = host_clock_speed(); speed != 100) text += " - speed " + std::to_string(speed) + "%";
        if (volume != 100) text += " - volume " + std::to_string(volume) + "%";
        if (!note.empty()) text += " - " + note;
        SetWindowTextA(hwnd, text.c_str());
    }

    /// Changes to a speed, or back to the normal one.
    void toggle_speed(uint32_t percent) {
        host_clock_set_speed(host_clock_speed() == percent ? 100u : percent);
        show_state();
    }

    void set_volume(uint32_t percent) {
        volume = percent;
        set_host_volume(percent);
        show_state();
    }

    void set_full_screen(bool on) {
        if (on == full_screen) return;
        if (on) {
            placement.length = sizeof(placement);
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (!GetWindowPlacement(hwnd, &placement) ||
                !GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
                return;
            }
            full_screen = true;
            const RECT& r = monitor.rcMonitor;
            SetWindowLongPtrA(hwnd, GWL_STYLE, static_cast<LONG_PTR>(WS_POPUP | WS_VISIBLE));
            SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        } else {
            full_screen = false;
            SetWindowLongPtrA(hwnd, GWL_STYLE, static_cast<LONG_PTR>(kWindowStyle | WS_VISIBLE));
            SetWindowPlacement(hwnd, &placement);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    }

    bool is_key_of(HostAction action, size_t key) const {
        const auto& keys = settings.keys[static_cast<size_t>(action)];
        return std::find(keys.begin(), keys.end(), key) != keys.end();
    }

    /// A key or button went down.
    void press(size_t key) {
        pressed.set(key);
        if (is_key_of(HostAction::FullScreen, key)) set_full_screen(!full_screen);
        if (is_key_of(HostAction::Pause, key)) {
            paused = !paused;
            show_state();
        }
        if (is_key_of(HostAction::Screenshot, key)) wants_screenshot = true;
        if (is_key_of(HostAction::ChangeDisc, key)) wants_disc = true;
        if (is_key_of(HostAction::Fast, key)) toggle_speed(settings.fast_speed);
        if (is_key_of(HostAction::Slow, key)) toggle_speed(settings.slow_speed);
        if (is_key_of(HostAction::VolumeUp, key)) set_volume(std::min(volume + 10u, 100u));
        if (is_key_of(HostAction::VolumeDown, key)) set_volume(volume - std::min(volume, 10u));
        if (is_key_of(HostAction::Mute, key)) {
            if (volume != 0) volume_before_mute = std::exchange(volume, 0u);
            else volume = volume_before_mute;
            set_volume(volume);
        }
    }

    /// As large as fits without changing the shape, in the middle.
    Place place_of(uint32_t picture_w, uint32_t picture_h) const {
        RECT client{};
        GetClientRect(hwnd, &client);
        const int width = client.right, height = client.bottom;
        const int pw = static_cast<int>(picture_w), ph = static_cast<int>(picture_h);
        int w = width, h = height;
        if (settings.whole_pixels && width >= pw && height >= ph) {
            const int times = std::min(width / pw, height / ph);
            w = pw * times;
            h = ph * times;
        } else if (static_cast<int64_t>(width) * ph > static_cast<int64_t>(height) * pw) {
            w = std::max(1, MulDiv(height, pw, ph));
        } else {
            h = std::max(1, MulDiv(width, ph, pw));
        }
        return {hwnd, width, height, (width - w) / 2, (height - h) / 2, w, h};
    }

    void draw(HDC hdc) const {
        if (shown_by_card) return;
        RECT client{};
        GetClientRect(hwnd, &client);
        const int width = client.right, height = client.bottom;
        if (width <= 0 || height <= 0) return;
        if (picture.empty()) {
            FillRect(hdc, &client, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            return;
        }
        const int pw = static_cast<int>(picture_width), ph = static_cast<int>(picture_height);
        const Place place = place_of(picture_width, picture_height);
        const int x = place.x, y = place.y, w = place.width, h = place.height;
        const auto black = [&](int left, int top, int right, int bottom) {
            if (left < right && top < bottom) PatBlt(hdc, left, top, right - left, bottom - top, BLACKNESS);
        };
        black(0, 0, width, y);
        black(0, y + h, width, height);
        black(0, y, x, y + h);
        black(x + w, y, width, y + h);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = pw;
        info.bmiHeader.biHeight = -ph; // top-down
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(hdc, COLORONCOLOR);
        StretchDIBits(hdc, x, y, w, h, 0, 0, pw, ph, picture.data(), &info, DIB_RGB_COLORS, SRCCOPY);
    }

    void hold(bool on) {
        held_by_system = on;
        if (on) host_clock_stop();
        else if (!stopped()) host_clock_resume();
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        const bool repeated = (lp & (1 << 30)) != 0; // of a key that is held
        switch (msg) {
        case WM_CLOSE:
            open = false;
            return 0;
        case WM_ACTIVATE:
            active = LOWORD(wp) != WA_INACTIVE;
            if (!active) down.reset(); // nobody tells when these keys are released
            return 0;
        case WM_SYSKEYDOWN:
            if (wp == VK_RETURN) {
                if (!repeated) set_full_screen(!full_screen);
                return 0;
            }
            if (wp != VK_F10) break; // Alt+F4 and the like
            [[fallthrough]];
        case WM_KEYDOWN:
            if (wp < 0x100u) {
                down.set(wp);
                if (!repeated) press(wp);
            }
            return 0;
        case WM_SYSKEYUP:
        case WM_KEYUP:
            if (wp < 0x100u) down.reset(wp);
            if (msg == WM_KEYUP || wp == VK_F10) return 0;
            break;
        case WM_CHAR:
            if (typed.size() < 256) typed += static_cast<char>(wp);
            return 0;
        case WM_ENTERSIZEMOVE:
        case WM_ENTERMENULOOP: hold(true); return 0;
        case WM_EXITSIZEMOVE:
        case WM_EXITMENULOOP: hold(false); return 0;
        case WM_LBUTTONDBLCLK: set_full_screen(!full_screen); return 0;
        case WM_SETCURSOR:
            if (full_screen && LOWORD(lp) == HTCLIENT) {
                SetCursor(nullptr);
                return TRUE;
            }
            break;
        case WM_ERASEBKGND: return 1; // draw() covers everything
        case WM_SIZE: InvalidateRect(hwnd, nullptr, FALSE); return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            if (const HDC hdc = BeginPaint(hwnd, &paint)) draw(hdc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        default: break;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            const auto* const create = reinterpret_cast<const CREATESTRUCTA*>(lp);
            SetWindowLongPtrA(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* const self = reinterpret_cast<Impl*>(GetWindowLongPtrA(window, GWLP_USERDATA));
        if (!self) return DefWindowProcA(window, msg, wp, lp);
        self->hwnd = window;
        return self->handle(msg, wp, lp);
    }

    void handle_messages() {
        MSG msg{};
        while (PeekMessageA(&msg, hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

    HostInput read_input() {
        HostKeys pad;
        float x = 0.0f, y = 0.0f;
        // Unlike the keyboard, a gamepad does not know which window it is for.
        if (GetForegroundWindow() == hwnd) gamepad.read(pad, x, y);
        const HostKeys new_buttons = pad & ~std::exchange(pad_before, pad);
        for (size_t key = kPadA; key < kHostKeyCount; ++key) {
            if (new_buttons.test(key)) press(key);
        }
        const HostKeys keys = down | std::exchange(pressed, {}) | pad;
        return map_input(settings, keys, x, y);
    }
};

NativeWindow::NativeWindow(uint32_t width, uint32_t height, const std::string& title, const HostSettings& settings)
    : impl_(std::make_unique<Impl>()) {
    SetProcessDPIAware(); // otherwise Windows enlarges the picture once more
    impl_->title = title;
    impl_->settings = settings;
    WNDCLASSA wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = Impl::window_proc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursorA(nullptr, MAKEINTRESOURCEA(32512)); // the arrow
    wc.lpszClassName = kWindowClass;
    RegisterClassA(&wc);

    // The size that was asked for, or the largest one that fits on the screen.
    RECT screen{};
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &screen, 0);
    RECT r{};
    for (uint32_t times = std::max(settings.window_size, 1u); times > 0; --times) {
        r = {0, 0, static_cast<LONG>(width * times), static_cast<LONG>(height * times)};
        AdjustWindowRect(&r, kWindowStyle, FALSE);
        if (r.right - r.left <= screen.right - screen.left && r.bottom - r.top <= screen.bottom - screen.top) break;
    }
    impl_->hwnd = CreateWindowExA(0, kWindowClass, title.c_str(), kWindowStyle | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                                  r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, impl_.get());
    impl_->open = impl_->hwnd != nullptr;
    if (!impl_->open) return;
    // A program started from another one may not get to the front, and then must not wait for it.
    impl_->active = true;
    settings_ = settings;
    impl_->set_volume(settings.volume);
    impl_->set_full_screen(settings.full_screen);
}

NativeWindow::~NativeWindow() {
    host_clock_resume();
    if (impl_->hwnd) DestroyWindow(impl_->hwnd);
}

bool NativeWindow::is_open() const { return impl_->open; }

NativeWindow::Place NativeWindow::place_of(uint32_t width, uint32_t height) const { return impl_->place_of(width, height); }
void NativeWindow::shown_by_card() { impl_->shown_by_card = true; }

uint32_t NativeWindow::picture_scale() const {
    const HostSettings& settings = impl_->settings;
    if (settings.sharpness != 0) return settings.sharpness;
    RECT client{};
    GetClientRect(impl_->hwnd, &client);
    constexpr int kWidth = 480, kHeight = 272;
    // Rounded up, except when every pixel has to get the same size.
    const int w = settings.whole_pixels ? 0 : kWidth - 1, h = settings.whole_pixels ? 0 : kHeight - 1;
    const int times = std::min((client.right + w) / kWidth, (client.bottom + h) / kHeight);
    // More than 4 was too slow for Ridge Racer 2 on a GeForce RTX 4070, so that has to be asked for.
    return static_cast<uint32_t>(std::clamp(times, 1, 4));
}

bool NativeWindow::pump_events() {
    if (!impl_->open) return false;
    impl_->handle_messages();
    input_ = impl_->read_input();
    if (!impl_->note.empty() && GetTickCount64() > impl_->note_end) {
        impl_->note.clear();
        impl_->show_state();
    }
    while (impl_->open && impl_->stopped()) {
        host_clock_stop();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
        impl_->handle_messages();
        input_ = impl_->read_input();
    }
    host_clock_resume();
    return impl_->open;
}

bool NativeWindow::take_screenshot_request() { return std::exchange(impl_->wants_screenshot, false); }
bool NativeWindow::take_disc_request() { return std::exchange(impl_->wants_disc, false); }

std::string NativeWindow::ask_for_disc() {
    // Loaded only here, so that programs need no further library.
    static const HMODULE library = LoadLibraryExW(L"comdlg32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto ask = library ? reinterpret_cast<decltype(&GetOpenFileNameW)>(
                                   reinterpret_cast<void*>(GetProcAddress(library, "GetOpenFileNameW")))
                             : nullptr;
    if (!ask) return {};
    std::wstring file(32768, L'\0');
    OPENFILENAMEW question{};
    question.lStructSize = sizeof(question);
    question.hwndOwner = impl_->hwnd;
    question.lpstrFilter = L"Disc images (*.iso, *.cso)\0*.iso;*.cso\0";
    question.lpstrFile = file.data();
    question.nMaxFile = static_cast<DWORD>(file.size());
    question.lpstrTitle = L"The next disc of this game";
    question.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    host_clock_stop();
    const bool chosen = ask(&question) != FALSE;
    host_clock_resume();
    impl_->down.reset(); // the keys were for the other window
    impl_->pressed.reset();
    if (!chosen) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, file.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string name(static_cast<size_t>(std::max(size, 1)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, file.c_str(), -1, name.data(), size, nullptr, nullptr);
    name.pop_back();
    return name;
}

void NativeWindow::show_note(const std::string& text) {
    impl_->note = text;
    impl_->note_end = GetTickCount64() + 3000;
    impl_->show_state();
}

std::string NativeWindow::take_text() {
    // The keys were typed, not pressed as PSP buttons.
    impl_->down.reset();
    impl_->pressed.reset();
    return std::exchange(impl_->typed, {});
}

void NativeWindow::present_rgba(const uint32_t* rgba_pixels, uint32_t width, uint32_t height) {
    if (!impl_->open || !rgba_pixels || width == 0 || height == 0) return;
    impl_->shown_by_card = false;
    // Windows wants red and blue the other way around.
    impl_->picture.resize(static_cast<size_t>(width) * height);
    std::transform(rgba_pixels, rgba_pixels + impl_->picture.size(), impl_->picture.begin(), [](uint32_t p) {
        return (p & 0xFF00FF00u) | ((p & 0x00FF0000u) >> 16) | ((p & 0x000000FFu) << 16);
    });
    impl_->picture_width = width;
    impl_->picture_height = height;
    if (const HDC hdc = GetDC(impl_->hwnd)) {
        impl_->draw(hdc);
        ReleaseDC(impl_->hwnd, hdc);
    }
}

} // namespace anypsp

#else

namespace anypsp {

struct NativeWindow::Impl {};
NativeWindow::NativeWindow(uint32_t, uint32_t, const std::string&, const HostSettings&) {}
NativeWindow::~NativeWindow() = default;
bool NativeWindow::is_open() const { return false; }
uint32_t NativeWindow::picture_scale() const { return 1; }
NativeWindow::Place NativeWindow::place_of(uint32_t, uint32_t) const { return {}; }
void NativeWindow::shown_by_card() {}
bool NativeWindow::pump_events() { return false; }
bool NativeWindow::take_screenshot_request() { return false; }
bool NativeWindow::take_disc_request() { return false; }
std::string NativeWindow::ask_for_disc() { return {}; }
void NativeWindow::show_note(const std::string&) {}
std::string NativeWindow::take_text() { return {}; }
void NativeWindow::present_rgba(const uint32_t*, uint32_t, uint32_t) {}

} // namespace anypsp

#endif
