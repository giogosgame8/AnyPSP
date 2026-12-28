#include "runtime/win32_window.hpp"

#ifdef _WIN32
#include <windows.h>
#include <utility>
#include <vector>

namespace anypsp {
namespace {

uint32_t g_last_buttons = 0;
std::string g_typed;
bool g_window_closed = false;

uint32_t map_vk_to_psp(WPARAM vk) {
    switch (vk) {
    case VK_UP: return 0x000010u;
    case VK_RIGHT: return 0x000020u;
    case VK_DOWN: return 0x000040u;
    case VK_LEFT: return 0x000080u;
    case 'Z': return 0x004000u; // Cross
    case 'X': return 0x002000u; // Circle
    case 'A': return 0x008000u; // Square
    case 'S': return 0x001000u; // Triangle
    case 'Q': return 0x000100u; // L
    case 'W': return 0x000200u; // R
    case VK_RETURN: return 0x000008u; // Start
    case VK_SPACE: return 0x000001u;  // Select
    default: return 0;
    }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
    case WM_DESTROY:
        g_window_closed = true;
        PostQuitMessage(0);
        return 0;
    case WM_KEYDOWN:
        if ((lp & (1 << 30)) == 0) g_last_buttons |= map_vk_to_psp(wp); // not for repeats of a held key
        return 0;
    case WM_CHAR:
        if (g_typed.size() < 256) g_typed += static_cast<char>(wp);
        return 0;
    case WM_KEYUP:
        g_last_buttons &= ~map_vk_to_psp(wp);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

} // namespace

NativeWindow::NativeWindow(uint32_t width, uint32_t height, const std::string& title)
    : width_(width), height_(height) {
    g_window_closed = false;
    g_last_buttons = 0;
    WNDCLASSA wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "AnyPSPWindowClass";
    RegisterClassA(&wc);

    RECT r{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);

    HWND hwnd = CreateWindowExA(0, "AnyPSPWindowClass", title.c_str(),
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                r.right - r.left, r.bottom - r.top,
                                nullptr, nullptr, wc.hInstance, nullptr);
    hwnd_ = hwnd;
    open_ = (hwnd != nullptr);
}

NativeWindow::~NativeWindow() {
    if (hwnd_) {
        DestroyWindow(static_cast<HWND>(hwnd_));
        hwnd_ = nullptr;
    }
}

bool NativeWindow::pump_events() {
    if (!open_) return false;
    MSG msg{};
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    buttons_ = g_last_buttons;
    if (g_window_closed) open_ = false;
    return open_;
}

std::string NativeWindow::take_text() {
    g_last_buttons = 0; // the keys were typed, not pressed as PSP buttons
    return std::exchange(g_typed, {});
}

void NativeWindow::present_rgba(const uint32_t* rgba_pixels, uint32_t width, uint32_t height) {
    if (!open_ || !hwnd_ || !rgba_pixels || width == 0 || height == 0) return;
    HDC hdc = GetDC(static_cast<HWND>(hwnd_));
    if (!hdc) return;
    // Windows GDI 32bpp BI_RGB expects BGRA byte order; swizzle R <-> B from PSP RGBA8888.
    static std::vector<uint32_t> bgra;
    const size_t count = static_cast<size_t>(width) * height;
    bgra.resize(count);
    for (size_t i = 0; i < count; ++i) {
        const uint32_t p = rgba_pixels[i];
        bgra[i] = (p & 0xFF00FF00u) | ((p & 0x00FF0000u) >> 16) | ((p & 0x000000FFu) << 16);
    }
    RECT rc{};
    GetClientRect(static_cast<HWND>(hwnd_), &rc);
    const int dst_w = (rc.right > rc.left) ? (rc.right - rc.left) : static_cast<int>(width_);
    const int dst_h = (rc.bottom > rc.top) ? (rc.bottom - rc.top) : static_cast<int>(height_);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(width);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(height); // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(hdc, 0, 0, dst_w, dst_h,
                  0, 0, static_cast<int>(width), static_cast<int>(height),
                  bgra.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(static_cast<HWND>(hwnd_), hdc);
}

} // namespace anypsp

#else

namespace anypsp {

NativeWindow::NativeWindow(uint32_t width, uint32_t height, const std::string&)
    : width_(width), height_(height), open_(false) {}
NativeWindow::~NativeWindow() = default;
bool NativeWindow::pump_events() { return false; }
std::string NativeWindow::take_text() { return {}; }
void NativeWindow::present_rgba(const uint32_t*, uint32_t, uint32_t) {}

} // namespace anypsp

#endif
