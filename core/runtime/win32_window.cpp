#include "runtime/win32_window.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "runtime/dualsense.hpp"
#include "runtime/host_sleep.hpp"

#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace anypsp {
namespace {

constexpr char kWindowClass[] = "AnyPSPWindowClass";
constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;

/// Reads the first gamepad through XInput, which is a part of Windows.
class Gamepad {
public:
    Gamepad() {
        for (const char* name : {"xinput1_4.dll", "xinput9_1_0.dll"}) {
            module_ = LoadLibraryExA(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (module_) break;
        }
        if (module_) {
            get_state_ = reinterpret_cast<GetState>(reinterpret_cast<void*>(GetProcAddress(module_, "XInputGetState")));
        }
    }
    ~Gamepad() {
        if (module_) FreeLibrary(module_);
    }
    Gamepad(const Gamepad&) = delete;
    Gamepad& operator=(const Gamepad&) = delete;

    /// Adds the buttons that are held to `down`. False without a gamepad.
    bool read(HostKeys& down, float& x, float& y) {
        x = y = 0.0f;
        if (!get_state_) return false;
        XINPUT_STATE state{};
        if (!connected_ || get_state_(index_, &state) != ERROR_SUCCESS) {
            connected_ = false;
            // Asking for a gamepad that is not there takes long, so not every time.
            const ULONGLONG now = GetTickCount64();
            if (now < next_search_) return false;
            next_search_ = now + 2000;
            for (DWORD i = 0; i < XUSER_MAX_COUNT && !connected_; ++i) {
                connected_ = get_state_(i, &state) == ERROR_SUCCESS;
                index_ = i;
            }
            if (!connected_) return false;
        }
        struct Button {
            DWORD mask;
            HostKey key;
        };
        static constexpr Button kButtons[] = {
            {XINPUT_GAMEPAD_A, kPadA}, {XINPUT_GAMEPAD_B, kPadB}, {XINPUT_GAMEPAD_X, kPadX}, {XINPUT_GAMEPAD_Y, kPadY},
            {XINPUT_GAMEPAD_LEFT_SHOULDER, kPadLB}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, kPadRB},
            {XINPUT_GAMEPAD_BACK, kPadBack}, {XINPUT_GAMEPAD_START, kPadStart},
            {XINPUT_GAMEPAD_LEFT_THUMB, kPadLS}, {XINPUT_GAMEPAD_RIGHT_THUMB, kPadRS},
            {XINPUT_GAMEPAD_DPAD_UP, kPadUp}, {XINPUT_GAMEPAD_DPAD_RIGHT, kPadRight},
            {XINPUT_GAMEPAD_DPAD_DOWN, kPadDown}, {XINPUT_GAMEPAD_DPAD_LEFT, kPadLeft},
        };
        for (const auto& [mask, key] : kButtons) {
            if (state.Gamepad.wButtons & mask) down.set(key);
        }
        if (state.Gamepad.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) down.set(kPadLT);
        if (state.Gamepad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) down.set(kPadRT);
        x = std::max(-1.0f, static_cast<float>(state.Gamepad.sThumbLX) / 32767.0f);
        y = std::max(-1.0f, static_cast<float>(state.Gamepad.sThumbLY) / 32767.0f);
        return true;
    }

private:
    using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    HMODULE module_ = nullptr;
    GetState get_state_ = nullptr;
    DWORD index_ = 0;
    bool connected_ = false;
    ULONGLONG next_search_ = 0;
};

/// Reads the first DualSense, which XInput does not know, without waiting for it.
class DualSense {
public:
    DualSense() { wait_.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr); }
    ~DualSense() {
        close();
        if (wait_.hEvent) CloseHandle(wait_.hEvent);
    }
    DualSense(const DualSense&) = delete;
    DualSense& operator=(const DualSense&) = delete;

    void read(HostKeys& down, float& x, float& y) {
        if (!wait_.hEvent || !(device_ != INVALID_HANDLE_VALUE || open())) return;
        // It sends hundreds of reports in a second, and only the last one counts. Windows keeps 32.
        for (int i = 0; i < 64; ++i) {
            if (!asked_) {
                ResetEvent(wait_.hEvent);
                if (!ReadFile(device_, incoming_.data(), static_cast<DWORD>(incoming_.size()), nullptr, &wait_) &&
                    GetLastError() != ERROR_IO_PENDING) {
                    close();
                    return;
                }
                asked_ = true;
            }
            DWORD size = 0;
            if (!GetOverlappedResult(device_, &wait_, &size, FALSE)) {
                if (GetLastError() == ERROR_IO_INCOMPLETE) break;
                close(); // switched off
                return;
            }
            asked_ = false;
            HostKeys held;
            float right = 0.0f, up = 0.0f;
            if (!read_dualsense_report({incoming_.data(), size}, held, right, up)) continue;
            held_ = held;
            x_ = right;
            y_ = up;
        }
        down |= held_;
        x = x_;
        y = y_;
    }

private:
    bool open() {
        const ULONGLONG now = GetTickCount64();
        if (now < next_search_) return false;
        next_search_ = now + 2000;
        UINT count = 0;
        if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0 || count == 0) return false;
        std::vector<RAWINPUTDEVICELIST> devices(count);
        const UINT found = GetRawInputDeviceList(devices.data(), &count, sizeof(RAWINPUTDEVICELIST));
        if (found == static_cast<UINT>(-1)) return false;
        devices.resize(found);
        for (const auto& entry : devices) {
            constexpr DWORD kSony = 0x054C, kDualSense = 0x0CE6, kDualSenseEdge = 0x0DF2;
            RID_DEVICE_INFO info{};
            info.cbSize = sizeof(info);
            UINT size = sizeof(info);
            if (entry.dwType != RIM_TYPEHID || GetRawInputDeviceInfoA(entry.hDevice, RIDI_DEVICEINFO, &info, &size) == static_cast<UINT>(-1)) {
                continue;
            }
            if (info.hid.dwVendorId != kSony || (info.hid.dwProductId != kDualSense && info.hid.dwProductId != kDualSenseEdge)) continue;
            if (info.hid.usUsagePage != 1 || info.hid.usUsage != 5) continue; // the part that is a gamepad
            std::array<char, 512> path{};
            size = static_cast<UINT>(path.size());
            if (GetRawInputDeviceInfoA(entry.hDevice, RIDI_DEVICENAME, path.data(), &size) == static_cast<UINT>(-1)) continue;
            device_ = CreateFileA(path.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OVERLAPPED, nullptr);
            if (device_ != INVALID_HANDLE_VALUE) return true;
        }
        return false;
    }

    void close() {
        if (device_ == INVALID_HANDLE_VALUE) return;
        if (asked_) {
            DWORD size = 0;
            CancelIo(device_);
            GetOverlappedResult(device_, &wait_, &size, TRUE); // Windows writes to incoming_ until then
        }
        CloseHandle(device_);
        device_ = INVALID_HANDLE_VALUE;
        asked_ = false;
        held_.reset();
        x_ = y_ = 0.0f;
    }

    HANDLE device_ = INVALID_HANDLE_VALUE;
    OVERLAPPED wait_{};
    bool asked_ = false;
    std::array<uint8_t, 1024> incoming_{};
    HostKeys held_;
    float x_ = 0.0f, y_ = 0.0f;
    ULONGLONG next_search_ = 0;
};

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
    HostKeys down;            // keys held now
    HostKeys pressed;         // since the last look, maybe released already
    HostKeys pad_before;
    std::string typed;
    std::vector<uint32_t> picture; // the last one, as Windows wants it
    uint32_t picture_width = 0, picture_height = 0;
    Gamepad gamepad;
    DualSense dualsense;

    bool stopped() const { return paused || (settings.pause_in_background && !active); }

    void show_state() {
        std::string text = title;
        if (paused) text += " (paused)";
        if (volume != 100) text += " - volume " + std::to_string(volume) + "%";
        SetWindowTextA(hwnd, text.c_str());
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
        if (GetForegroundWindow() == hwnd && !gamepad.read(pad, x, y)) dualsense.read(pad, x, y);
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
    use_graphics_card_ = settings.use_graphics_card;
    smooth_colors_ = settings.smooth_colors;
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
    while (impl_->open && impl_->stopped()) {
        host_clock_stop();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
        impl_->handle_messages();
        input_ = impl_->read_input();
    }
    host_clock_resume();
    return impl_->open;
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
std::string NativeWindow::take_text() { return {}; }
void NativeWindow::present_rgba(const uint32_t*, uint32_t, uint32_t) {}

} // namespace anypsp

#endif
