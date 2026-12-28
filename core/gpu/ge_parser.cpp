#include "gpu/ge_parser.hpp"
#include "gpu/software_rasterizer.hpp"

#include <utility>

#include <vector>

namespace anypsp::gpu {

bool reached_stall(uint32_t pc, uint32_t stall_addr) {
    // Lists are written through the uncached mirror (0x4xxxxxxx) while jump
    // targets only carry 28 address bits, so compare without the mirror bits.
    return stall_addr != 0 && ((pc ^ stall_addr) & 0x0FFFFFFFu) == 0;
}

GeParserState parse_ge_display_list(
    uint32_t start_addr,
    uint32_t stall_addr,
    const std::function<uint32_t(uint32_t)>& read_u32,
    GeBackend& backend,
    uint32_t max_commands) {
    GeParserState state;
    state.next_pc = start_addr;
    resume_ge_display_list(state, stall_addr, read_u32, backend, max_commands);
    return state;
}

void resume_ge_display_list(
    GeParserState& state, uint32_t stall_addr,
    const std::function<uint32_t(uint32_t)>& read_u32,
    GeBackend& backend, uint32_t max_commands) {
    if (state.finished) return;
    uint32_t pc = state.next_pc;
    uint32_t executed = 0;

    while (executed < max_commands) {
        if (reached_stall(pc, stall_addr)) {
            break;
        }
        const uint32_t word = read_u32(pc);
        const uint8_t opcode = static_cast<uint8_t>((word >> 24) & 0xFFu);
        const uint32_t data = word & 0x00FFFFFFu;

        GeCommand cmd{opcode, data, pc};
        backend.on_command(cmd);
        ++state.commands_executed;
        ++executed;
        pc += 4;

        switch (static_cast<GeCmd>(opcode)) {
        case GeCmd::Nop:
            break;
        case GeCmd::Base:
            state.base_addr = (data & 0x000F0000u) << 8;
            break;
        case GeCmd::OffsetAddr:
            state.offset_addr = data << 8;
            break;
        case GeCmd::VertexType:
            state.vertex_type = data;
            break;
        case GeCmd::Vaddr:
            state.vaddr = (state.base_addr | data) + state.offset_addr;
            break;
        case GeCmd::Iaddr:
            state.iaddr = (state.base_addr | data) + state.offset_addr;
            break;
        case GeCmd::Prim: {
            const uint32_t prim_type = (data >> 16) & 0x07u;
            const uint32_t count = data & 0xFFFFu;
            backend.on_prim(prim_type, count, state.vaddr, state.iaddr);
            // The GE moves on to the next vertex/index, so consecutive PRIMs may
            // omit VADDR/IADDR.
            if (const uint32_t index_fmt = (state.vertex_type >> 11) & 3u; index_fmt != 0u) {
                state.iaddr += count << (index_fmt - 1u);
            } else {
                state.vaddr += count * ge_vertex_size(state.vertex_type);
            }
            break;
        }
        case GeCmd::TextureMapEnable:
            state.texture_map_enable = (data & 1u) != 0;
            break;
        case GeCmd::TexAddr0:
            state.tex_addr = (state.tex_addr & 0x0F000000u) | (data & 0x00FFFFF0u);
            break;
        case GeCmd::TexBufWidth0:
            state.tex_buf_width = data & 0xFFFFu;
            state.tex_addr = (state.tex_addr & 0x00FFFFF0u) | ((data << 8) & 0x0F000000u);
            break;
        case GeCmd::ClutAddr:
            state.clut_addr = (state.clut_addr & 0x0F000000u) | (data & 0x00FFFFF0u);
            break;
        case GeCmd::ClutAddrUpper:
            state.clut_addr = (state.clut_addr & 0x00FFFFF0u) | ((data << 8) & 0x0F000000u);
            break;
        case GeCmd::TexSize0:
            state.tex_size = data;
            break;
        case GeCmd::TexFormat:
            state.tex_format = data & 0xFu;
            break;
        case GeCmd::ClutFormat:
            state.clut_format = data;
            state.clut_shift = (data >> 2) & 0x1Fu;
            state.clut_mask = (data >> 8) & 0xFFu;
            state.clut_start_index = ((data >> 16) & 0x1Fu) << 4;
            break;
        case GeCmd::Jump:
            pc = ((state.base_addr | data) + state.offset_addr) & ~3u;
            break;
        case GeCmd::Call:
            state.call_stack.push_back(pc);
            pc = ((state.base_addr | data) + state.offset_addr) & ~3u;
            break;
        case GeCmd::Ret:
            if (!state.call_stack.empty()) {
                pc = state.call_stack.back();
                state.call_stack.pop_back();
            } else {
                state.finished = true;
                state.next_pc = pc;
                return;
            }
            break;
        case GeCmd::Finish:
            backend.on_finish();
            break;
        case GeCmd::Signal:
            state.signal = cmd;
            break;
        case GeCmd::End:
            // END after SIGNAL is the signal's operand, not the end of the list.
            if (state.signal.opcode != 0u && state.signal.addr + 4u == cmd.addr) {
                const uint32_t behavior = (state.signal.data >> 16) & 0xFFu;
                const uint32_t target = (((state.signal.data & 0xFFFFu) << 16) | (data & 0xFFFFu)) & ~3u;
                state.signal = {};
                if (behavior == 0x10u) { // jump
                    pc = target;
                } else if (behavior == 0x11u) { // call
                    state.call_stack.push_back(pc);
                    pc = target;
                } else if (behavior == 0x12u && !state.call_stack.empty()) { // return
                    pc = state.call_stack.back();
                    state.call_stack.pop_back();
                }
                break;
            }
            state.finished = true;
            state.next_pc = pc;
            return;
        default:
            break;
        }
        state.next_pc = pc;
    }
}

} // namespace anypsp::gpu
