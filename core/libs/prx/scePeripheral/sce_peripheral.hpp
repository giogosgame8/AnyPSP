#pragma once

#include <cstdint>

namespace anypsp::prx {

// Sample supplied by the host input backend on the emulation thread.
struct RemoteSample {
    bool headphones = false;
    bool microphone = false;
    bool remote = false;
    uint32_t cable_type = 0;
    uint32_t keys = 0;
};

void set_remote_sample(RemoteSample sample);

} // namespace anypsp::prx
