#pragma once

#include "runtime/host_settings.hpp"

#include <memory>

namespace anypsp {

/// The first gamepad that is connected: one that Windows knows through XInput, or a DualSense. Without Windows there
/// is none.
class HostGamepad {
public:
    HostGamepad();
    ~HostGamepad();
    HostGamepad(const HostGamepad&) = delete;
    HostGamepad& operator=(const HostGamepad&) = delete;

    /// Adds the buttons that are held to `down`. `x` and `y` are the left stick, -1 to 1 with up and right positive.
    void read(HostKeys& down, float& x, float& y);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace anypsp
