#pragma once

#include "gpu/pixel_pipeline.hpp"

#include <array>
#include <cstdint>

namespace anypsp::gpu {

/// Adds up how long a PSP's graphics chip needs for what it is given. Measured on a PSP by PSPBench
/// (vertices, filling, textures, palettes; https://github.com/SandstoneDev/PSPBench) and by pspautotests
/// (gpu/timing: full-screen pictures, clearing and copies). What nobody measured mostly counts as the
/// cheapest case that was, since a game must not run slower here than on a PSP; the source names the exceptions.
class GeTiming {
public:
    using Registers = std::array<uint32_t, 256>; // last payload of every command

    /// A command of a list, already stored in `regs`. Counts palettes, emptied texture memory and copies.
    void on_command(uint8_t opcode, const Registers& regs);
    /// A shape of the draw that on_vertices() or on_patches() ends.
    void on_shape(const Shape& shape);
    /// `bytes` is the size of one vertex, `address` where they are.
    void on_vertices(const Registers& regs, uint32_t vertex_type, uint32_t bytes, uint32_t count, uint32_t address);
    /// Vertices that are only compared with the edges of the picture. Recordings show that it takes time, the numbers are
    /// those for drawing.
    void on_bounding_box(uint32_t vertex_type, uint32_t bytes, uint32_t count, uint32_t address);
    void on_patches(const Registers& regs, uint32_t patches);

    /// Nanoseconds since the last call, for a PSP that runs at 333 MHz.
    double take();

private:
    void end_draw(double geometry);

    double time_ = 0.0;
    double pixels_ = 0.0;     // of the draw that is not over yet
    double cold_bytes_ = 0.0; // room in the texture memory that was emptied and not filled again
};

} // namespace anypsp::gpu
