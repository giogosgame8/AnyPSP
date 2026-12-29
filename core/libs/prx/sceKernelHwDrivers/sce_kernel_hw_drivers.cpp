#include "libs/prx/guest_printf.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <fstream>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// sceGpio_driver (20/20 -> 100.0%)
// ---------------------------------------------------------------------------
uint32_t g_gpio_port = 0;
uint32_t g_gpio_intr_enable = 0;
uint32_t g_gpio_intr_acquired = 0;
uint32_t g_gpio_capture_port = 0;
uint32_t g_gpio_capture_enabled = 0;
bool g_gpio_suspended = false;
std::array<uint32_t, 32> g_gpio_port_mode{};
std::array<uint32_t, 32> g_gpio_intr_mode{};

void sceGpioInit(CpuContext* ctx) { g_gpio_suspended = false; ctx->r[2] = 0; }
void sceGpioEnd(CpuContext* ctx) { g_gpio_port = 0; g_gpio_intr_enable = 0; ctx->r[2] = 0; }
void sceGpioSuspend(CpuContext* ctx) { g_gpio_suspended = true; ctx->r[2] = 0; }
void sceGpioResume(CpuContext* ctx) { g_gpio_suspended = false; ctx->r[2] = 0; }
void sceGpioPortRead(CpuContext* ctx) { ctx->r[2] = g_gpio_port; }
void sceGpioPortSet(CpuContext* ctx) { g_gpio_port |= ctx->r[4]; ctx->r[2] = 0; }
void sceGpioPortClear(CpuContext* ctx) { g_gpio_port &= ~ctx->r[4]; ctx->r[2] = 0; }
void sceGpioPortInvert(CpuContext* ctx) { g_gpio_port ^= ctx->r[4]; ctx->r[2] = 0; }
void sceGpioSetPortMode(CpuContext* ctx) {
    const uint32_t p = ctx->r[4] & 31u;
    g_gpio_port_mode[p] = ctx->r[5];
    ctx->r[2] = 0;
}
void sceGpioGetPortMode(CpuContext* ctx) { ctx->r[2] = g_gpio_port_mode[ctx->r[4] & 31u]; }
void sceGpioSetIntrMode(CpuContext* ctx) {
    const uint32_t p = ctx->r[4] & 31u;
    g_gpio_intr_mode[p] = ctx->r[5];
    ctx->r[2] = 0;
}
void sceGpioGetIntrMode(CpuContext* ctx) { ctx->r[2] = g_gpio_intr_mode[ctx->r[4] & 31u]; }
void sceGpioAcquireIntr(CpuContext* ctx) { g_gpio_intr_acquired |= (1u << (ctx->r[4] & 31u)); ctx->r[2] = 0; }
void sceGpioEnableIntr(CpuContext* ctx) { g_gpio_intr_enable |= (1u << (ctx->r[4] & 31u)); ctx->r[2] = 0; }
void sceGpioDisableIntr(CpuContext* ctx) { g_gpio_intr_enable &= ~(1u << (ctx->r[4] & 31u)); ctx->r[2] = 0; }
void sceGpioQueryIntr(CpuContext* ctx) { ctx->r[2] = (g_gpio_intr_enable >> (ctx->r[4] & 31u)) & 1u; }
void sceGpioSetCapturePort(CpuContext* ctx) { g_gpio_capture_port = ctx->r[4]; ctx->r[2] = 0; }
void sceGpioGetCapturePort(CpuContext* ctx) { ctx->r[2] = g_gpio_capture_port; }
void sceGpioEnableTimerCapture(CpuContext* ctx) { g_gpio_capture_enabled |= (1u << (ctx->r[4] & 31u)); ctx->r[2] = 0; }
void sceGpioDisableTimerCapture(CpuContext* ctx) { g_gpio_capture_enabled &= ~(1u << (ctx->r[4] & 31u)); ctx->r[2] = 0; }

// ---------------------------------------------------------------------------
// sceClockgen_driver (12/12 -> 100.0%)
// ---------------------------------------------------------------------------
uint32_t g_clkgen_audio_freq = 44100;
bool g_clkgen_audio_en = true;
bool g_clkgen_lepton_en = false;
uint32_t g_clkgen_proto = 0;
uint32_t g_clkgen_spread = 0;
std::array<uint8_t, 8> g_clkgen_regs{};

void sceClockgenInit(CpuContext* ctx) { g_clkgen_audio_en = true; ctx->r[2] = 0; }
void sceClockgenEnd(CpuContext* ctx) { g_clkgen_audio_en = false; ctx->r[2] = 0; }
void sceClockgenSetup(CpuContext* ctx) { ctx->r[2] = 0; }
void sceClockgenGetRevision(CpuContext* ctx) { ctx->r[2] = 1; }
void sceClockgenAudioClkSetFreq(CpuContext* ctx) { g_clkgen_audio_freq = ctx->r[4]; ctx->r[2] = 0; }
void sceClockgenAudioClkEnable(CpuContext* ctx) { g_clkgen_audio_en = true; ctx->r[2] = 0; }
void sceClockgenAudioClkDisable(CpuContext* ctx) { g_clkgen_audio_en = false; ctx->r[2] = 0; }
void sceClockgenLeptonClkEnable(CpuContext* ctx) { g_clkgen_lepton_en = true; ctx->r[2] = 0; }
void sceClockgenLeptonClkDisable(CpuContext* ctx) { g_clkgen_lepton_en = false; ctx->r[2] = 0; }
void sceClockgenGetRegValue(CpuContext* ctx) { ctx->r[2] = g_clkgen_regs[ctx->r[4] & 7u]; }
void sceClockgenSetProtocol(CpuContext* ctx) { g_clkgen_proto = ctx->r[4]; ctx->r[2] = 0; }
void sceClockgenSetSpectrumSpreading(CpuContext* ctx) { g_clkgen_spread = ctx->r[4]; ctx->r[2] = 0; }

// ---------------------------------------------------------------------------
// Uart4ForKernel (10/10 -> 100.0%)
// ---------------------------------------------------------------------------
uint32_t g_uart4_bps = 115200;

void sceKernelUart4Init(CpuContext* ctx) { g_uart4_bps = 115200; ctx->r[2] = 0; }
void sceKernelUart4End(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelUartStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelUart4SetBps(CpuContext* ctx) { g_uart4_bps = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelUart4SendChar(CpuContext* ctx) {
    std::fputc(static_cast<int>(ctx->r[4] & 0xFFu), stdout);
    std::fflush(stdout);
    ctx->r[2] = 0;
}
void sceKernelUart4PostChar(CpuContext* ctx) { sceKernelUart4SendChar(ctx); }
void sceKernelUart4SendCharFix(CpuContext* ctx) { sceKernelUart4SendChar(ctx); }
void sceKernelUart4SendBytes(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0 && ctx->r[5] > 0) {
        const uint32_t n = std::min<uint32_t>(ctx->r[5], 4096u);
        std::vector<uint8_t> buf(n);
        ctx->mem->read_block(ctx->r[4], buf.data(), n);
        std::fwrite(buf.data(), 1, n, stdout);
        std::fflush(stdout);
    }
    ctx->r[2] = 0;
}
void sceKernelUart4SendBytesFix(CpuContext* ctx) { sceKernelUart4SendBytes(ctx); }
void sceKernelUart4ReceiveBytesFix(CpuContext* ctx) { ctx->r[2] = 0; }

// ---------------------------------------------------------------------------
// KDebugForKernel (30 unique named APIs)
// ---------------------------------------------------------------------------
uint64_t g_dipsw = 0;
bool g_debug_echo = false;
uint32_t g_kprintf_handler = 0;
uint32_t g_debug_write_handler = 0;
uint32_t g_debug_read_handler = 0;
uint32_t g_debug_putchar_handler = 0;
uint32_t g_assert_handler = 0;
uint32_t g_sm1_ops = 0;
uint32_t g_deci2p_ops = 0;

void sceKernelDipsw(CpuContext* ctx) {
    const uint32_t bit = ctx->r[4] & 63u;
    ctx->r[2] = static_cast<uint32_t>((g_dipsw >> bit) & 1ull);
}
void sceKernelDipswSet(CpuContext* ctx) { g_dipsw |= (1ull << (ctx->r[4] & 63u)); ctx->r[2] = 0; }
void sceKernelDipswClear(CpuContext* ctx) { g_dipsw &= ~(1ull << (ctx->r[4] & 63u)); ctx->r[2] = 0; }
void sceKernelDipswLow32(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_dipsw & 0xFFFFFFFFull); }
void sceKernelDipswHigh32(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_dipsw >> 32); }
void sceKernelDipswAll(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_dipsw & 0xFFFFFFFFull);
    ctx->r[3] = static_cast<uint32_t>(g_dipsw >> 32);
}
void sceKernelDipswCpTime(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDebugEcho(CpuContext* ctx) { ctx->r[2] = g_debug_echo ? 1u : 0u; }
void sceKernelDebugEchoSet(CpuContext* ctx) { g_debug_echo = (ctx->r[4] != 0); ctx->r[2] = 0; }
void sceKernelDebugWrite(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0 && ctx->r[6] > 0) {
        const uint32_t n = std::min<uint32_t>(ctx->r[6], 4096u);
        std::vector<uint8_t> buf(n);
        ctx->mem->read_block(ctx->r[5], buf.data(), n);
        std::fwrite(buf.data(), 1, n, stdout);
        std::fflush(stdout);
        ctx->r[2] = n;
        return;
    }
    ctx->r[2] = 0;
}
void sceKernelDebugRead(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelRegisterDebugWrite(CpuContext* ctx) { g_debug_write_handler = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelRegisterDebugRead(CpuContext* ctx) { g_debug_read_handler = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelRegisterDebugPutchar(CpuContext* ctx) { g_debug_putchar_handler = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelRegisterDebugPutcharByBootloader(CpuContext* ctx) { g_debug_putchar_handler = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelGetDebugPutchar(CpuContext* ctx) { ctx->r[2] = g_debug_putchar_handler; }
void sceKernelRegisterKprintfHandler(CpuContext* ctx) { g_kprintf_handler = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelRegisterAssertHandler(CpuContext* ctx) { g_assert_handler = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelAssert(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelCheckDebugHandler(CpuContext* ctx) { ctx->r[2] = (g_debug_write_handler != 0) ? 1u : 0u; }
void sceKernelSm1RegisterOperations(CpuContext* ctx) { g_sm1_ops = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelSm1ReferOperations(CpuContext* ctx) { ctx->r[2] = g_sm1_ops; }
void sceKernelDeci2pRegisterOperations(CpuContext* ctx) { g_deci2p_ops = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelDeci2pReferOperations(CpuContext* ctx) { ctx->r[2] = g_deci2p_ops; }
void sceKernelIsToolMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelIsDevelopmentToolMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelIsUMDMode(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelIsDVDMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelAcceptMbogoSig(CpuContext* ctx) { ctx->r[2] = 0; }
/// Text for the developer, which belongs to the output of a test program.
void Kprintf(CpuContext* ctx) {
    ctx->r[2] = 0;
    if (!ctx->mem || ctx->r[4] == 0) return;
    const std::string text = format_guest<char>(ctx, ctx->mem->read_cstr(ctx->r[4], 1024), GuestVarArgs(ctx, 1));
    std::fputs(text.c_str(), stdout);
    std::fflush(stdout);
    if (const char* path = std::getenv("ANYPSP_TEST_OUTPUT")) {
        std::ofstream(path, std::ios::binary | std::ios::app) << text;
    }
}

// ---------------------------------------------------------------------------
// sceIdStorage_driver (19/19 -> 100.0%)
// ---------------------------------------------------------------------------
constexpr uint32_t kLeafSize = 512;
constexpr uint32_t kMaxLeaves = 1024;
bool g_ids_formatted = true;
bool g_ids_dirty = false;
std::unordered_map<uint16_t, std::array<uint8_t, kLeafSize>> g_ids_leaves;

void sceIdStorageInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIdStorageEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIdStorageSuspend(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIdStorageResume(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIdStorageGetLeafSize(CpuContext* ctx) { ctx->r[2] = kLeafSize; }
void sceIdStorageIsFormatted(CpuContext* ctx) { ctx->r[2] = g_ids_formatted ? 1u : 0u; }
void sceIdStorageIsReadOnly(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIdStorageIsDirty(CpuContext* ctx) { ctx->r[2] = g_ids_dirty ? 1u : 0u; }
void sceIdStorageFormat(CpuContext* ctx) { g_ids_leaves.clear(); g_ids_formatted = true; g_ids_dirty = false; ctx->r[2] = 0; }
void sceIdStorageUnformat(CpuContext* ctx) { g_ids_leaves.clear(); g_ids_formatted = false; g_ids_dirty = false; ctx->r[2] = 0; }
void sceIdStorageFlush(CpuContext* ctx) { g_ids_dirty = false; ctx->r[2] = 0; }
void sceIdStorageGetFreeLeaves(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(kMaxLeaves - std::min<size_t>(g_ids_leaves.size(), kMaxLeaves));
}
void sceIdStorageCreateLeaf(CpuContext* ctx) {
    const uint16_t key = static_cast<uint16_t>(ctx->r[4] & 0xFFFFu);
    if (g_ids_leaves.count(key) == 0) {
        g_ids_leaves[key] = std::array<uint8_t, kLeafSize>{};
        g_ids_dirty = true;
    }
    ctx->r[2] = 0;
}
void sceIdStorageCreateAtomicLeaves(CpuContext* ctx) {
    const uint32_t ptr = ctx->r[4];
    const uint32_t count = std::min<uint32_t>(ctx->r[5], 64u);
    if (ctx->mem && ptr != 0) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint16_t key = ctx->mem->read_u16(ptr + i * 2u);
            if (g_ids_leaves.count(key) == 0) g_ids_leaves[key] = std::array<uint8_t, kLeafSize>{};
        }
        g_ids_dirty = true;
    }
    ctx->r[2] = 0;
}
void sceIdStorageDeleteLeaf(CpuContext* ctx) {
    const uint16_t key = static_cast<uint16_t>(ctx->r[4] & 0xFFFFu);
    if (g_ids_leaves.erase(key) > 0) g_ids_dirty = true;
    ctx->r[2] = 0;
}
void sceIdStorageReadLeaf(CpuContext* ctx) {
    const uint16_t key = static_cast<uint16_t>(ctx->r[4] & 0xFFFFu);
    auto it = g_ids_leaves.find(key);
    if (it == g_ids_leaves.end()) {
        ctx->r[2] = 0x80000025u; // key not found
        return;
    }
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->write_block(ctx->r[5], it->second.data(), kLeafSize);
    }
    ctx->r[2] = 0;
}
// sceIdStorageLookup(id, offset, buffer, size): a part of one leaf.
void sceIdStorageLookup(CpuContext* ctx) {
    constexpr uint32_t kErrNotFound = 0x80000025u, kErrBadSize = 0x80000104u;
    const auto it = g_ids_leaves.find(static_cast<uint16_t>(ctx->r[4]));
    const uint32_t offset = ctx->r[5], size = ctx->r[7];
    constexpr uint32_t kMacLeaf = 0x44; // begins with the address that the system information shows
    if (it == g_ids_leaves.end() && ctx->r[4] == kMacLeaf && offset == 0u && size == sizeof(adhoc::Mac)) {
        adhoc::write_mac(*ctx->mem, ctx->r[6], adhoc::local_mac());
        ctx->r[2] = 0;
    } else if (it == g_ids_leaves.end()) {
        ctx->r[2] = kErrNotFound;
    } else if (offset > kLeafSize || size > kLeafSize - offset) {
        ctx->r[2] = kErrBadSize;
    } else {
        ctx->mem->write_block(ctx->r[6], it->second.data() + offset, size);
        ctx->r[2] = 0;
    }
}
void sceIdStorageWriteLeaf(CpuContext* ctx) {
    const uint16_t key = static_cast<uint16_t>(ctx->r[4] & 0xFFFFu);
    auto& leaf = g_ids_leaves[key];
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->read_block(ctx->r[5], leaf.data(), kLeafSize);
    }
    g_ids_dirty = true;
    ctx->r[2] = 0;
}
void sceIdStorageUpdate(CpuContext* ctx) { sceIdStorageWriteLeaf(ctx); }
void sceIdStorageEnumId(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0 && ctx->r[5] > 0) {
        uint32_t written = 0;
        for (const auto& kv : g_ids_leaves) {
            if (written >= ctx->r[5]) break;
            ctx->mem->write_u16(ctx->r[4] + written * 2u, kv.first);
            ++written;
        }
        ctx->r[2] = written;
        return;
    }
    ctx->r[2] = static_cast<uint32_t>(g_ids_leaves.size());
}

// ---------------------------------------------------------------------------
// LoadCoreForKernel (46/46 -> 100.0%)
// ---------------------------------------------------------------------------
struct LoadedMod {
    int32_t uid = 0;
    std::string name;
    uint32_t base_addr = 0x08900000u;
    uint32_t gp = 0;
};

int32_t g_next_lc_uid = 1;
std::unordered_map<int32_t, LoadedMod> g_lc_mods;
int32_t g_lc_boot_cb_level = 0;
int32_t g_lc_mode = 0;

void lc_ok(CpuContext* ctx) { ctx->r[2] = 0; }
// uofw loadcore.c: sceKernelLoadCoreLock/Unlock wrap loadCoreCpuSuspendIntr/
// loadCoreCpuResumeIntr around the resident-library operations. AnyPSP runs no
// guest interrupts, so the CPU interrupt state is modelled with the same
// convention as the InterruptManager handlers in sce_kernel_wave_c.cpp:
// suspend returns the previous state (1 = enabled) and clears it, unlock
// restores the state handed back by lock. Deviation: the state is load-core
// local and not shared with the InterruptManagerForKernel interrupt state.
uint32_t g_lc_intr_state = 1;
void sceKernelLoadCoreLock(CpuContext* ctx) {
    const uint32_t prev = g_lc_intr_state;
    g_lc_intr_state = 0;
    ctx->r[2] = prev;
}
// sceKernelLoadCoreUnlock is void in uofw; r[2] is still set to keep the
// handler convention uniform (guests ignore it for void calls).
void sceKernelLoadCoreUnlock(CpuContext* ctx) {
    g_lc_intr_state = ctx->r[4];
    ctx->r[2] = 0;
}
// uofw loadcore.c: sceKernelQueryLoadCoreCB returns &g_loadCore, the static
// load-core control block (registered libraries/modules, unlinked stub libs,
// syscall table). AnyPSP loads no guest modules, so the control block is
// modelled as a dedicated zeroed guest region: an all-zero g_loadCore means
// "nothing registered, no pending links, no syscall table". The region
// follows kUsersysLibWorkAddr (0x08FF1000) in sce_kernel_wave_c.cpp and
// kGameInfoAddress (0x08FF0000) in sce_vsh_hw.cpp.
constexpr uint32_t kLoadCoreCbAddr = 0x08FF2000u;
void sceKernelQueryLoadCoreCB(CpuContext* ctx) { ctx->r[2] = kLoadCoreCbAddr; }
void sceKernelAllocModule(CpuContext* ctx) {
    const int32_t uid = g_next_lc_uid++;
    g_lc_mods[uid] = LoadedMod{uid, "module_" + std::to_string(uid), 0x08900000u, 0};
    ctx->r[2] = static_cast<uint32_t>(uid);
}
void sceKernelCreateModule(CpuContext* ctx) { sceKernelAllocModule(ctx); }
void sceKernelCreateAssignModule(CpuContext* ctx) { sceKernelAllocModule(ctx); }
void sceKernelFreeModule(CpuContext* ctx) { g_lc_mods.erase(static_cast<int32_t>(ctx->r[4])); ctx->r[2] = 0; }
void sceKernelDeleteModule(CpuContext* ctx) { sceKernelFreeModule(ctx); }
void sceKernelReleaseModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelModuleCount(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_lc_mods.size()); }
void sceKernelGetModuleIdListForKernel(CpuContext* ctx) {
    const uint32_t buf = ctx->r[4];
    const uint32_t max_bytes = ctx->r[5];
    const uint32_t count_ptr = ctx->r[6];
    uint32_t written = 0;
    const uint32_t max_ids = max_bytes / 4u;
    if (ctx->mem && buf != 0) {
        for (const auto& kv : g_lc_mods) {
            if (written >= max_ids) break;
            ctx->mem->write_u32(buf + written * 4u, static_cast<uint32_t>(kv.first));
            ++written;
        }
    }
    if (ctx->mem && count_ptr != 0) ctx->mem->write_u32(count_ptr, static_cast<uint32_t>(g_lc_mods.size()));
    ctx->r[2] = 0;
}
void sceKernelGetModuleList(CpuContext* ctx) { sceKernelGetModuleIdListForKernel(ctx); }
void sceKernelGetModuleListWithAlloc(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelFindModuleByUID(CpuContext* ctx) {
    ctx->r[2] = g_lc_mods.count(static_cast<int32_t>(ctx->r[4])) ? ctx->r[4] : 0u;
}
void sceKernelModuleFromUID(CpuContext* ctx) { sceKernelFindModuleByUID(ctx); }
void sceKernelGetModuleFromUID(CpuContext* ctx) { sceKernelFindModuleByUID(ctx); }
void sceKernelFindModuleByName(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const std::string target = ctx->mem->read_cstr(ctx->r[4], 64);
        for (const auto& kv : g_lc_mods) {
            if (kv.second.name == target) {
                ctx->r[2] = static_cast<uint32_t>(kv.first);
                return;
            }
        }
    }
    ctx->r[2] = 0;
}
void sceKernelFindModuleByAddress(CpuContext* ctx) {
    const uint32_t addr = ctx->r[4];
    for (const auto& kv : g_lc_mods) {
        if (addr >= kv.second.base_addr) {
            ctx->r[2] = static_cast<uint32_t>(kv.first);
            return;
        }
    }
    ctx->r[2] = 0;
}
void sceKernelGetModuleGPByAddressForKernel(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelSetBootCallbackLevel(CpuContext* ctx) { g_lc_boot_cb_level = static_cast<int32_t>(ctx->r[4]); ctx->r[2] = 0; }
void sceKernelLoadCoreMode(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_lc_mode); }
void sceKernelCanReleaseLibrary(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelSegmentChecksum(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_kernel_hw_drivers(nid::NidRegistry& reg) {
    // sceGpio_driver (20/20)
    reg.register_handler("sceGpio_driver", 0x103C3EB2u, "sceGpioPortClear", &sceGpioPortClear, true);
    reg.register_handler("sceGpio_driver", 0x17DAA8C2u, "sceGpioSuspend", &sceGpioSuspend, true);
    reg.register_handler("sceGpio_driver", 0x2CDC8EDCu, "sceGpioDisableTimerCapture", &sceGpioDisableTimerCapture, true);
    reg.register_handler("sceGpio_driver", 0x310F0CCFu, "sceGpioPortSet", &sceGpioPortSet, true);
    reg.register_handler("sceGpio_driver", 0x317D9D2Cu, "sceGpioSetPortMode", &sceGpioSetPortMode, true);
    reg.register_handler("sceGpio_driver", 0x31F34AE6u, "sceGpioQueryIntr", &sceGpioQueryIntr, true);
    reg.register_handler("sceGpio_driver", 0x37C8DADCu, "sceGpioSetIntrMode", &sceGpioSetIntrMode, true);
    reg.register_handler("sceGpio_driver", 0x4250D44Au, "sceGpioPortRead", &sceGpioPortRead, true);
    reg.register_handler("sceGpio_driver", 0x4A992B24u, "sceGpioEnd", &sceGpioEnd, true);
    reg.register_handler("sceGpio_driver", 0x5691CEFAu, "sceGpioEnableTimerCapture", &sceGpioEnableTimerCapture, true);
    reg.register_handler("sceGpio_driver", 0x64CD4536u, "sceGpioResume", &sceGpioResume, true);
    reg.register_handler("sceGpio_driver", 0x6B38B826u, "sceGpioSetCapturePort", &sceGpioSetCapturePort, true);
    reg.register_handler("sceGpio_driver", 0x785206CDu, "sceGpioEnableIntr", &sceGpioEnableIntr, true);
    reg.register_handler("sceGpio_driver", 0x95135905u, "sceGpioPortInvert", &sceGpioPortInvert, true);
    reg.register_handler("sceGpio_driver", 0x95D7F3B8u, "sceGpioDisableIntr", &sceGpioDisableIntr, true);
    reg.register_handler("sceGpio_driver", 0xBE77D1D0u, "sceGpioAcquireIntr", &sceGpioAcquireIntr, true);
    reg.register_handler("sceGpio_driver", 0xC6928224u, "sceGpioGetCapturePort", &sceGpioGetCapturePort, true);
    reg.register_handler("sceGpio_driver", 0xCA8BE2EAu, "sceGpioGetPortMode", &sceGpioGetPortMode, true);
    reg.register_handler("sceGpio_driver", 0xEABDB328u, "sceGpioInit", &sceGpioInit, true);
    reg.register_handler("sceGpio_driver", 0xF856CE46u, "sceGpioGetIntrMode", &sceGpioGetIntrMode, true);

    // sceClockgen_driver (12/12)
    reg.register_handler("sceClockgen_driver", 0x176833E1u, "sceClockgenSetup", &sceClockgenSetup, true);
    reg.register_handler("sceClockgen_driver", 0x29160F5Du, "sceClockgenInit", &sceClockgenInit, true);
    reg.register_handler("sceClockgen_driver", 0x32C8CA86u, "sceClockgenGetRevision", &sceClockgenGetRevision, true);
    reg.register_handler("sceClockgen_driver", 0x36F9B49Du, "sceClockgenEnd", &sceClockgenEnd, true);
    reg.register_handler("sceClockgen_driver", 0x4EB657D5u, "sceClockgenAudioClkSetFreq", &sceClockgenAudioClkSetFreq, true);
    reg.register_handler("sceClockgen_driver", 0x5F8328FDu, "sceClockgenAudioClkEnable", &sceClockgenAudioClkEnable, true);
    reg.register_handler("sceClockgen_driver", 0x7FF82F6Fu, "sceClockgenLeptonClkEnable", &sceClockgenLeptonClkEnable, true);
    reg.register_handler("sceClockgen_driver", 0xB9716D48u, "sceClockgenGetRegValue", &sceClockgenGetRegValue, true);
    reg.register_handler("sceClockgen_driver", 0xB9FE99D1u, "sceClockgenAudioClkDisable", &sceClockgenAudioClkDisable, true);
    reg.register_handler("sceClockgen_driver", 0xC6D4C843u, "sceClockgenSetProtocol", &sceClockgenSetProtocol, true);
    reg.register_handler("sceClockgen_driver", 0xC9AF3102u, "sceClockgenSetSpectrumSpreading", &sceClockgenSetSpectrumSpreading, true);
    reg.register_handler("sceClockgen_driver", 0xDBE5F283u, "sceClockgenLeptonClkDisable", &sceClockgenLeptonClkDisable, true);

    // Uart4ForKernel (10/10)
    reg.register_handler("Uart4ForKernel", 0x2518C2F3u, "sceKernelUart4SendBytesFix", &sceKernelUart4SendBytesFix, true);
    reg.register_handler("Uart4ForKernel", 0x2FD96F62u, "sceKernelUart4ReceiveBytesFix", &sceKernelUart4ReceiveBytesFix, true);
    reg.register_handler("Uart4ForKernel", 0x393E7F51u, "sceKernelUartStart", &sceKernelUartStart, true);
    reg.register_handler("Uart4ForKernel", 0x4E9CBD00u, "sceKernelUart4End", &sceKernelUart4End, true);
    reg.register_handler("Uart4ForKernel", 0x69BCBEF1u, "sceKernelUart4SendCharFix", &sceKernelUart4SendCharFix, true);
    reg.register_handler("Uart4ForKernel", 0xA68555F7u, "sceKernelUart4SetBps", &sceKernelUart4SetBps, true);
    reg.register_handler("Uart4ForKernel", 0xC0BE3133u, "sceKernelUart4SendChar", &sceKernelUart4SendChar, true);
    reg.register_handler("Uart4ForKernel", 0xC703109Fu, "sceKernelUart4PostChar", &sceKernelUart4PostChar, true);
    reg.register_handler("Uart4ForKernel", 0xD00E3D06u, "sceKernelUart4Init", &sceKernelUart4Init, true);
    reg.register_handler("Uart4ForKernel", 0xD91079E3u, "sceKernelUart4SendBytes", &sceKernelUart4SendBytes, true);

    // KDebugForKernel (30 unique named APIs)
    reg.register_handler("KDebugForKernel", 0x24C32559u, "sceKernelDipsw", &sceKernelDipsw, true);
    reg.register_handler("KDebugForKernel", 0x2FF4E9F9u, "sceKernelAssert", &sceKernelAssert, true);
    reg.register_handler("KDebugForKernel", 0x333DCEC7u, "sceKernelSm1RegisterOperations", &sceKernelSm1RegisterOperations, true);
    reg.register_handler("KDebugForKernel", 0x5282DD5Eu, "sceKernelDipswSet", &sceKernelDipswSet, true);
    reg.register_handler("KDebugForKernel", 0x5CE9838Bu, "sceKernelDebugWrite", &sceKernelDebugWrite, true);
    reg.register_handler("KDebugForKernel", 0x66253C4Eu, "sceKernelRegisterDebugWrite", &sceKernelRegisterDebugWrite, true);
    reg.register_handler("KDebugForKernel", 0x7CEB2C09u, "sceKernelRegisterKprintfHandler", &sceKernelRegisterKprintfHandler, true);
    reg.register_handler("KDebugForKernel", 0x7D1C74F0u, "sceKernelDebugEchoSet", &sceKernelDebugEchoSet, true);
    reg.register_handler("KDebugForKernel", 0x84F370BCu, "Kprintf", &Kprintf, true);
    reg.register_handler("KDebugForKernel", 0x9B868276u, "sceKernelGetDebugPutchar", &sceKernelGetDebugPutchar, true);
    reg.register_handler("KDebugForKernel", 0x9F8703E4u, "sceKernelDipswCpTime", &sceKernelDipswCpTime, true);
    reg.register_handler("KDebugForKernel", 0xA126F497u, "sceKernelDeci2pRegisterOperations", &sceKernelDeci2pRegisterOperations, true);
    reg.register_handler("KDebugForKernel", 0xB9C643C9u, "sceKernelDebugEcho", &sceKernelDebugEcho, true);
    reg.register_handler("KDebugForKernel", 0xD636B827u, "sceKernelDipswAll", &sceKernelDipswAll, true);
    reg.register_handler("KDebugForKernel", 0xDBB5597Fu, "sceKernelDebugRead", &sceKernelDebugRead, true);
    reg.register_handler("KDebugForKernel", 0xE146606Du, "sceKernelRegisterDebugPutchar", &sceKernelRegisterDebugPutchar, true);
    reg.register_handler("KDebugForKernel", 0xE6554FDAu, "sceKernelRegisterDebugRead", &sceKernelRegisterDebugRead, true);
    reg.register_handler("KDebugForKernel", 0xE7A3874Du, "sceKernelRegisterAssertHandler", &sceKernelRegisterAssertHandler, true);
    reg.register_handler("KDebugForKernel", 0xE892D9A1u, "sceKernelSm1ReferOperations", &sceKernelSm1ReferOperations, true);
    reg.register_handler("KDebugForKernel", 0x23906FB2u, "sceKernelDipswHigh32", &sceKernelDipswHigh32, true);
    reg.register_handler("KDebugForKernel", 0x428A8DA3u, "sceKernelIsToolMode", &sceKernelIsToolMode, true);
    reg.register_handler("KDebugForKernel", 0x72E6B3B8u, "sceKernelIsUMDMode", &sceKernelIsUMDMode, true);
    reg.register_handler("KDebugForKernel", 0x8B041DFBu, "sceKernelRegisterDebugPutcharByBootloader", &sceKernelRegisterDebugPutcharByBootloader, true);
    reg.register_handler("KDebugForKernel", 0xA216AE06u, "sceKernelIsDVDMode", &sceKernelIsDVDMode, true);
    reg.register_handler("KDebugForKernel", 0xA2983280u, "sceKernelCheckDebugHandler", &sceKernelCheckDebugHandler, true);
    reg.register_handler("KDebugForKernel", 0xAFB8FC80u, "sceKernelDipswLow32", &sceKernelDipswLow32, true);
    reg.register_handler("KDebugForKernel", 0xB7251823u, "sceKernelDeci2pReferOperations", &sceKernelDeci2pReferOperations, true);
    reg.register_handler("KDebugForKernel", 0xCD8423A2u, "sceKernelAcceptMbogoSig", &sceKernelAcceptMbogoSig, true);
    reg.register_handler("KDebugForKernel", 0xEE75658Du, "sceKernelDipswClear", &sceKernelDipswClear, true);
    reg.register_handler("KDebugForKernel", 0xFFD2F2B9u, "sceKernelIsDevelopmentToolMode", &sceKernelIsDevelopmentToolMode, true);

    // sceIdStorage_driver (19/19)
    reg.register_handler("sceIdStorage_driver", 0x08A471A6u, "sceIdStorageCreateLeaf", &sceIdStorageCreateLeaf, true);
    reg.register_by_name("sceIdStorage_driver", "sceIdStorageLookup", &sceIdStorageLookup, true);
    reg.register_handler("sceIdStorage_driver", 0x1FA4D135u, "sceIdStorageWriteLeaf", &sceIdStorageWriteLeaf, true);
    reg.register_handler("sceIdStorage_driver", 0x2C97AB36u, "sceIdStorageDeleteLeaf", &sceIdStorageDeleteLeaf, true);
    reg.register_handler("sceIdStorage_driver", 0x2CE0BE69u, "sceIdStorageEnd", &sceIdStorageEnd, true);
    reg.register_handler("sceIdStorage_driver", 0x2D633688u, "sceIdStorageIsReadOnly", &sceIdStorageIsReadOnly, true);
    reg.register_handler("sceIdStorage_driver", 0x31E08AFBu, "sceIdStorageEnumId", &sceIdStorageEnumId, true);
    reg.register_handler("sceIdStorage_driver", 0x37833CB8u, "sceIdStorageGetFreeLeaves", &sceIdStorageGetFreeLeaves, true);
    reg.register_handler("sceIdStorage_driver", 0x3AD32523u, "sceIdStorageFlush", &sceIdStorageFlush, true);
    reg.register_handler("sceIdStorage_driver", 0x683AAC10u, "sceIdStorageUpdate", &sceIdStorageUpdate, true);
    reg.register_handler("sceIdStorage_driver", 0x958089DBu, "sceIdStorageFormat", &sceIdStorageFormat, true);
    reg.register_handler("sceIdStorage_driver", 0x99ACCB71u, "sceIdStorageCreateAtomicLeaves", &sceIdStorageCreateAtomicLeaves, true);
    reg.register_handler("sceIdStorage_driver", 0xAB129D20u, "sceIdStorageInit", &sceIdStorageInit, true);
    reg.register_handler("sceIdStorage_driver", 0xB9069BADu, "sceIdStorageIsDirty", &sceIdStorageIsDirty, true);
    reg.register_handler("sceIdStorage_driver", 0xEB00C509u, "sceIdStorageReadLeaf", &sceIdStorageReadLeaf, true);
    reg.register_handler("sceIdStorage_driver", 0xEB830733u, "sceIdStorageGetLeafSize", &sceIdStorageGetLeafSize, true);
    reg.register_handler("sceIdStorage_driver", 0xF4BCB3EEu, "sceIdStorageUnformat", &sceIdStorageUnformat, true);
    reg.register_handler("sceIdStorage_driver", 0xF77565B6u, "sceIdStorageSuspend", &sceIdStorageSuspend, true);
    reg.register_handler("sceIdStorage_driver", 0xFE51173Du, "sceIdStorageResume", &sceIdStorageResume, true);
    reg.register_handler("sceIdStorage_driver", 0xFEFA40C2u, "sceIdStorageIsFormatted", &sceIdStorageIsFormatted, true);

    // LoadCoreForKernel (46/46)
    reg.register_handler("LoadCoreForKernel", 0x05D915DBu, "sceKernelGetModuleIdListForKernel", &sceKernelGetModuleIdListForKernel, true);
    reg.register_handler("LoadCoreForKernel", 0x0B464512u, "sceKernelReleaseLibrary", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x0DE1F600u, "sceKernelLinkLibraryEntriesForUser", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x0E760DBAu, "sceKernelLinkLibraryEntries", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x2952F5ACu, "sceKernelDcacheWBinvAll", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x44B292ABu, "sceKernelAllocModule", &sceKernelAllocModule, true);
    reg.register_handler("LoadCoreForKernel", 0x54AB2675u, "sceKernelApplyPspRelSection", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x5873A31Fu, "sceKernelRegisterLibraryForUser", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x616FCCCDu, "sceKernelSetBootCallbackLevel", &sceKernelSetBootCallbackLevel, true);
    reg.register_handler("LoadCoreForKernel", 0x6B2371C2u, "sceKernelDeleteModule", &sceKernelDeleteModule, true);
    reg.register_handler("LoadCoreForKernel", 0x7068E6BAu, "sceKernelLoadExecutableObject", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x7320D964u, "sceKernelModuleAssign", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x74CF001Au, "sceKernelReleaseModule", &sceKernelReleaseModule, true);
    reg.register_handler("LoadCoreForKernel", 0x7BE1421Cu, "sceKernelCheckExecFile", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x82CE54EDu, "sceKernelModuleCount", &sceKernelModuleCount, true);
    reg.register_handler("LoadCoreForKernel", 0x99A695F0u, "sceKernelRegisterLibrary", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x9BAF90F6u, "sceKernelCanReleaseLibrary", &sceKernelCanReleaseLibrary, true);
    reg.register_handler("LoadCoreForKernel", 0xACE23476u, "sceKernelCheckPspConfig", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xAE7C6E76u, "sceKernelRegisterModule", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xB4D6FECCu, "sceKernelApplyElfRelSection", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xBD61D4D5u, "sceKernelFreeModule", &sceKernelFreeModule, true);
    reg.register_handler("LoadCoreForKernel", 0xBF983EF2u, "sceKernelProbeExecutableObject", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xC0584F0Cu, "sceKernelGetModuleList", &sceKernelGetModuleList, true);
    reg.register_handler("LoadCoreForKernel", 0xC99DD47Au, "sceKernelQueryLoadCoreCB", &sceKernelQueryLoadCoreCB, true);
    reg.register_handler("LoadCoreForKernel", 0xCCE4A157u, "sceKernelFindModuleByUID", &sceKernelFindModuleByUID, true);
    reg.register_handler("LoadCoreForKernel", 0xCD0F3BACu, "sceKernelCreateModule", &sceKernelCreateModule, true);
    reg.register_handler("LoadCoreForKernel", 0xCF8A41B1u, "sceKernelFindModuleByName", &sceKernelFindModuleByName, true);
    reg.register_handler("LoadCoreForKernel", 0xD8779AC6u, "sceKernelIcacheClearAll", &sceKernelIcacheInvalidateAll, true);
    reg.register_handler("LoadCoreForKernel", 0xDA1B09AAu, "sceKernelUnLinkLibraryEntries", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xF32A2940u, "sceKernelModuleFromUID", &sceKernelModuleFromUID, true);
    reg.register_handler("LoadCoreForKernel", 0xFB8AE27Du, "sceKernelFindModuleByAddress", &sceKernelFindModuleByAddress, true);
    reg.register_handler("LoadCoreForKernel", 0x3BB7AC18u, "sceKernelLoadCoreMode", &sceKernelLoadCoreMode, true);
    reg.register_handler("LoadCoreForKernel", 0x4440853Bu, "sceKernelLoadCoreLock", &sceKernelLoadCoreLock, true);
    reg.register_handler("LoadCoreForKernel", 0x5248A98Fu, "sceKernelLoadModuleBootLoadCore", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x52A86C21u, "sceKernelGetModuleFromUID", &sceKernelGetModuleFromUID, true);
    reg.register_handler("LoadCoreForKernel", 0x7E63F86Du, "sceKernelGetLibraryLinkInfo", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x8D8A8ACEu, "sceKernelAssignModule", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0x929B5C69u, "sceKernelGetModuleListWithAlloc", &sceKernelGetModuleListWithAlloc, true);
    reg.register_handler("LoadCoreForKernel", 0xA6D40F56u, "sceKernelGetModuleGPByAddressForKernel", &sceKernelGetModuleGPByAddressForKernel, true);
    reg.register_handler("LoadCoreForKernel", 0xA8E2D53Du, "sceKernelMaskLibraryEntries", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xAFF947D4u, "sceKernelCreateAssignModule", &sceKernelCreateAssignModule, true);
    reg.register_handler("LoadCoreForKernel", 0xB370DF29u, "sceKernelGetLibraryList", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xC0913394u, "sceKernelLinkLibraryEntriesWithModule", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xCDCAA8B2u, "sceKernelSegmentChecksum", &sceKernelSegmentChecksum, true);
    reg.register_handler("LoadCoreForKernel", 0xEC20C661u, "sceKernelLoadRebootBin", &lc_ok, true);
    reg.register_handler("LoadCoreForKernel", 0xFA3101A4u, "sceKernelLoadCoreUnlock", &sceKernelLoadCoreUnlock, true);
}

} // namespace anypsp::prx
