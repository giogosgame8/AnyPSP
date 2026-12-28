#pragma once

#include "gpu/ge_backend.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace anypsp::gpu {

/// Where a CALL continues after its RET.
struct GeReturn {
    uint32_t pc = 0;
    uint32_t offset_addr = 0;
};

/// What a CALL made through a SIGNAL keeps until the matching return signal.
struct GeSignalFrame {
    uint32_t pc = 0;
    uint32_t base_addr = 0;
    uint32_t offset_addr = 0;
    std::vector<GeReturn> call_stack;
};

struct GeParserState {
    uint32_t base_addr = 0;
    uint32_t offset_addr = 0;
    uint32_t vaddr = 0;
    uint32_t vertex_type = 0;
    uint32_t iaddr = 0;
    uint32_t commands_executed = 0;
    bool finished = false;
    uint32_t next_pc = 0;
    uint32_t finish_token = 0;     // low 16 bits of the last FINISH
    bool stop_at_signals = false;  // return at signals meant for the CPU instead of ignoring them
    bool signaled = false;         // stopped at such a signal, described by `cpu_signal`
    uint32_t cpu_signal = 0;       // payload of that SIGNAL: behavior << 16 | value
    bool skip_finish = false;      // a SYNC signal turns the next FINISH into a no-op
    bool bounding_box_visible = true; // result of the last BOUNDINGBOX, for BJUMP
    GeCommand signal; // last SIGNAL, still waiting for its END operand
    std::vector<GeReturn> call_stack;         // CALL; the GE remembers two levels
    std::vector<GeSignalFrame> signal_stack;  // calls through SIGNAL, kept by the driver
    uint32_t max_signal_calls = 32;

    // Texture state for mip level 0, accumulated from GE texture commands.
    bool texture_map_enable = false;
    uint32_t tex_addr = 0;      // TEXADDR0 merged with the TEXBUFWIDTH0 high address bits
    uint32_t tex_buf_width = 0; // TEXBUFWIDTH0 bits 0-15 (pixels per row)
    uint32_t tex_size = 0;      // TEXSIZE0 raw: log2(width) | log2(height) << 8
    uint32_t tex_format = 0;    // TEXFORMAT bits 0-3
    uint32_t clut_addr = 0;     // CLUTADDR merged with the CLUTADDRUPPER high address bits
    uint32_t clut_format = 0;   // CLUTFORMAT raw
    uint32_t clut_shift = 0;    // CLUTFORMAT bits 2-6 (texel index right shift)
    uint32_t clut_mask = 0;     // CLUTFORMAT bits 8-15 (texel index mask after shift)
    uint32_t clut_start_index = 0; // (CLUTFORMAT bits 16-20) << 4: first palette index
};

/// True when `pc` is the stall address, ignoring cached/uncached mirror bits.
bool reached_stall(uint32_t pc, uint32_t stall_addr);

/// Continue a list using the registers and call stack saved at the previous stall or signal.
void resume_ge_display_list(
    GeParserState& state, uint32_t stall_addr,
    const std::function<uint32_t(uint32_t)>& read_u32,
    GeBackend& backend, uint32_t max_commands = 65536);

/// Parses a GE display list from guest memory via a read_u32 callback.
GeParserState parse_ge_display_list(
    uint32_t start_addr,
    uint32_t stall_addr,
    const std::function<uint32_t(uint32_t)>& read_u32,
    GeBackend& backend,
    uint32_t max_commands = 65536);

} // namespace anypsp::gpu
