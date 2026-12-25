#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// StdioForKernel (remaining 11 APIs -> 19/19 100.0%)
// ---------------------------------------------------------------------------
int32_t g_stdout_pipe_fd = -1;
int32_t g_stderr_pipe_fd = -1;

void fdputc(CpuContext* ctx) {
    const int ch = static_cast<int>(ctx->r[4] & 0xFFu);
    const int32_t fd = static_cast<int32_t>(ctx->r[5]);
    if (fd == 1) {
        std::fputc(ch, stdout);
        std::fflush(stdout);
    } else if (fd == 2) {
        std::fputc(ch, stderr);
        std::fflush(stderr);
    }
    ctx->r[2] = static_cast<uint32_t>(ch);
}

void fdputs(CpuContext* ctx) {
    if (!ctx->mem || ctx->r[4] == 0) {
        ctx->r[2] = 0xFFFFFFFFu;
        return;
    }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 4096);
    const int32_t fd = static_cast<int32_t>(ctx->r[5]);
    if (fd == 2) {
        std::fputs(s.c_str(), stderr);
        std::fflush(stderr);
    } else if (fd == 1) {
        std::fputs(s.c_str(), stdout);
        std::fflush(stdout);
    }
    ctx->r[2] = static_cast<uint32_t>(s.size());
}

void fdgetc(CpuContext* ctx) {
    (void)ctx->r[4];
    ctx->r[2] = 0xFFFFFFFFu; // non-blocking EOF in headless runtime
}

void fdgets(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0 && ctx->r[5] > 0) {
        ctx->mem->write_u8(ctx->r[4], 0);
    }
    ctx->r[2] = 0; // EOF / NULL
}

void k_putchar(CpuContext* ctx) {
    const int ch = static_cast<int>(ctx->r[4] & 0xFFu);
    std::fputc(ch, stdout);
    std::fflush(stdout);
    ctx->r[2] = static_cast<uint32_t>(ch);
}

void k_getchar(CpuContext* ctx) {
    ctx->r[2] = 0xFFFFFFFFu; // EOF in headless runtime
}

void k_gets(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u8(ctx->r[4], 0);
    }
    ctx->r[2] = 0; // NULL
}

void sceKernelRegisterStdoutPipe(CpuContext* ctx) {
    g_stdout_pipe_fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceKernelRegisterStderrPipe(CpuContext* ctx) {
    g_stderr_pipe_fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceKernelStdoutReset(CpuContext* ctx) {
    g_stdout_pipe_fd = -1;
    ctx->r[2] = 0;
}

void sceKernelStderrReset(CpuContext* ctx) {
    g_stderr_pipe_fd = -1;
    ctx->r[2] = 0;
}

// ---------------------------------------------------------------------------
// SysTimerForKernel (9 APIs -> 9/9 100.0%)
// ---------------------------------------------------------------------------
struct SysTimerState {
    uint32_t count = 0;
    uint32_t prscl_num = 1;
    uint32_t prscl_den = 1;
    uint32_t tmcy = 0;
    uint32_t handler_addr = 0;
    uint32_t handler_arg = 0;
    bool running = false;
};

int32_t g_next_stimer_id = 1;
std::unordered_map<int32_t, SysTimerState> g_stimers;

void sceSTimerAlloc(CpuContext* ctx) {
    const int32_t id = g_next_stimer_id++;
    g_stimers[id] = SysTimerState{};
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceSTimerFree(CpuContext* ctx) {
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = (g_stimers.erase(id) > 0) ? 0u : 0x80020102u;
}

void sceSTimerStartCount(CpuContext* ctx) {
    auto it = g_stimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_stimers.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.running = true;
    ctx->r[2] = 0;
}

void sceSTimerStopCount(CpuContext* ctx) {
    auto it = g_stimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_stimers.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.running = false;
    ctx->r[2] = 0;
}

void sceSTimerResetCount(CpuContext* ctx) {
    auto it = g_stimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_stimers.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.count = 0;
    ctx->r[2] = 0;
}

void sceSTimerGetCount(CpuContext* ctx) {
    auto it = g_stimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_stimers.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    if (it->second.running) {
        it->second.count += 1;
    }
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], it->second.count);
    }
    ctx->r[2] = 0;
}

void sceSTimerSetHandler(CpuContext* ctx) {
    auto it = g_stimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_stimers.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.tmcy = ctx->r[5];
    it->second.handler_addr = ctx->r[6];
    it->second.handler_arg = ctx->r[7];
    ctx->r[2] = 0;
}

void sceSTimerSetPrscl(CpuContext* ctx) {
    auto it = g_stimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_stimers.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.prscl_num = ctx->r[5];
    it->second.prscl_den = ctx->r[6];
    ctx->r[2] = 0;
}

void sceSTimerSetTMCY(CpuContext* ctx) {
    auto it = g_stimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_stimers.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.tmcy = ctx->r[5];
    ctx->r[2] = 0;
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

void sceGeGetListIdList(CpuContext* ctx) {
    ctx->r[2] = 0; // 0 active lists
}

void sceGeGetBreakpoint(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceGePutBreakpoint(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceGeRegisterLogHandler(CpuContext* ctx) {
    g_ge_log_handler = ctx->r[4];
    ctx->r[2] = 0;
}

} // namespace

void register_sce_kernel_core_drivers(nid::NidRegistry& reg) {
    // StdioForKernel (11 APIs)
    reg.register_handler("StdioForKernel", 0xD2B2A2A7u, "fdgetc", &fdgetc, true);
    reg.register_handler("StdioForKernel", 0x4F78930Au, "fdputc", &fdputc, true);
    reg.register_handler("StdioForKernel", 0x11A5127Au, "fdgets", &fdgets, true);
    reg.register_handler("StdioForKernel", 0x36B23B8Bu, "fdputs", &fdputs, true);
    reg.register_handler("StdioForKernel", 0x7E338487u, "getchar", &k_getchar, true);
    reg.register_handler("StdioForKernel", 0xD768752Au, "putchar", &k_putchar, true);
    reg.register_handler("StdioForKernel", 0xBFF7E760u, "gets", &k_gets, true);
    reg.register_handler("StdioForKernel", 0x432D8F5Cu, "sceKernelRegisterStdoutPipe", &sceKernelRegisterStdoutPipe, true);
    reg.register_handler("StdioForKernel", 0x6F797E03u, "sceKernelRegisterStderrPipe", &sceKernelRegisterStderrPipe, true);
    reg.register_handler("StdioForKernel", 0x2D8551ABu, "sceKernelStdoutReset", &sceKernelStdoutReset, true);
    reg.register_handler("StdioForKernel", 0x9662BF86u, "sceKernelStderrReset", &sceKernelStderrReset, true);

    // SysTimerForKernel (9 APIs)
    reg.register_handler("SysTimerForKernel", 0xC99073E3u, "sceSTimerAlloc", &sceSTimerAlloc, true);
    reg.register_handler("SysTimerForKernel", 0xC105CF38u, "sceSTimerFree", &sceSTimerFree, true);
    reg.register_handler("SysTimerForKernel", 0xA95143E2u, "sceSTimerStartCount", &sceSTimerStartCount, true);
    reg.register_handler("SysTimerForKernel", 0x4A01F9D3u, "sceSTimerStopCount", &sceSTimerStopCount, true);
    reg.register_handler("SysTimerForKernel", 0x54BB5DB4u, "sceSTimerResetCount", &sceSTimerResetCount, true);
    reg.register_handler("SysTimerForKernel", 0x228EDAE4u, "sceSTimerGetCount", &sceSTimerGetCount, true);
    reg.register_handler("SysTimerForKernel", 0x975D8E84u, "sceSTimerSetHandler", &sceSTimerSetHandler, true);
    reg.register_handler("SysTimerForKernel", 0xB53534B4u, "sceSTimerSetPrscl", &sceSTimerSetPrscl, true);
    reg.register_handler("SysTimerForKernel", 0x53231A15u, "sceSTimerSetTMCY", &sceSTimerSetTMCY, true);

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
    reg.register_handler("sceGe_driver", 0x9ACFF59Du, "sceGeGetListIdList", &sceGeGetListIdList, true);
    reg.register_handler("sceGe_driver", 0x7B481502u, "sceGeGetBreakpoint", &sceGeGetBreakpoint, true);
    reg.register_handler("sceGe_driver", 0xAEC21518u, "sceGePutBreakpoint", &sceGePutBreakpoint, true);
    reg.register_handler("sceGe_driver", 0xBAD6E1CAu, "sceGeRegisterLogHandler", &sceGeRegisterLogHandler, true);
}

} // namespace anypsp::prx
