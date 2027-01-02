#include "libs/nid/sha1.hpp"
#include "libs/prx/guest_call.hpp"
#include "libs/prx/guest_printf.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// StdioForKernel, as documented by uOFW (iofilemgr/stdio.c). Everything goes through sceIoWrite and sceIoRead, so it
// also reaches the file that a program has put in the console's place.
// ---------------------------------------------------------------------------
int32_t g_stdout_pipe_fd = -1;
int32_t g_stderr_pipe_fd = -1;
uint32_t g_console_column = 0;

/// Calls one of the file functions with a buffer on the program's stack, and puts back the registers.
uint32_t with_stack_buffer(CpuContext* ctx, const char* function, uint32_t fd, char* data, uint32_t size) {
    const auto registers = ctx->r;
    const uint32_t buffer = (registers[29] - size - 16u) & ~15u;
    ctx->r[29] = buffer - 32u;
    ctx->mem->write_block(buffer, data, size);
    const uint32_t result = call_export(ctx, "IoFileMgrForUser", nid::compute_nid(function), {fd, buffer, size});
    ctx->mem->read_block(buffer, data, size);
    ctx->r = registers;
    return result;
}

void write_text(CpuContext* ctx, uint32_t fd, std::string text) {
    constexpr uint32_t kPiece = 128; // as much as the kernel's buffer holds
    for (uint32_t at = 0; at < text.size(); at += kPiece) {
        const uint32_t size = std::min(kPiece, static_cast<uint32_t>(text.size()) - at);
        with_stack_buffer(ctx, "sceIoWrite", fd, text.data() + at, size);
    }
}

/// What the console gets for a character: tabs become spaces and every new line starts with a carriage return.
std::string console_text(char c) {
    if (c == '\t') {
        const uint32_t spaces = 8u - (g_console_column & 7u);
        g_console_column += spaces;
        return std::string(spaces, ' ');
    }
    if (c == '\n') {
        g_console_column = 0;
        return "\r\n";
    }
    if (c >= ' ' && c <= '~') ++g_console_column;
    return std::string(1, c);
}

void put_string(CpuContext* ctx, uint32_t address, uint32_t fd) {
    std::string text;
    for (const char c : address ? read_guest_string<char>(ctx, address) : std::string("<NULL>")) text += console_text(c);
    write_text(ctx, fd, std::move(text));
    ctx->r[2] = 0;
}

void put_character(CpuContext* ctx, uint32_t c, uint32_t fd) {
    write_text(ctx, fd, console_text(static_cast<char>(c)));
    ctx->r[2] = c;
}

void fdputc(CpuContext* ctx) { put_character(ctx, ctx->r[4], ctx->r[5]); }
void fdputs(CpuContext* ctx) { put_string(ctx, ctx->r[4], ctx->r[5]); }
void k_putchar(CpuContext* ctx) { put_character(ctx, ctx->r[4], 1u); }
void k_puts(CpuContext* ctx) { put_string(ctx, ctx->r[4], 1u); }

/// fdprintf(fd, format, ...) keeps tabs, unlike the others.
void fdprintf(CpuContext* ctx) {
    const std::string text = format_guest<char>(ctx, read_guest_string<char>(ctx, ctx->r[5]), GuestVarArgs(ctx, 2));
    std::string shown;
    for (const char c : text) shown += c == '\n' ? std::string("\r\n") : std::string(1, c);
    write_text(ctx, ctx->r[4], std::move(shown));
    ctx->r[2] = static_cast<uint32_t>(text.size());
}

/// The next character of a file, or -1. AnyPSP's console has no input.
int32_t read_character(CpuContext* ctx, uint32_t fd) {
    char c = 0;
    return with_stack_buffer(ctx, "sceIoRead", fd, &c, 1u) == 1u ? static_cast<uint8_t>(c) : -1;
}

/// Reads a line of up to 125 characters without its end. Gives NULL when there is nothing at all.
void read_line(CpuContext* ctx, uint32_t out, uint32_t fd) {
    constexpr size_t kLongest = 125;
    std::string line;
    int32_t c = read_character(ctx, fd);
    for (; c >= 0 && c != '\n' && c != '\r'; c = read_character(ctx, fd)) {
        constexpr int32_t kTakeNext = 0x16, kBackspace = 0x08, kDelete = 0x7F;
        if (c == kBackspace || c == kDelete) {
            if (!line.empty()) line.pop_back();
            continue;
        }
        const bool literal = c == kTakeNext; // whatever follows it
        if (literal) c = read_character(ctx, fd);
        if (c == '\t' && !literal) c = ' ';
        if ((literal || (c >= ' ' && c <= '~')) && line.size() < kLongest) line += static_cast<char>(c);
    }
    ctx->mem->write_block(out, line.c_str(), line.size() + 1u);
    ctx->r[2] = c < 0 && line.empty() ? 0u : out;
}

void fdgetc(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(read_character(ctx, ctx->r[4])); }
void fdgets(CpuContext* ctx) { read_line(ctx, ctx->r[4], ctx->r[5]); }
void k_getchar(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(read_character(ctx, 0u)); }
void k_gets(CpuContext* ctx) { read_line(ctx, ctx->r[4], 0u); }

void sceKernelRegisterStdoutPipe(CpuContext* ctx) {
    g_stdout_pipe_fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceKernelRegisterStderrPipe(CpuContext* ctx) {
    g_stderr_pipe_fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

/// What is printed goes to the console again, no longer to the file from sceKernelStdoutReopen.
template <uint32_t Fd> void reset_console(CpuContext* ctx) {
    (Fd == 1u ? g_stdout_pipe_fd : g_stderr_pipe_fd) = -1;
    const uint32_t result = call_export(ctx, "IoFileMgrForUser", nid::compute_nid("sceIoClose"), {Fd});
    ctx->r[2] = static_cast<int32_t>(result) < 0 ? result : 0u;
}

// ---------------------------------------------------------------------------
// sceAudioRouting_driver (4 APIs -> 4/4 100.0%)
// ---------------------------------------------------------------------------
int32_t g_audio_routing_mode = 0;
int32_t g_audio_routing_vol_mode = 0;

void sceAudioRoutingSetMode(CpuContext* ctx) {
    g_audio_routing_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceAudioRoutingGetMode(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_audio_routing_mode);
}

void sceAudioRoutingSetVolumeMode(CpuContext* ctx) {
    g_audio_routing_vol_mode = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceAudioRoutingGetVolumeMode(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_audio_routing_vol_mode);
}

// ---------------------------------------------------------------------------
// sceGe_driver (17 named APIs; leaves 2 unknown raw-hex NIDs honestly gray)
// ---------------------------------------------------------------------------
bool g_ge_initialized = false;
uint32_t g_ge_edram_size = 0x00200000u; // 2 MB PSP eDRAM
uint32_t g_ge_geom_clock = 0;
uint32_t g_ge_log_handler = 0;
std::array<uint32_t, 64> g_ge_regs{};
std::array<uint32_t, 256> g_ge_cmds{};

void sceGeInit(CpuContext* ctx) {
    g_ge_initialized = true;
    ctx->r[2] = 0;
}

void sceGeEnd(CpuContext* ctx) {
    g_ge_initialized = false;
    ctx->r[2] = 0;
}

void sceGeEdramInit(CpuContext* ctx) {
    g_ge_edram_size = 0x00200000u;
    ctx->r[2] = 0;
}

void sceGeEdramSetSize(CpuContext* ctx) {
    const uint32_t sz = ctx->r[4];
    if (sz == 0x00200000u || sz == 0x00400000u) {
        g_ge_edram_size = sz;
    }
    ctx->r[2] = 0;
}

void sceGeEdramGetHwSize(CpuContext* ctx) {
    ctx->r[2] = g_ge_edram_size;
}

void sceGeEdramSetRefreshParam(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceGeSetGeometryClock(CpuContext* ctx) {
    g_ge_geom_clock = ctx->r[4];
    ctx->r[2] = 0;
}

void sceGeGetReg(CpuContext* ctx) {
    const uint32_t idx = ctx->r[4] & 0x3Fu;
    ctx->r[2] = g_ge_regs[idx];
}

void sceGeSetReg(CpuContext* ctx) {
    const uint32_t idx = ctx->r[4] & 0x3Fu;
    g_ge_regs[idx] = ctx->r[5];
    ctx->r[2] = 0;
}

void sceGeSetCmd(CpuContext* ctx) {
    const uint32_t idx = ctx->r[4] & 0xFFu;
    g_ge_cmds[idx] = ctx->r[5];
    ctx->r[2] = 0;
}

void sceGeSetMtx(CpuContext* ctx) {
    (void)ctx->r[4];
    (void)ctx->r[5];
    ctx->r[2] = 0;
}

void sceGeDecodeListId(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] & 0xFFFFu;
}

void sceGeGetList(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], 0); // PSP_GE_LIST_DONE
    }
    ctx->r[2] = 0;
}

void sceGeRegisterLogHandler(CpuContext* ctx) {
    g_ge_log_handler = ctx->r[4];
    ctx->r[2] = 0;
}

} // namespace

void register_sce_kernel_core_drivers(nid::NidRegistry& reg) {
    reg.register_by_name("StdioForKernel", "puts", &k_puts, true);
    reg.register_by_name("StdioForKernel", "fdprintf", &fdprintf, true);
    reg.register_handler("StdioForKernel", 0xD2B2A2A7u, "fdgetc", &fdgetc, true);
    reg.register_handler("StdioForKernel", 0x4F78930Au, "fdputc", &fdputc, true);
    reg.register_handler("StdioForKernel", 0x11A5127Au, "fdgets", &fdgets, true);
    reg.register_handler("StdioForKernel", 0x36B23B8Bu, "fdputs", &fdputs, true);
    reg.register_handler("StdioForKernel", 0x7E338487u, "getchar", &k_getchar, true);
    reg.register_handler("StdioForKernel", 0xD768752Au, "putchar", &k_putchar, true);
    reg.register_handler("StdioForKernel", 0xBFF7E760u, "gets", &k_gets, true);
    reg.register_handler("StdioForKernel", 0x432D8F5Cu, "sceKernelRegisterStdoutPipe", &sceKernelRegisterStdoutPipe, true);
    reg.register_handler("StdioForKernel", 0x6F797E03u, "sceKernelRegisterStderrPipe", &sceKernelRegisterStderrPipe, true);
    reg.register_handler("StdioForKernel", 0x2D8551ABu, "sceKernelStdoutReset", &reset_console<1>, true);
    reg.register_handler("StdioForKernel", 0x9662BF86u, "sceKernelStderrReset", &reset_console<2>, true);

    // sceAudioRouting_driver (4 APIs)
    reg.register_handler("sceAudioRouting_driver", 0x36FD8AA9u, "sceAudioRoutingSetMode", &sceAudioRoutingSetMode, true);
    reg.register_handler("sceAudioRouting_driver", 0x39240E7Du, "sceAudioRoutingGetMode", &sceAudioRoutingGetMode, true);
    reg.register_handler("sceAudioRouting_driver", 0xBB548475u, "sceAudioRoutingSetVolumeMode", &sceAudioRoutingSetVolumeMode, true);
    reg.register_handler("sceAudioRouting_driver", 0x28235C56u, "sceAudioRoutingGetVolumeMode", &sceAudioRoutingGetVolumeMode, true);

    // sceGe_driver (17 named APIs)
    reg.register_handler("sceGe_driver", 0x71FCD1D6u, "sceGeInit", &sceGeInit, true);
    reg.register_handler("sceGe_driver", 0x9F2C2948u, "sceGeEnd", &sceGeEnd, true);
    reg.register_handler("sceGe_driver", 0x8F185DF7u, "sceGeEdramInit", &sceGeEdramInit, true);
    reg.register_handler("sceGe_driver", 0x5BAA5439u, "sceGeEdramSetSize", &sceGeEdramSetSize, true);
    reg.register_handler("sceGe_driver", 0xC576E897u, "sceGeEdramGetHwSize", &sceGeEdramGetHwSize, true);
    reg.register_handler("sceGe_driver", 0x114E1745u, "sceGeEdramSetRefreshParam", &sceGeEdramSetRefreshParam, true);
    reg.register_handler("sceGe_driver", 0x9DA4A75Fu, "sceGeSetGeometryClock", &sceGeSetGeometryClock, true);
    reg.register_handler("sceGe_driver", 0xB415364Du, "sceGeGetReg", &sceGeGetReg, true);
    reg.register_handler("sceGe_driver", 0x51C8BB60u, "sceGeSetReg", &sceGeSetReg, true);
    reg.register_handler("sceGe_driver", 0x51D44C58u, "sceGeSetCmd", &sceGeSetCmd, true);
    reg.register_handler("sceGe_driver", 0x5A0103E6u, "sceGeSetMtx", &sceGeSetMtx, true);
    reg.register_handler("sceGe_driver", 0x3EFC0D64u, "sceGeDecodeListId", &sceGeDecodeListId, true);
    reg.register_handler("sceGe_driver", 0x67B01D8Eu, "sceGeGetList", &sceGeGetList, true);
    reg.register_handler("sceGe_driver", 0xBAD6E1CAu, "sceGeRegisterLogHandler", &sceGeRegisterLogHandler, true);
}

} // namespace anypsp::prx
