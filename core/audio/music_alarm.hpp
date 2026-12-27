#pragma once

#include <cstdint>
#include <unordered_map>

namespace anypsp::audio {

// Logical state for MusicAlarmTime accessors. Widget rendering is handled
// separately and is not modeled by these accessors.
struct MusicAlarmTimeState {
    uint16_t hour = 0;
    uint16_t minute = 0;
    bool enabled = false;
};

using MusicAlarmTimeStates = std::unordered_map<uint32_t, MusicAlarmTimeState>;

} // namespace anypsp::audio
