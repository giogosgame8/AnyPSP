#pragma once

#include "gpu/ge_backend.hpp"

#include <cstdint>
#include <functional>

namespace anypsp::gpu {

struct GeParserState {
    uint32_t base_addr = 0;
    uint32_t offset_addr = 0;
    uint32_t vaddr = 0;
    uint32_t iaddr = 0;
    uint32_t commands_executed = 0;
    bool finished = false;
};

/// Parses a GE display list from guest memory via a read_u32 callback.
GeParserState parse_ge_display_list(
    uint32_t start_addr,
    uint32_t stall_addr,
    const std::function<uint32_t(uint32_t)>& read_u32,
    GeBackend& backend,
    uint32_t max_commands = 65536);

} // namespace anypsp::gpu
