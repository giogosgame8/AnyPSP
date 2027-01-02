#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// DmacManForKernel (22 APIs -> 22/22 100.0%)
// ---------------------------------------------------------------------------
struct DmaOp {
    int32_t channel = -1;
    uint32_t src = 0;
    uint32_t dst = 0;
    uint32_t size = 0;
    uint32_t callback = 0;
    uint32_t callback_arg = 0;
    bool queued = false;
    bool is_memcpy = false;
};

int32_t g_next_dma_op = 1;
std::unordered_map<int32_t, DmaOp> g_dma_ops;
std::array<bool, 16> g_dma_ch_reserved{};
bool g_dma_debug_mode = false;
uint32_t g_dma_ddr_flush_cb = 0;

void sceKernelDmaOpAlloc(CpuContext* ctx) {
    const int32_t id = g_next_dma_op++;
    g_dma_ops[id] = DmaOp{};
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDmaOpFree(CpuContext* ctx) {
    ctx->r[2] = (g_dma_ops.erase(static_cast<int32_t>(ctx->r[4])) > 0) ? 0u : 0x80020102u;
}

void sceKernelDmaOpQuit(CpuContext* ctx) {
    g_dma_ops.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}

void sceKernelDmaOpAssign(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_dma_ops.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.channel = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}

void sceKernelDmaOpAssignMultiple(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_dma_ops.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.channel = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}

void sceKernelDmaOpSetupMemcpy(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_dma_ops.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.dst = ctx->r[5];
    it->second.src = ctx->r[6];
    it->second.size = ctx->r[7];
    it->second.is_memcpy = true;
    ctx->r[2] = 0;
}

void sceKernelDmaOpSetupNormal(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_dma_ops.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.src = ctx->r[5];
    it->second.dst = ctx->r[6];
    it->second.size = ctx->r[7];
    it->second.is_memcpy = false;
    ctx->r[2] = 0;
}

void sceKernelDmaOpSetupLink(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = (it != g_dma_ops.end()) ? 0u : 0x80020102u;
}

void sceKernelDmaOpFreeLink(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceKernelDmaOpConcatenate(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceKernelDmaOpLLIConcatenate(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceKernelDmaOpSetCallback(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_dma_ops.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    it->second.callback = ctx->r[5];
    it->second.callback_arg = ctx->r[6];
    ctx->r[2] = 0;
}

void sceKernelDmaOpEnQueue(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_dma_ops.end()) {
        ctx->r[2] = 0x80020102u;
        return;
    }
    if (it->second.is_memcpy && ctx->mem && it->second.size > 0) {
        const uint32_t len = it->second.size;
        std::vector<uint8_t> buf(len);
        ctx->mem->read_block(it->second.src, buf.data(), len);
        ctx->mem->write_block(it->second.dst, buf.data(), len);
    }
    it->second.queued = false; // completed synchronously
    ctx->r[2] = 0;
}

void sceKernelDmaOpDeQueue(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_dma_ops.end()) it->second.queued = false;
    ctx->r[2] = 0;
}

void sceKernelDmaOpSync(CpuContext* ctx) {
    auto it = g_dma_ops.find(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = (it != g_dma_ops.end()) ? 0u : 0x80020102u;
}

void sceKernelDmaOpAllCancel(CpuContext* ctx) {
    for (auto& kv : g_dma_ops) kv.second.queued = false;
    ctx->r[2] = 0;
}

void sceKernelDmaChReserve(CpuContext* ctx) {
    const int32_t ch = static_cast<int32_t>(ctx->r[4]);
    if (ch >= 0 && ch < static_cast<int32_t>(g_dma_ch_reserved.size())) {
        g_dma_ch_reserved[static_cast<size_t>(ch)] = true;
        ctx->r[2] = static_cast<uint32_t>(ch);
        return;
    }
    ctx->r[2] = 0x80020102u;
}

void sceKernelDmaChExclude(CpuContext* ctx) {
    const int32_t ch = static_cast<int32_t>(ctx->r[4]);
    if (ch >= 0 && ch < static_cast<int32_t>(g_dma_ch_reserved.size())) {
        g_dma_ch_reserved[static_cast<size_t>(ch)] = false;
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = 0x80020102u;
}

void sceKernelDmaRegisterDdrFlush(CpuContext* ctx) {
    g_dma_ddr_flush_cb = ctx->r[4];
    ctx->r[2] = 0;
}

void sceKernelDmaSoftRequest(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceKernelDmaOnDebugMode(CpuContext* ctx) {
    g_dma_debug_mode = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}

void sceKernelDmaExit(CpuContext* ctx) {
    g_dma_ops.clear();
    g_dma_ch_reserved.fill(false);
    ctx->r[2] = 0;
}

// ---------------------------------------------------------------------------
// sceCtrl_driver (11 named APIs)
// ---------------------------------------------------------------------------
uint32_t g_ctrl_idle_cancel_key = 0;
uint32_t g_ctrl_idle_cancel_mask = 0;
uint32_t g_ctrl_special_cb = 0;
uint32_t g_ctrl_drv_mode = 0;
uint32_t g_ctrl_emul_buttons = 0;
uint8_t g_ctrl_emul_lx = 128;
uint8_t g_ctrl_emul_ly = 128;
bool g_ctrl_suspended = false;

void sceCtrlSetSpecialButtonCallback(CpuContext* ctx) {
    g_ctrl_special_cb = ctx->r[4];
    ctx->r[2] = 0;
}

void sceCtrlGetButtonIntercept(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceCtrlSetIdleCancelKey(CpuContext* ctx) {
    g_ctrl_idle_cancel_key = ctx->r[4];
    g_ctrl_idle_cancel_mask = ctx->r[5];
    ctx->r[2] = 0;
}

void sceCtrlGetIdleCancelKey(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], g_ctrl_idle_cancel_key);
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], g_ctrl_idle_cancel_mask);
    }
    ctx->r[2] = 0;
}

void sceCtrlResume(CpuContext* ctx) {
    g_ctrl_suspended = false;
    ctx->r[2] = 0;
}

void sceCtrlSuspend(CpuContext* ctx) {
    g_ctrl_suspended = true;
    ctx->r[2] = 0;
}

void sceCtrlEnd(CpuContext* ctx) {
    g_ctrl_suspended = true;
    ctx->r[2] = 0;
}

void sceCtrlSetPollingMode(CpuContext* ctx) {
    g_ctrl_drv_mode = ctx->r[4];
    ctx->r[2] = 0;
}

void sceCtrlUpdateCableTypeReq(CpuContext* ctx) {
    ctx->r[2] = 0;
}

void sceCtrlSetButtonEmulation(CpuContext* ctx) {
    g_ctrl_emul_buttons = ctx->r[5];
    ctx->r[2] = 0;
}

void sceCtrlSetAnalogEmulation(CpuContext* ctx) {
    g_ctrl_emul_lx = static_cast<uint8_t>(ctx->r[5] & 0xFFu);
    g_ctrl_emul_ly = static_cast<uint8_t>(ctx->r[6] & 0xFFu);
    ctx->r[2] = 0;
}

// ---------------------------------------------------------------------------
// UtilsForKernel (42 real cache, GPIO, PTRIG, SHA1, clock & log APIs)
// ---------------------------------------------------------------------------
uint32_t g_gpi_mask = 0xFFFFFFFFu;
uint32_t g_gpo_val = 0;
uint32_t g_gpo_mask = 0xFFFFFFFFu;
uint32_t g_ptrig_val = 0;
uint32_t g_ptrig_mask = 0xFFFFFFFFu;
uint32_t g_user_log_handler = 0;
uint32_t g_libc_rtc_func = 0;
uint32_t g_rtc_func = 0;
std::unordered_map<uint32_t, std::vector<uint8_t>> g_sha1_streams;

void util_ok(CpuContext* ctx) { ctx->r[2] = 0; }

// Guests see the memory itself and no cache of data, so nothing is ever in it: 0 is what a PSP says about such an address
// (uOFW, sysmem/start.S), also as the tag of an unused line.
void not_in_cache(CpuContext* ctx) { ctx->r[2] = 0; }

// The second cache, which only some hardware has. uOFW checks nothing but this.
void sceKernelL2cacheInvalidateRange(CpuContext* ctx) {
    constexpr uint32_t kNotWholeLines = 0x8002044Cu, kLineMask = 63;
    ctx->r[2] = ((ctx->r[4] | ctx->r[5]) & kLineMask) != 0u ? kNotWholeLines : 0u;
}

// The switches of a machine for developers. Without them a PSP reads 0, as in JPCSP (UtilsForUser).
void sceKernelGetGPI(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelSetGPIMask(CpuContext* ctx) { g_gpi_mask = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelGetGPO(CpuContext* ctx) { ctx->r[2] = g_gpo_val; }
void sceKernelSetGPO(CpuContext* ctx) { g_gpo_val = (g_gpo_val & ~g_gpo_mask) | (ctx->r[4] & g_gpo_mask); ctx->r[2] = 0; }
void sceKernelSetGPOMask(CpuContext* ctx) { g_gpo_mask = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelGetPTRIG(CpuContext* ctx) { ctx->r[2] = g_ptrig_val; }
void sceKernelSetPTRIG(CpuContext* ctx) { g_ptrig_val = (g_ptrig_val & ~g_ptrig_mask) | (ctx->r[4] & g_ptrig_mask); ctx->r[2] = 0; }
void sceKernelSetPTRIGMask(CpuContext* ctx) { g_ptrig_mask = ctx->r[4]; ctx->r[2] = 0; }

void sceKernelUtilsSha1BlockInit(CpuContext* ctx) {
    g_sha1_streams[ctx->r[4]].clear();
    ctx->r[2] = 0;
}

void sceKernelUtilsSha1BlockUpdate(CpuContext* ctx) {
    const uint32_t ctx_addr = ctx->r[4];
    const uint32_t data_addr = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (ctx->mem && data_addr != 0 && len > 0) {
        auto& buf = g_sha1_streams[ctx_addr];
        const size_t old_size = buf.size();
        buf.resize(old_size + len);
        ctx->mem->read_block(data_addr, buf.data() + old_size, len);
    }
    ctx->r[2] = 0;
}

void sceKernelUtilsSha1BlockResult(CpuContext* ctx) {
    const uint32_t ctx_addr = ctx->r[4];
    const uint32_t out_addr = ctx->r[5];
    auto it = g_sha1_streams.find(ctx_addr);
    const std::vector<uint8_t> empty;
    const auto& buf = (it != g_sha1_streams.end()) ? it->second : empty;
    const auto digest = nid::sha1(std::span<const uint8_t>(buf.data(), buf.size()));
    if (ctx->mem && out_addr != 0) {
        ctx->mem->write_block(out_addr, digest.data(), digest.size());
    }
    if (it != g_sha1_streams.end()) g_sha1_streams.erase(it);
    ctx->r[2] = 0;
}

void k_sceKernelLibcGettimeofday(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint64_t usec = host_date_us();
        ctx->mem->write_u32(ctx->r[4] + 0, static_cast<uint32_t>(usec / 1000000));
        ctx->mem->write_u32(ctx->r[4] + 4, static_cast<uint32_t>(usec % 1000000));
    }
    ctx->r[2] = 0;
}

void sceKernelRtcGetTick(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint64_t usec = host_date_us();
        const uint64_t psp_epoch_offset = 62135596800000000ull; // 0001-01-01 -> 1970-01-01
        const uint64_t tick = psp_epoch_offset + usec;
        ctx->mem->write_u32(ctx->r[4] + 0, static_cast<uint32_t>(tick & 0xFFFFFFFFu));
        ctx->mem->write_u32(ctx->r[4] + 4, static_cast<uint32_t>(tick >> 32));
    }
    ctx->r[2] = 0;
}

void sceKernelRegisterUserLogHandler(CpuContext* ctx) {
    g_user_log_handler = ctx->r[4];
    ctx->r[2] = 0;
}

void sceKernelPutUserLog(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const std::string msg = ctx->mem->read_cstr(ctx->r[4], 1024);
        std::fputs(msg.c_str(), stdout);
        std::fflush(stdout);
    }
    ctx->r[2] = 0;
}

void sceKernelRegisterLibcRtcFunc(CpuContext* ctx) { g_libc_rtc_func = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelReleaseLibcRtcFunc(CpuContext* ctx) { g_libc_rtc_func = 0; ctx->r[2] = 0; }
void sceKernelRegisterRtcFunc(CpuContext* ctx) { g_rtc_func = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelReleaseRtcFunc(CpuContext* ctx) { g_rtc_func = 0; ctx->r[2] = 0; }

/// The functions for only one of the caches do what those for both do and check the same (uOFW, sysmem/start.S).
void register_cache_functions(nid::NidRegistry& reg) {
    constexpr uint32_t kWritebackAll = 0x79D1C3FAu, kWritebackInvalidateAll = 0xB435DEC5u, kWritebackRange = 0x3EE30821u,
                       kWritebackInvalidateRange = 0x34B9FA9Eu, kInvalidateRange = 0xBFA98062u;
    struct Same {
        uint32_t nid;
        const char* name;
        uint32_t as;
    };
    constexpr Same kSame[] = {
        {0x3FD3D324u, "sceKernelL1DcacheWritebackAll", kWritebackAll},
        {0xAF3766BBu, "sceKernelL1DcacheWritebackInvalidateAll", kWritebackInvalidateAll},
        {0x004D4DEEu, "sceKernelL1DcacheWritebackRange", kWritebackRange},
        {0x1B0592A3u, "sceKernelL1DcacheWritebackInvalidateRange", kWritebackInvalidateRange},
        {0x157A383Au, "sceKernelL1DcacheInvalidateRange", kInvalidateRange},
        {0x99134C3Fu, "sceKernelL1DcachePurgeRange", kInvalidateRange},
        {0xB83A1E76u, "sceKernelDcachePurgeRange", kInvalidateRange},
        // These have no errors for sizes.
        {0x0939D45Cu, "sceKernelL2cacheWritebackAll", kWritebackAll},
        {0x485E430Au, "sceKernelL2cacheWritebackInvalidateAll", kWritebackInvalidateAll},
        {0x601E43E6u, "sceKernelL2cacheWritebackRange", kWritebackAll},
        {0x7C5DC253u, "sceKernelL2cacheWritebackInvalidateRange", kWritebackInvalidateAll},
    };
    constexpr std::pair<uint32_t, const char*> kQuestions[] = {
        {0x80001C4Cu, "sceKernelDcacheProbe"},        {0x740DF7F0u, "sceKernelL1DcacheProbe"},
        {0x77DFF087u, "sceKernelDcacheProbeRange"},   {0xDBBE9A46u, "sceKernelL1DcacheProbeRange"},
        {0x4FD31C9Du, "sceKernelIcacheProbe"},        {0xF0155BCAu, "sceKernelL1IcacheProbe"},
        {0x16641D70u, "sceKernelDcacheReadTag"},      {0x515B4FAFu, "sceKernelL1DcacheReadTag"},
        {0xFB05FAD0u, "sceKernelIcacheReadTag"},      {0x5C7F2B1Au, "sceKernelL1IcacheReadTag"},
    };
    for (const char* library : {"UtilsForUser", "UtilsForKernel"}) {
        for (const Same& function : kSame) {
            reg.register_handler(library, function.nid, function.name, reg.lookup("UtilsForUser", function.as)->handler, true);
        }
        for (const auto& [nid, name] : kQuestions) reg.register_handler(library, nid, name, &not_in_cache, true);
    }
    reg.register_handler("UtilsForKernel", 0x2F80288Eu, "sceKernelL2cacheProbeRange", &not_in_cache, true);
    reg.register_handler("UtilsForKernel", 0xEC86074Du, "sceKernelL2cacheProbe", &not_in_cache, true);
    reg.register_handler("UtilsForKernel", 0xF192F2ECu, "sceKernelL2cacheInvalidateRange",
                         &sceKernelL2cacheInvalidateRange, true);
    reg.register_handler("UtilsForKernel", 0x80FE032Eu, "sceUtilsKernelDcacheWBinvRange",
                         reg.lookup("UtilsForUser", kWritebackInvalidateRange)->handler, true);
}

} // namespace

void register_sce_dmac_man(nid::NidRegistry& reg) {
    // DmacManForKernel (22 APIs -> 22/22 100.0%)
    reg.register_handler("DmacManForKernel", 0x59615199u, "sceKernelDmaOpAlloc", &sceKernelDmaOpAlloc, true);
    reg.register_handler("DmacManForKernel", 0x745E19EFu, "sceKernelDmaOpFree", &sceKernelDmaOpFree, true);
    reg.register_handler("DmacManForKernel", 0x5AF32783u, "sceKernelDmaOpQuit", &sceKernelDmaOpQuit, true);
    reg.register_handler("DmacManForKernel", 0xF64BAB99u, "sceKernelDmaOpAssign", &sceKernelDmaOpAssign, true);
    reg.register_handler("DmacManForKernel", 0x904110FCu, "sceKernelDmaOpAssignMultiple", &sceKernelDmaOpAssignMultiple, true);
    reg.register_handler("DmacManForKernel", 0x3FAD5844u, "sceKernelDmaOpSetupMemcpy", &sceKernelDmaOpSetupMemcpy, true);
    reg.register_handler("DmacManForKernel", 0xCE467D9Bu, "sceKernelDmaOpSetupNormal", &sceKernelDmaOpSetupNormal, true);
    reg.register_handler("DmacManForKernel", 0x7D21A2EFu, "sceKernelDmaOpSetupLink", &sceKernelDmaOpSetupLink, true);
    reg.register_handler("DmacManForKernel", 0xA893DA2Cu, "sceKernelDmaOpFreeLink", &sceKernelDmaOpFreeLink, true);
    reg.register_handler("DmacManForKernel", 0xE18A93A5u, "sceKernelDmaOpConcatenate", &sceKernelDmaOpConcatenate, true);
    reg.register_handler("DmacManForKernel", 0x1FC036B7u, "sceKernelDmaOpLLIConcatenate", &sceKernelDmaOpLLIConcatenate, true);
    reg.register_handler("DmacManForKernel", 0xD0358BE9u, "sceKernelDmaOpSetCallback", &sceKernelDmaOpSetCallback, true);
    reg.register_handler("DmacManForKernel", 0x3BDEA96Cu, "sceKernelDmaOpEnQueue", &sceKernelDmaOpEnQueue, true);
    reg.register_handler("DmacManForKernel", 0x92700CCDu, "sceKernelDmaOpDeQueue", &sceKernelDmaOpDeQueue, true);
    reg.register_handler("DmacManForKernel", 0xDB286D65u, "sceKernelDmaOpSync", &sceKernelDmaOpSync, true);
    reg.register_handler("DmacManForKernel", 0xA84B084Bu, "sceKernelDmaOpAllCancel", &sceKernelDmaOpAllCancel, true);
    reg.register_handler("DmacManForKernel", 0x2E3BC333u, "sceKernelDmaChReserve", &sceKernelDmaChReserve, true);
    reg.register_handler("DmacManForKernel", 0xD8BC3120u, "sceKernelDmaChExclude", &sceKernelDmaChExclude, true);
    reg.register_handler("DmacManForKernel", 0x32757C57u, "sceKernelDmaRegisterDdrFlush", &sceKernelDmaRegisterDdrFlush, true);
    reg.register_handler("DmacManForKernel", 0x7B9634E1u, "sceKernelDmaSoftRequest", &sceKernelDmaSoftRequest, true);
    reg.register_handler("DmacManForKernel", 0xD3F62265u, "sceKernelDmaOnDebugMode", &sceKernelDmaOnDebugMode, true);
    reg.register_handler("DmacManForKernel", 0x1C46158Au, "sceKernelDmaExit", &sceKernelDmaExit, true);

    // sceCtrl_driver (11 named APIs)
    reg.register_handler("sceCtrl_driver", 0x5C56C779u, "sceCtrlSetSpecialButtonCallback", &sceCtrlSetSpecialButtonCallback, true);
    reg.register_handler("sceCtrl_driver", 0x5E77BC8Au, "sceCtrlGetButtonIntercept", &sceCtrlGetButtonIntercept, true);
    reg.register_handler("sceCtrl_driver", 0xA88E8D22u, "sceCtrlSetIdleCancelKey", &sceCtrlSetIdleCancelKey, true);
    reg.register_handler("sceCtrl_driver", 0xB7CEAED4u, "sceCtrlGetIdleCancelKey", &sceCtrlGetIdleCancelKey, true);
    reg.register_handler("sceCtrl_driver", 0xC245B57Bu, "sceCtrlResume", &sceCtrlResume, true);
    reg.register_handler("sceCtrl_driver", 0xC3F607F3u, "sceCtrlSuspend", &sceCtrlSuspend, true);
    reg.register_handler("sceCtrl_driver", 0xE03956E9u, "sceCtrlEnd", &sceCtrlEnd, true);
    reg.register_handler("sceCtrl_driver", 0x252D3A8Du, "sceCtrlSetPollingMode", &sceCtrlSetPollingMode, true);
    reg.register_handler("sceCtrl_driver", 0x365BE224u, "sceCtrlUpdateCableTypeReq", &sceCtrlUpdateCableTypeReq, true);
    reg.register_handler("sceCtrl_driver", 0x5130DAE3u, "sceCtrlSetButtonEmulation", &sceCtrlSetButtonEmulation, true);
    reg.register_handler("sceCtrl_driver", 0xDB76878Du, "sceCtrlSetAnalogEmulation", &sceCtrlSetAnalogEmulation, true);

    // UtilsForKernel: cache, GPIO, PTRIG, SHA1, clock, logging. What is left with util_ok throws away what the cache holds,
    // or waits for the memory: there is nothing to do.
    register_cache_functions(reg);
    reg.register_handler("UtilsForUser", 0x37FB5C42u, "sceKernelGetGPI", &sceKernelGetGPI, true);
    reg.register_handler("UtilsForKernel", 0x193D4036u, "sceKernelSetGPIMask", &sceKernelSetGPIMask, true);
    reg.register_handler("UtilsForKernel", 0x346F6DA8u, "sceKernelUtilsSha1BlockUpdate", &sceKernelUtilsSha1BlockUpdate, true);
    reg.register_handler("UtilsForKernel", 0x37FB5C42u, "sceKernelGetGPI", &sceKernelGetGPI, true);
    reg.register_handler("UtilsForKernel", 0x585F1C09u, "sceKernelUtilsSha1BlockResult", &sceKernelUtilsSha1BlockResult, true);
    reg.register_handler("UtilsForKernel", 0x6151A7C3u, "sceKernelReleaseLibcRtcFunc", &sceKernelReleaseLibcRtcFunc, true);
    reg.register_handler("UtilsForKernel", 0x6AD345D7u, "sceKernelSetGPO", &sceKernelSetGPO, true);
    reg.register_handler("UtilsForKernel", 0x71EC4271u, "sceKernelLibcGettimeofday", &k_sceKernelLibcGettimeofday, true);
    reg.register_handler("UtilsForKernel", 0x7B7ED3FDu, "sceKernelRegisterLibcRtcFunc", &sceKernelRegisterLibcRtcFunc, true);
    reg.register_handler("UtilsForKernel", 0x864A9D72u, "sceKernelDcacheInvalidateAll", &util_ok, true);
    reg.register_handler("UtilsForKernel", 0x95035FEFu, "sceKernelSetGPOMask", &sceKernelSetGPOMask, true);
    reg.register_handler("UtilsForKernel", 0xF8FCD5BAu, "sceKernelUtilsSha1BlockInit", &sceKernelUtilsSha1BlockInit, true);
    reg.register_handler("UtilsForKernel", 0x136F2419u, "sceKernelSetPTRIGMask", &sceKernelSetPTRIGMask, true);
    reg.register_handler("UtilsForKernel", 0x23A0C5BAu, "sceKernelRegisterRtcFunc", &sceKernelRegisterRtcFunc, true);
    reg.register_handler("UtilsForKernel", 0x39F49610u, "sceKernelGetPTRIG", &sceKernelGetPTRIG, true);
    reg.register_handler("UtilsForKernel", 0x41887EF4u, "sceKernelReleaseRtcFunc", &sceKernelReleaseRtcFunc, true);
    reg.register_handler("UtilsForKernel", 0x43C9A8DBu, "sceKernelL1IcacheInvalidateRange", &sceKernelIcacheInvalidateRange, true);
    reg.register_handler("UtilsForKernel", 0x6231A71Du, "sceKernelSetPTRIG", &sceKernelSetPTRIG, true);
    reg.register_handler("UtilsForKernel", 0x66463BECu, "sceKernelDdrFlush", &util_ok, true);
    reg.register_handler("UtilsForKernel", 0x7333E539u, "sceKernelL1IcacheInvalidateAll", &sceKernelIcacheInvalidateAll, true);
    reg.register_handler("UtilsForKernel", 0x87E81561u, "sceKernelPutUserLog", &sceKernelPutUserLog, true);
    reg.register_handler("UtilsForKernel", 0x92282A47u, "sceKernelRegisterUserLogHandler", &sceKernelRegisterUserLogHandler, true);
    reg.register_handler("UtilsForKernel", 0xAA9AF5CFu, "sceKernelL1DcacheInvalidateAll", &util_ok, true);
    reg.register_handler("UtilsForKernel", 0xAF0C0173u, "sceKernelL2cacheInvalidateAll", &util_ok, true);
    reg.register_handler("UtilsForKernel", 0xAF3616C0u, "sceKernelGetGPO", &sceKernelGetGPO, true);
    reg.register_handler("UtilsForKernel", 0xBDBFCA89u, "sceKernelRtcGetTick", &sceKernelRtcGetTick, true);
}

} // namespace anypsp::prx
