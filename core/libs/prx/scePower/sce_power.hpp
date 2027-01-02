#pragma once

#include <cstdint>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

// Default to the original fully charged virtual PSP. Update on the emulation thread.
struct BatteryState {
    bool present = true;
    bool online = true;
    bool charging = false;
    uint32_t capacity_mah = 1200;
    uint32_t remaining_mah = 1200;
    uint32_t minutes = 300;
    uint32_t millivolts = 4150;
    int32_t milliamps = 0;
    int32_t temperature = 28;
    uint32_t cycles = 10;
    uint32_t charging_status = 0;
    bool usb_capable = true;
    bool usb_source = false;
};

void set_battery_state(BatteryState state);
uint32_t battery_percent();
bool battery_charging();
void reset_power_idle_timer();
/// A restart of the PSP, which ends the program.
void restart_console(CpuContext* ctx);

/// Clock of the PLL. The graphics chip and the memory run at a fixed part of it.
float pll_clock_mhz();

} // namespace anypsp::prx
