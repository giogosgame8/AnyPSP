#pragma once

#include "gpu/pixel_pipeline.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace anypsp::gpu {

/// Draws shapes on a graphics card, which keeps its own copy of video memory. All offsets are from
/// the start of video memory.
class ShapeDrawer {
public:
    static constexpr uint32_t kVramSize = 0x200000;

    virtual ~ShapeDrawer() = default;

    /// Draws shapes that share one target in guest memory. The parts of `vram` that others have
    /// changed go to the card first. False when it could not draw, with nothing changed.
    virtual bool draw(const Shape* shapes, size_t count, uint32_t depth_width, const uint8_t* vram) = 0;
    /// Brings the pixels drawn into this range from the card to `vram`.
    virtual void read_back(uint32_t start, uint32_t end, uint8_t* vram) = 0;
    /// Is something on the card that `vram` does not have yet?
    virtual bool has_news() const = 0;
    /// Somebody else may have written to video memory.
    virtual void memory_changed() = 0;
};

/// A drawer for this computer, or nullptr with the reason.
std::unique_ptr<ShapeDrawer> make_shape_drawer(std::string& problem);

} // namespace anypsp::gpu
