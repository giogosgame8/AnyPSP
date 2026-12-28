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

namespace {

constexpr size_t kCallLevels = 2;

void jump_signal_address(GeParserState& state, uint32_t& pc, uint32_t target, bool call) {
    if (call) {
        if (state.signal_stack.size() >= state.max_signal_calls) return;
        state.signal_stack.push_back({pc, state.base_addr, state.offset_addr, std::move(state.call_stack)});
        state.call_stack.clear();
    }
    pc = target & ~3u;
}

/// Carries out the signals the driver handles without telling the program. `end` is the payload
/// of the END after the signal. Returns false for the other signals.
bool run_driver_signal(GeParserState& state, uint32_t& pc, uint32_t end, GeBackend& backend) {
    const uint32_t behavior = (state.signal.data >> 16) & 0xFFu;
    const uint32_t operand = ((state.signal.data & 0xFFFFu) << 16) | (end & 0xFFFFu);
    switch (behavior) {
    case 0x08: // SYNC
        state.skip_finish = true;
        return true;
    case 0x10: // JUMP and CALL: absolute, from the signal, from ORIGIN/OFFSETADDR
    case 0x11:
        jump_signal_address(state, pc, operand, behavior == 0x11u);
        return true;
    case 0x13:
    case 0x14:
        jump_signal_address(state, pc, state.signal.addr + operand, behavior == 0x14u);
        return true;
    case 0x15:
    case 0x16:
        jump_signal_address(state, pc, state.offset_addr + operand, behavior == 0x16u);
        return true;
    case 0x12: // RET
        if (state.signal_stack.empty()) return true;
        pc = state.signal_stack.back().pc;
        state.base_addr = state.signal_stack.back().base_addr;
        state.offset_addr = state.signal_stack.back().offset_addr;
        state.call_stack = std::move(state.signal_stack.back().call_stack);
        state.signal_stack.pop_back();
        backend.on_command({static_cast<uint8_t>(GeCmd::Base), state.base_addr >> 8, state.signal.addr});
        return true;
    case 0xF0: // breakpoints without a debugger
    case 0xFF:
        return true;
    default:
        break;
    }
    // Texture and palette addresses relative to the signal (0x20-0x27, 0x30) or to ORIGIN (0x28-0x2F, 0x38).
    const bool clut = behavior == 0x30u || behavior == 0x38u;
    if (!clut && (behavior < 0x20u || behavior > 0x2Fu)) return false;
    const uint32_t address = operand + (behavior & 8u ? state.offset_addr : state.signal.addr);
    const uint32_t level = clut ? 0u : behavior & 7u;
    const auto low = static_cast<uint8_t>(clut ? 0xB0u : 0xA0u + level);
    const auto high = static_cast<uint8_t>(clut ? 0xB1u : 0xA8u + level);
    const uint32_t upper_bits = (address >> 8) & 0x000F0000u;
    const uint32_t width = !clut && level == 0u ? state.tex_buf_width : 0u;
    backend.on_command({low, address & 0x00FFFFF0u, state.signal.addr});
    if (clut) {
        backend.on_command({high, upper_bits, state.signal.addr});
        state.clut_addr = address & 0x0FFFFFF0u;
    } else if (level == 0u) {
        backend.on_command({high, upper_bits | width, state.signal.addr});
        state.tex_addr = address & 0x0FFFFFF0u;
    }
    return true;
}

} // namespace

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
    state.signaled = false;
    uint32_t pc = state.next_pc;
    uint32_t executed = 0;
    // The GE moves on to the next vertex or index, so consecutive commands may omit VADDR/IADDR.
    const auto skip_vertices = [&state](uint32_t count) {
        if (const uint32_t index_fmt = (state.vertex_type >> 11) & 3u; index_fmt != 0u) {
            state.iaddr += count << (index_fmt - 1u);
        } else {
            state.vaddr += count * ge_vertex_size(state.vertex_type);
        }
    };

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
        case GeCmd::Origin:
            state.offset_addr = cmd.addr & 0x0FFFFFFFu;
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
            skip_vertices(count);
            break;
        }
        case GeCmd::Bezier:
        case GeCmd::Spline:
            backend.on_curve(static_cast<GeCmd>(opcode) == GeCmd::Spline, data, state.vaddr, state.iaddr);
            skip_vertices((data & 0xFFu) * ((data >> 8) & 0xFFu));
            break;
        case GeCmd::BoundingBox:
            state.bounding_box_visible = backend.on_bounding_box(data & 0xFFFFu, state.vaddr, state.iaddr);
            skip_vertices(data & 0xFFFFu);
            break;
        case GeCmd::BoundingJump:
            if (!state.bounding_box_visible) pc = ((state.base_addr | data) + state.offset_addr) & ~3u;
            break;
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
            // Deeper calls are not taken.
            if (state.call_stack.size() >= kCallLevels) break;
            state.call_stack.push_back({pc, state.offset_addr});
            pc = ((state.base_addr | data) + state.offset_addr) & ~3u;
            break;
        case GeCmd::Ret:
            if (!state.call_stack.empty()) {
                pc = state.call_stack.back().pc;
                state.offset_addr = state.call_stack.back().offset_addr;
                state.call_stack.pop_back();
            }
            break;
        case GeCmd::Finish:
            state.finish_token = data & 0xFFFFu;
            if (!state.skip_finish) backend.on_finish();
            break;
        case GeCmd::Signal:
            state.signal = cmd;
            break;
        case GeCmd::End:
            // END after SIGNAL is the signal's operand, not the end of the list.
            if (state.signal.opcode != 0u && state.signal.addr + 4u == cmd.addr) {
                const bool handled = run_driver_signal(state, pc, data, backend);
                state.cpu_signal = state.signal.data;
                state.signal = {};
                if (handled || !state.stop_at_signals) break;
                state.signaled = true;
                state.next_pc = pc;
                return;
            }
            if (state.skip_finish) {
                state.skip_finish = false;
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
