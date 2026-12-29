#pragma once

#include <cstdint>

namespace anypsp::prx {

// Standard PSP controller button bitmask constants
constexpr uint32_t PSP_CTRL_SELECT = 0x000001u;
constexpr uint32_t PSP_CTRL_START = 0x000008u;
constexpr uint32_t PSP_CTRL_UP = 0x000010u;
constexpr uint32_t PSP_CTRL_RIGHT = 0x000020u;
constexpr uint32_t PSP_CTRL_DOWN = 0x000040u;
constexpr uint32_t PSP_CTRL_LEFT = 0x000080u;
constexpr uint32_t PSP_CTRL_LTRIGGER = 0x000100u;
constexpr uint32_t PSP_CTRL_RTRIGGER = 0x000200u;
constexpr uint32_t PSP_CTRL_TRIANGLE = 0x001000u;
constexpr uint32_t PSP_CTRL_CIRCLE = 0x002000u;
constexpr uint32_t PSP_CTRL_CROSS = 0x004000u;
constexpr uint32_t PSP_CTRL_SQUARE = 0x008000u;
constexpr uint32_t PSP_CTRL_HOME = 0x010000u;

void set_ctrl_state(uint32_t buttons, uint8_t lx = 128, uint8_t ly = 128);
uint32_t get_ctrl_buttons();

} // namespace anypsp::prx
