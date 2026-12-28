#pragma once

#include "gpu/ge_backend.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace anypsp::gpu {

struct GeParserState {
    uint32_t base_addr = 0;
    uint32_t offset_addr = 0;
    uint32_t vaddr = 0;
    uint32_t vertex_type = 0;
    uint32_t iaddr = 0;
    uint32_t commands_executed = 0;
    bool finished = false;
    uint32_t next_pc = 0;
    GeCommand signal; // last SIGNAL, still waiting for its END operand
    std::vector<uint32_t> call_stack;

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

/// Continue a list using the registers and call stack saved at the previous stall.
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
