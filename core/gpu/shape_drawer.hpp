#pragma once

#include "gpu/pixel_pipeline.hpp"
#include "gpu/texture_check.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace anypsp::gpu {

/// Draws shapes on a graphics card, which keeps its own copy of video memory. All offsets are from
/// the start of video memory.
class ShapeDrawer {
public:
    static constexpr uint32_t kVramSize = 0x200000;
    static constexpr uint32_t kMostScale = 8;

    /// Where to show a picture, and where it is in video memory. Strides in bytes, the format as in FRAMEBUFPIXFORMAT.
    struct WindowPlace {
        void* window = nullptr; // the system's handle
        int32_t window_width = 0, window_height = 0;
        int32_t x = 0, y = 0, width = 0, height = 0; // of the picture inside of it
    };
    struct Picture {
        uint32_t start = 0, stride = 0, format = 3, width = 0, height = 0;
        bool operator==(const Picture&) const = default;
    };

    /// What the user wants to look better than on a PSP. clear_textures, shaded_corners, shadows and glow change
    /// what is drawn, the others what is shown.
    struct Look {
        bool smooth_edges = false;   ///< mixes the pixels at the steps of slanted lines
        uint32_t crispness = 0;      ///< in percent: more contrast between neighbors
        uint32_t clear_textures = 1; ///< most looks for a pixel at textures that go into the distance, up to 16
        uint32_t shaded_corners = 0; ///< in percent: darker where things in a 3D scene meet and less light gets
        uint32_t enlarged_width = 0, enlarged_height = 0; ///< smaller pictures get this size, by looking for lines in them
        uint32_t shadows = 0;        ///< in percent: of the things in a 3D scene, where the program has a light like the sun
        uint32_t glow = 0;           ///< in percent: light around the bright places of a 3D scene
        bool operator==(const Look&) const = default;
    };

    virtual ~ShapeDrawer() = default;

    /// Draws shapes that share one target in guest memory. The parts of `vram` that others have
    /// changed go to the card first. False when it could not draw, with nothing changed.
    virtual bool draw(const Shape* shapes, size_t count, uint32_t depth_width, const uint8_t* vram) = 0;
    /// Brings the pixels drawn into this range from the card to `vram`.
    virtual void read_back(uint32_t start, uint32_t end, uint8_t* vram) = 0;
    /// A texture from something that was drawn, `format` 0 to 3 as for pictures. The card makes it without
    /// waiting. nullptr when nothing was drawn there, or when `vram` has it already.
    virtual std::shared_ptr<const MipLevel> copy_texture(const Picture& picture, const uint8_t* vram) = 0;
    /// Gives all textures of the card that are still in use to the CPU.
    virtual void read_textures() = 0;
    /// Compares the textures on the card with those of the CPU. Waits for the card.
    virtual TextureCheck check_textures() = 0;
    /// Is something on the card that `vram` does not have yet?
    virtual bool has_news(uint32_t start = 0, uint32_t end = kVramSize) const = 0;
    /// Somebody else may have written to video memory.
    virtual void memory_changed(uint32_t start = 0, uint32_t end = kVramSize) = 0;
    /// Draws `scale` x `scale` places inside each pixel from now on. Programs still see one of them.
    /// With `smooth` the card also remembers colors that 16 bits are too few for. Returns the scale that
    /// there is memory for, or 0.
    virtual uint32_t set_quality(uint32_t scale, bool smooth, uint8_t* vram) = 0;
    /// For everything that is drawn, shown or read as a picture from now on.
    virtual void set_look(const Look& look) = 0;
    /// Reads a picture with all the places, as RGBA, scale * width pixels in a row, or enlarged as the look says.
    virtual bool read_picture(const Picture& picture, const uint8_t* vram, std::vector<uint32_t>& out, uint32_t* width = nullptr) = 0;
    /// Shows a picture in a window without a detour through the CPU: the one in video memory, or
    /// `pixels` as RGBA in its size.
    virtual bool show_picture(const WindowPlace& place, const Picture& picture, const uint32_t* pixels, const uint8_t* vram) = 0;
};

/// A drawer for this computer, or nullptr with the reason. Its compiled shaders are kept in the file `shaders`, if it has a name:
/// compiling them takes seconds.
std::unique_ptr<ShapeDrawer> make_shape_drawer(std::string& problem, const std::filesystem::path& shaders = {});

} // namespace anypsp::gpu
