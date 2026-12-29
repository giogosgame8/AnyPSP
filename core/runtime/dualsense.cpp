#include "runtime/dualsense.hpp"

#include <algorithm>
#include <array>

namespace anypsp {

bool read_dualsense_report(std::span<const uint8_t> report, HostKeys& down, float& x, float& y) {
    // USB sends 64 bytes. Bluetooth has 78, which start with 0x01 and a short form until a program asks for more.
    constexpr size_t kUsbSize = 64, kBluetoothSize = 78;
    size_t stick = 0, buttons = 0;
    if (report.size() == kUsbSize && report[0] == 0x01) {
        stick = 1;
        buttons = 8;
    } else if (report.size() == kBluetoothSize && report[0] == 0x01) {
        stick = 1;
        buttons = 5;
    } else if (report.size() == kBluetoothSize && report[0] == 0x31) {
        stick = 2;
        buttons = 9;
    } else {
        return false;
    }
    constexpr float kMiddle = 127.5f;
    const auto position = [&](size_t at) { return (static_cast<float>(report[at]) - kMiddle) / kMiddle; };
    x = position(stick);
    y = -position(stick + 1);
    add_right_stick(down, position(stick + 2), -position(stick + 3));

    // The directions are one number, clockwise from up; 8 is none.
    const uint32_t direction = report[buttons] & 15u;
    if (direction == 7u || direction <= 1u) down.set(kPadUp);
    if (direction >= 1u && direction <= 3u) down.set(kPadRight);
    if (direction >= 3u && direction <= 5u) down.set(kPadDown);
    if (direction >= 5u && direction <= 7u) down.set(kPadLeft);
    // Square, Cross, Circle, Triangle, L1, R1, L2, R2, Create, Options, L3, R3
    static constexpr std::array<HostKey, 12> kButtons = {kPadX,  kPadA,  kPadB,    kPadY,     kPadLB, kPadRB,
                                                         kPadLT, kPadRT, kPadBack, kPadStart, kPadLS, kPadRS};
    const uint32_t held = (report[buttons] >> 4) | (uint32_t{report[buttons + 1]} << 4);
    for (size_t i = 0; i < kButtons.size(); ++i) {
        if (held >> i & 1u) down.set(kButtons[i]);
    }
    return true;
}

} // namespace anypsp
