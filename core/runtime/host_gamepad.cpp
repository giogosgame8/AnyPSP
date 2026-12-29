#include "runtime/host_gamepad.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "runtime/dualsense.hpp"

#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <array>
#include <vector>

namespace anypsp {
namespace {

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
        add_right_stick(down, static_cast<float>(state.Gamepad.sThumbRX) / 32767.0f, static_cast<float>(state.Gamepad.sThumbRY) / 32767.0f);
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

struct HostGamepad::Impl {
    Gamepad gamepad;
    DualSense dualsense;
};

HostGamepad::HostGamepad() : impl_(std::make_unique<Impl>()) {}

void HostGamepad::read(HostKeys& down, float& x, float& y) {
    if (!impl_->gamepad.read(down, x, y)) impl_->dualsense.read(down, x, y);
}

} // namespace anypsp

#else

namespace anypsp {

struct HostGamepad::Impl {};
HostGamepad::HostGamepad() = default;
void HostGamepad::read(HostKeys&, float& x, float& y) { x = y = 0.0f; }

} // namespace anypsp

#endif

anypsp::HostGamepad::~HostGamepad() = default;
