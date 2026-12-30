#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <unordered_map>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// InitForKernel (12 named APIs)
// ---------------------------------------------------------------------------
int32_t g_init_apitype = 0x141; // PSP_INIT_APITYPE_MS2 (homebrew EBOOT)
uint32_t g_init_cb = 0;
std::array<uint32_t, 16> g_init_chunks{};

void init_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelInitApitype(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_init_apitype); }
void sceKernelSetInitCallback(CpuContext* ctx) { g_init_cb = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelQueryInitCB(CpuContext* ctx) { ctx->r[2] = g_init_cb; }
void sceKernelRegisterChunk(CpuContext* ctx) { g_init_chunks[ctx->r[4] & 15u] = ctx->r[5]; ctx->r[2] = ctx->r[4]; }
void sceKernelReleaseChunk(CpuContext* ctx) { g_init_chunks[ctx->r[4] & 15u] = 0; ctx->r[2] = 0; }
void sceKernelInitFileName(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelInitDiscImage(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelInitParamSfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelInitLptSummary(CpuContext* ctx) { ctx->r[2] = 0; }

// ---------------------------------------------------------------------------
// ExceptionManagerForKernel (7 named APIs)
// ---------------------------------------------------------------------------
std::unordered_map<uint32_t, uint32_t> g_exc_handlers;
std::unordered_map<uint32_t, uint32_t> g_nmi_handlers;
uint32_t g_default_exc_handler = 0;

void sceKernelRegisterExceptionHandler(CpuContext* ctx) {
    g_exc_handlers[ctx->r[4]] = ctx->r[5];
    ctx->r[2] = 0;
}
void sceKernelRegisterPriorityExceptionHandler(CpuContext* ctx) {
    g_exc_handlers[ctx->r[4]] = ctx->r[6];
    ctx->r[2] = 0;
}
void sceKernelReleaseExceptionHandler(CpuContext* ctx) {
    g_exc_handlers.erase(ctx->r[4]);
    ctx->r[2] = 0;
}
void sceKernelReleaseDefaultExceptionHandler(CpuContext* ctx) {
    g_default_exc_handler = 0;
    ctx->r[2] = 0;
}
void sceKernelGetActiveDefaultExceptionHandler(CpuContext* ctx) {
    ctx->r[2] = g_default_exc_handler;
}
void sceKernelRegisterNmiHandler(CpuContext* ctx) {
    g_nmi_handlers[ctx->r[4]] = ctx->r[5];
    ctx->r[2] = 0;
}
void sceKernelReleaseNmiHandler(CpuContext* ctx) {
    g_nmi_handlers.erase(ctx->r[4]);
    ctx->r[2] = 0;
}

// ---------------------------------------------------------------------------
// ThreadManForKernel (13 remaining named APIs -> KTLS & kernel thread helpers)
// ---------------------------------------------------------------------------
int32_t g_next_ktls = 1;
std::unordered_map<int32_t, uint32_t> g_ktls_slots;
uint32_t g_dead_thread_handler = 0;
uint32_t g_tm_log_handler = 0;

void sceKernelAllocateKTLS(CpuContext* ctx) {
    const int32_t id = g_next_ktls++;
    g_ktls_slots[id] = 0;
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceKernelFreeKTLS(CpuContext* ctx) {
    g_ktls_slots.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}
void sceKernelGetKTLS(CpuContext* ctx) {
    auto it = g_ktls_slots.find(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = (it != g_ktls_slots.end()) ? it->second : 0u;
}
void sceKernelGetThreadKTLS(CpuContext* ctx) { sceKernelGetKTLS(ctx); }
void sceKernelGetThreadKernelStackFreeSize(CpuContext* ctx) { ctx->r[2] = 0x4000u; }
void sceKernelCheckThreadKernelStack(CpuContext* ctx) { ctx->r[2] = 0x4000u; }
void sceKernelGetSystemStatusFlag(CpuContext* ctx) { ctx->r[2] = 0x00020001u; }
void sceKernelRegisterDeadThreadHandler(CpuContext* ctx) { g_dead_thread_handler = ctx->r[4]; ctx->r[2] = 0; }
void sceKernelSetThreadmanLogHandler(CpuContext* ctx) { g_tm_log_handler = ctx->r[4]; ctx->r[2] = 0; }
void tmk_ok(CpuContext* ctx) { ctx->r[2] = 0; }

// ---------------------------------------------------------------------------
// sceSysreg_driver (hardware clock, bus, reset, IO-enable, PLL, gear & fuse)
// ---------------------------------------------------------------------------
uint32_t g_clkc_cpu_freq = 222;
uint32_t g_clkc_bus_freq = 111;
uint32_t g_clkc_cpu_gear = 1;
uint32_t g_clkc_bus_gear = 2;
uint32_t g_sysreg_intr_en = 0;
uint32_t g_sysreg_bus_clk = 0xFFFFFFFFu;
uint32_t g_sysreg_io_en = 0xFFFFFFFFu;

void sysreg_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void sceClkcGetCpuFrequency(CpuContext* ctx) { ctx->r[2] = g_clkc_cpu_freq; }
void sceClkcSetCpuFrequency(CpuContext* ctx) { g_clkc_cpu_freq = ctx->r[4]; ctx->r[2] = 0; }
void sceClkcGetBusFrequency(CpuContext* ctx) { ctx->r[2] = g_clkc_bus_freq; }
void sceClkcSetBusFrequency(CpuContext* ctx) { g_clkc_bus_freq = ctx->r[4]; ctx->r[2] = 0; }
void sceClkcGetCpuGear(CpuContext* ctx) { ctx->r[2] = g_clkc_cpu_gear; }
void sceClkcSetCpuGear(CpuContext* ctx) { g_clkc_cpu_gear = ctx->r[4]; ctx->r[2] = 0; }
void sceClkcGetBusGear(CpuContext* ctx) { ctx->r[2] = g_clkc_bus_gear; }
void sceClkcSetBusGear(CpuContext* ctx) { g_clkc_bus_gear = ctx->r[4]; ctx->r[2] = 0; }
void sceSysregPllGetBaseFrequency(CpuContext* ctx) { ctx->r[2] = 333; }
void sceSysregGetFuseId(CpuContext* ctx) { ctx->r[2] = 0x00000001u; ctx->r[3] = 0x00000000u; }
void sceSysregEnableIntr(CpuContext* ctx) { g_sysreg_intr_en |= (1u << (ctx->r[4] & 31u)); ctx->r[2] = 0; }
void sceSysregDisableIntr(CpuContext* ctx) { g_sysreg_intr_en &= ~(1u << (ctx->r[4] & 31u)); ctx->r[2] = 0; }
void sceSysregUsbGetConnectStatus(CpuContext* ctx) { ctx->r[2] = 0; }

void sysreg_clk_en(CpuContext* ctx) { g_sysreg_bus_clk |= 1u; ctx->r[2] = 0; }
void sysreg_clk_dis(CpuContext* ctx) { (void)g_sysreg_bus_clk; ctx->r[2] = 0; }
void sysreg_io_en(CpuContext* ctx) { g_sysreg_io_en |= 1u; ctx->r[2] = 0; }
void sysreg_io_dis(CpuContext* ctx) { (void)g_sysreg_io_en; ctx->r[2] = 0; }

/// The two registers that uOFW (lowio/sysreg_driver.c) documents: which parts of the PSP are held in reset, and which get
/// the clock of their bus. No part listens to them here. They start with every bit off, as what a PSP has set by the time
/// that programs run is not documented.
uint32_t g_resets = 0, g_bus_clocks = 0;
enum SystemRegister { kResets, kBusClocks };

/// Returns what the bit was before.
uint32_t change_bit(uint32_t& value, uint32_t bit, bool on) {
    const uint32_t before = (value & bit) != 0u ? 1u : 0u;
    value = on ? value | bit : value & ~bit;
    return before;
}
template <SystemRegister Register, uint32_t Bit, bool On> void switch_bit(CpuContext* ctx) {
    ctx->r[2] = change_bit(Register == kResets ? g_resets : g_bus_clocks, Bit, On);
}
/// Parts of which there are two.
template <uint32_t First, bool On> void switch_numbered_bit(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] < 2u ? change_bit(g_resets, First << ctx->r[4], On) : 0x80000102u;
}
void sceSysreg_driver_73B3E52D(CpuContext* ctx) { ctx->r[2] = (g_resets >> 16) & 1u; }

} // namespace

void register_sce_sysreg_wave_b(nid::NidRegistry& reg) {
    // InitForKernel (12 named APIs)
    // 2026-12-27 stub-target audit (git history, "Seventh
    // milestone"): ShowIntrHandlerInfo, StartIntrLogging and ShowIntrMaskTime -
    // the three InitForKernel aliases resolving to init_ok - stay safe stubs:
    // interrupt-debug logging functions with no uofw body; pspinit.h documents
    // a different InitForKernel surface (init apitype, file name and callbacks,
    // already real handlers here).
    reg.register_handler("InitForKernel", 0x1D3256BAu, "sceKernelRegisterChunk", &sceKernelRegisterChunk, true);
    reg.register_handler("InitForKernel", 0x33D30F49u, "sceKernelShowIntrHandlerInfo", &init_ok, true);
    reg.register_handler("InitForKernel", 0x7A2333ADu, "sceKernelInitApitype", &sceKernelInitApitype, true);
    reg.register_handler("InitForKernel", 0x9F9AE99Cu, "sceKernelSetInitCallback", &sceKernelSetInitCallback, true);
    reg.register_handler("InitForKernel", 0xA6E71B93u, "sceKernelInitFileName", &sceKernelInitFileName, true);
    reg.register_handler("InitForKernel", 0xC4F1BA33u, "sceKernelStartIntrLogging", &init_ok, true);
    reg.register_handler("InitForKernel", 0xCE88E870u, "sceKernelReleaseChunk", &sceKernelReleaseChunk, true);
    reg.register_handler("InitForKernel", 0xFD0F25ADu, "sceKernelShowIntrMaskTime", &init_ok, true);
    reg.register_handler("InitForKernel", 0x040C934Bu, "sceKernelQueryInitCB", &sceKernelQueryInitCB, true);
    reg.register_handler("InitForKernel", 0x5238F4CCu, "sceKernelInitLptSummary", &sceKernelInitLptSummary, true);
    reg.register_handler("InitForKernel", 0xA18A4A8Bu, "sceKernelInitDiscImage", &sceKernelInitDiscImage, true);
    reg.register_handler("InitForKernel", 0xD83A9BD7u, "sceKernelInitParamSfo", &sceKernelInitParamSfo, true);
    // ExceptionManagerForKernel (7 named APIs)
    reg.register_handler("ExceptionManagerForKernel", 0x15ADC862u, "sceKernelRegisterNmiHandler", &sceKernelRegisterNmiHandler, true);
    reg.register_handler("ExceptionManagerForKernel", 0x1AA6CFFAu, "sceKernelReleaseExceptionHandler", &sceKernelReleaseExceptionHandler, true);
    reg.register_handler("ExceptionManagerForKernel", 0x291FF031u, "sceKernelReleaseDefaultExceptionHandler", &sceKernelReleaseDefaultExceptionHandler, true);
    reg.register_handler("ExceptionManagerForKernel", 0x3FB264FCu, "sceKernelRegisterExceptionHandler", &sceKernelRegisterExceptionHandler, true);
    reg.register_handler("ExceptionManagerForKernel", 0x5A837AD4u, "sceKernelRegisterPriorityExceptionHandler", &sceKernelRegisterPriorityExceptionHandler, true);
    reg.register_handler("ExceptionManagerForKernel", 0xB15357C9u, "sceKernelReleaseNmiHandler", &sceKernelReleaseNmiHandler, true);
    reg.register_handler("ExceptionManagerForKernel", 0xDF83875Eu, "sceKernelGetActiveDefaultExceptionHandler", &sceKernelGetActiveDefaultExceptionHandler, true);
    // ThreadManForKernel (13 named APIs)
    reg.register_handler("ThreadManForKernel", 0x04E72261u, "sceKernelAllocateKTLS", &sceKernelAllocateKTLS, true);
    reg.register_handler("ThreadManForKernel", 0x2D69D086u, "sceKernelReferThreadDebugStatus", &tmk_ok, true);
    reg.register_handler("ThreadManForKernel", 0x3AD875C3u, "sceKernelGetThreadKTLS", &sceKernelGetThreadKTLS, true);
    reg.register_handler("ThreadManForKernel", 0x4FE44D5Eu, "sceKernelCheckThreadKernelStack", &sceKernelCheckThreadKernelStack, true);
    reg.register_handler("ThreadManForKernel", 0x8FD9F70Cu, "sceKernelSuspendAllUserThreads", &tmk_ok, true);
    reg.register_handler("ThreadManForKernel", 0xA249EAAEu, "sceKernelGetKTLS", &sceKernelGetKTLS, true);
    reg.register_handler("ThreadManForKernel", 0xB50F4E46u, "sceKernelSetThreadmanLogHandler", &sceKernelSetThreadmanLogHandler, true);
    reg.register_handler("ThreadManForKernel", 0xD198B811u, "sceKernelFreeKTLS", &sceKernelFreeKTLS, true);
    reg.register_handler("ThreadManForKernel", 0xD890B370u, "sceKernelGetThreadKernelStackFreeSize", &sceKernelGetThreadKernelStackFreeSize, true);
    reg.register_handler("ThreadManForKernel", 0xDD55A192u, "sceKernelGetSyscallRA", &tmk_ok, true);
    reg.register_handler("ThreadManForKernel", 0xFCB5EB49u, "sceKernelGetSystemStatusFlag", &sceKernelGetSystemStatusFlag, true);
    reg.register_handler("ThreadManForKernel", 0x80CA77BAu, "sceKernelRegisterDeadThreadHandler", &sceKernelRegisterDeadThreadHandler, true);
    reg.register_handler("ThreadManForKernel", 0xC9BBE9A2u, "sceKernelGetThreadmanIdOwner", &tmk_ok, true);
    // sceSysreg_driver (165 named APIs)
    reg.register_by_name("sceSysreg_driver", "sceSysregMeResetEnable", &switch_bit<kResets, 0x4u, true>, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregMeResetDisable", &switch_bit<kResets, 0x4u, false>, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregVmeResetEnable", &switch_bit<kResets, 0x10u, true>, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregVmeResetDisable", &switch_bit<kResets, 0x10u, false>, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregAvcResetEnable", &switch_bit<kResets, 0x20u, true>, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregAvcResetDisable", &switch_bit<kResets, 0x20u, false>, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregMeBusClockEnable", &switch_bit<kBusClocks, 0x1u, true>, true);
    reg.register_by_name("sceSysreg_driver", "sceSysregMeBusClockDisable", &switch_bit<kBusClocks, 0x1u, false>, true);
    reg.register_handler("sceSysreg_driver", 0xC6C75585u, "sceSysreg_driver_C6C75585", &switch_numbered_bit<0x4000u, true>, true);
    reg.register_handler("sceSysreg_driver", 0x0995F8F6u, "sceSysreg_driver_0995F8F6", &switch_numbered_bit<0x4000u, false>, true);
    reg.register_handler("sceSysreg_driver", 0x73B3E52Du, "sceSysreg_driver_73B3E52D", &sceSysreg_driver_73B3E52D, true);
    reg.register_handler("sceSysreg_driver", 0x00C2628Eu, "sceSysregMsifResetEnable", &switch_numbered_bit<0x100u, true>, true);
    reg.register_handler("sceSysreg_driver", 0x03340297u, "sceSysregApbTimerClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x0436B60Fu, "sceSysregIicIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x054AC8C6u, "sceSysregAudioBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x083F56E2u, "sceSysregEnableIntr", &sceSysregEnableIntr, true);
    reg.register_handler("sceSysreg_driver", 0x0A83FC7Bu, "sceSysregAudioClkoutClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x0EA487FAu, "sceClkcGetCpuFrequency", &sceClkcGetCpuFrequency, true);
    reg.register_handler("sceSysreg_driver", 0x136E8F5Au, "sceClkcSetBusFrequency", &sceClkcSetBusFrequency, true);
    reg.register_handler("sceSysreg_driver", 0x168C09B8u, "sceSysregDmacplusBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x16909002u, "sceSysregAtaBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x18172C6Au, "sceSysregMsifIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x1969E840u, "sceSysregMsifClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x1C4C4C7Au, "sceSysregEmcsmIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x1D382514u, "sceSysregMsifDelaySelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x1E18EA43u, "sceSysregLcdcClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x1E9C3607u, "sceSysregGpioIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x20388C9Eu, "sceSysregSircsClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x25673620u, "sceSysregIntrInit", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x25B0AC52u, "sceSysregPwmIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x26283A6Fu, "sceSysregAwResetEnable", &switch_bit<kResets, 0x8u, true>, true);
    reg.register_handler("sceSysreg_driver", 0x26FA0928u, "sceSysregSircsIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x29A119A1u, "sceSysregAudioClkoutIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x2D0F7755u, "sceSysregEmcsmBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x2F216F38u, "sceSysregAudioClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x31154490u, "sceSysregMsifClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x32471457u, "sceSysregUsbQueryIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x36A75390u, "sceSysregMsifAcquireConnectIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x377F035Fu, "sceClkcGetBusGear", &sceClkcGetBusGear, true);
    reg.register_handler("sceSysreg_driver", 0x38EC3281u, "sceSysregUsbClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x391CE1C0u, "sceSysregAwRegBBusClockEnable", &switch_bit<kBusClocks, 0x4u, true>, true);
    reg.register_handler("sceSysreg_driver", 0x3BBD0C0Cu, "sceSysregGpioClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x3E216017u, "sceSysregUsbBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x3EA188ADu, "sceSysregRequestIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x438AECE9u, "sceSysregAwEdramBusClockDisable", &switch_bit<kBusClocks, 0x8u, false>, true);
    reg.register_handler("sceSysreg_driver", 0x44704E1Du, "sceClkcGetCpuGear", &sceClkcGetCpuGear, true);
    reg.register_handler("sceSysreg_driver", 0x45225F8Fu, "sceSysregPwmClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x4716E71Eu, "sceSysregMsifBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x4C49A8BCu, "sceSysregSircsIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x4D4CE2B8u, "sceSysregAwRegABusClockEnable", &switch_bit<kBusClocks, 0x2u, true>, true);
    reg.register_handler("sceSysreg_driver", 0x4EE8E2C8u, "sceSysregIntrEnd", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x4F46EEDEu, "sceSysregGetFuseId", &sceSysregGetFuseId, true);
    reg.register_handler("sceSysreg_driver", 0x4F5AFBBEu, "sceSysregKirkBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x53A6838Bu, "sceSysregPllGetBaseFrequency", &sceSysregPllGetBaseFrequency, true);
    reg.register_handler("sceSysreg_driver", 0x5664F8B5u, "sceClkcSetCpuGear", &sceClkcSetCpuGear, true);
    reg.register_handler("sceSysreg_driver", 0x584AD989u, "sceClkcSetBusGear", &sceClkcSetBusGear, true);
    reg.register_handler("sceSysreg_driver", 0x58F47EFDu, "sceSysregIicIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x61BFF85Fu, "sceSysregInterruptToOther", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x633595F2u, "sceSysregUsbGetConnectStatus", &sceSysregUsbGetConnectStatus, true);
    reg.register_handler("sceSysreg_driver", 0x63B1AADFu, "sceSysregLcdcIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x63B9EB65u, "sceSysregApbBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x6417CDD6u, "sceSysregSircsClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x678AD3EDu, "sceSysregDmacplusBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x6879790Bu, "sceSysregKeyIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x692F31FFu, "sceSysregUsbAcquireIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x69EECBE5u, "sceSysregUsbResetDisable", &switch_bit<kResets, 0x40u, false>, true);
    reg.register_handler("sceSysreg_driver", 0x6B01D71Bu, "sceSysregAtaClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x7234EA80u, "sceSysregUsbClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x7725CA08u, "sceSysregUartClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x77DED992u, "sceSysregKeyIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x789BD609u, "sceSysregAwRegABusClockDisable", &switch_bit<kBusClocks, 0x2u, false>, true);
    reg.register_handler("sceSysreg_driver", 0x79338EA3u, "sceSysregAtaIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x7A5D2D15u, "sceSysregPwmIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x7C5B543Cu, "sceSysregDisableIntr", &sceSysregDisableIntr, true);
    reg.register_handler("sceSysreg_driver", 0x7CC6CBFDu, "sceSysregEmcddrBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x7DCA8302u, "sceSysregPwmClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x7E7EBC20u, "sceSysregDmacBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x7FD7A631u, "sceSysregUartIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x8075303Fu, "sceSysregAtaResetDisable", &switch_bit<kResets, 0x80u, false>, true);
    reg.register_handler("sceSysreg_driver", 0x826430C0u, "sceSysregMsifBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x82D35024u, "sceSysregAwRegBBusClockDisable", &switch_bit<kBusClocks, 0x4u, false>, true);
    reg.register_handler("sceSysreg_driver", 0x833E6FB1u, "sceSysregAtaClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x844AF6BDu, "sceSysregSetMasterPriv", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x845DD1A6u, "sceSysregKirkBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x8835D1E1u, "sceSysregSpiClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x8A7F9EB4u, "sceSysregKirkResetEnable", &switch_bit<kResets, 0x400u, true>, true);
    reg.register_handler("sceSysreg_driver", 0x8B90B8B5u, "sceSysregSpiClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x8BE2D520u, "sceSysregSemaUnlock", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x8C5C53DEu, "sceSysregSpiIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x8E2D835Du, "sceSysregMsifClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x8E2FB536u, "sceSysregAudioIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0x8F4F4E96u, "sceSysregGetFuseConfig", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x9100B4E5u, "sceSysregAudioClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x94B0323Cu, "sceSysregIicClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x9C863542u, "sceSysregInit", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x9DD1F821u, "sceSysregEmcsmIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x9FC87ED4u, "sceSysregSemaTryLock", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xA16E55F4u, "sceSysregSpiIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0xA24C242Au, "sceSysregLcdcClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xA265C719u, "sceSysregDmacBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xA374195Eu, "sceSysregAwResetDisable", &switch_bit<kResets, 0x8u, false>, true);
    reg.register_handler("sceSysreg_driver", 0xA3C8E075u, "sceSysregUsbIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0xA3E4154Cu, "sceSysregUartClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xA9CD1C1Fu, "sceSysregAudioClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xAA63C8BDu, "sceSysregAudioBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xAB3185FDu, "sceClkcSetCpuFrequency", &sceClkcSetCpuFrequency, true);
    reg.register_handler("sceSysreg_driver", 0xAD7C4ACBu, "sceSysregKeyClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xAF904657u, "sceSysregAwEdramBusClockEnable", &switch_bit<kBusClocks, 0x8u, true>, true);
    reg.register_handler("sceSysreg_driver", 0xB21B6CBFu, "sceSysregPllGetFrequency", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xB4560C45u, "sceSysregPllGetOutSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xB627582Eu, "sceSysregGpioIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0xB6C10DF0u, "sceSysregAtaBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xBB26CF1Fu, "sceSysregAudioIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0xBB3623DFu, "sceSysregPllUpdateFrequency", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xBB823481u, "sceSysregUartIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0xBC68D9B6u, "sceSysregUsbIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0xBF91FBDAu, "sceSysregMsifQueryConnectIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xBFBABB63u, "sceSysregUsbBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xC1DA05D2u, "sceSysregAudioClkoutClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xC29D614Eu, "sceSysregTopResetEnable", &switch_bit<kResets, 0x1u, true>, true);
    reg.register_handler("sceSysreg_driver", 0xC32F2491u, "sceSysregKirkResetDisable", &switch_bit<kResets, 0x400u, false>, true);
    reg.register_handler("sceSysreg_driver", 0xCADB92AAu, "sceSysregAtaIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0xCD0F6715u, "sceSysregDoTimerEvent", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xCD4FB614u, "sceSysregUsbResetEnable", &switch_bit<kResets, 0x40u, true>, true);
    reg.register_handler("sceSysreg_driver", 0xD43E98F6u, "sceSysregMsifGetConnectStatus", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xD6628A48u, "sceSysregSpiClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xD74D3AB6u, "sceSysregKeyClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xD74F1D48u, "sceSysregMsifIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0xDC6139A4u, "sceSysregScResetEnable", &switch_bit<kResets, 0x2u, true>, true);
    reg.register_handler("sceSysreg_driver", 0xDC68A93Fu, "sceSysregIicClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xDCA57573u, "sceSysregPllSetOutSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xDE170397u, "sceSysregAudioClkoutClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xE1AA9788u, "sceSysregApbBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xE2A5D1EEu, "sceSysregGetTachyonVersion", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xE3AECFFAu, "sceSysregGpioClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xE8533DCAu, "sceSysregApbTimerClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xE88B77EDu, "sceSysregVblankIRQPolar", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xE89243BEu, "sceSysregLcdcClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xEC4BF81Fu, "sceSysregMsifResetDisable", &switch_numbered_bit<0x100u, false>, true);
    reg.register_handler("sceSysreg_driver", 0xEE6B9411u, "sceSysregEmcddrBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xF2DEAA14u, "sceSysregEnd", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xF4811E00u, "sceClkcGetBusFrequency", &sceClkcGetBusFrequency, true);
    reg.register_handler("sceSysreg_driver", 0xF5B80837u, "sceSysregAtaResetEnable", &switch_bit<kResets, 0x80u, true>, true);
    reg.register_handler("sceSysreg_driver", 0xF6D83AD0u, "sceSysregApbTimerClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xF74F14E9u, "sceSysregLcdcIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0xF844DDF3u, "sceSysregAudioClkoutIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0xF97D9D73u, "sceSysregEmcsmBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xFC186A83u, "sceSysregAtaClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x0A492798u, "sceSysregGenerateVblankIRQ", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x0D0AE159u, "sceSysregSetAwEdramSize", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x0E441BEBu, "sceSysregAtahddClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x18D9BFABu, "sceSysregMsifInsOpen", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x1CAB8282u, "sceSysregAtahddResetDisable", &switch_bit<kResets, 0x1000u, false>, true);
    reg.register_handler("sceSysreg_driver", 0x1CB5AE24u, "sceSysregMsifInsPullUp", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x26BBB4C8u, "sceSysregUsbhostAcquireIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x290BE4E7u, "sceSysregSramAtomicRMW", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x32239008u, "sceSysregUsbhostBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x371C2599u, "sceSysregUsbDplusPullUp", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x39FF613Du, "sceSysregUsbhostClkEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x48546F11u, "sceSysregUsbhostResetEnable", &switch_bit<kResets, 0x2000u, true>, true);
    reg.register_handler("sceSysreg_driver", 0x5178FB81u, "sceSysregSramAtomicRead", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x53F6D550u, "sceSysregUsbhostClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0x5E45F850u, "sceSysregAtahddClkSelect", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x75857874u, "sceSysregMsifD1PullDown", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x77831D41u, "sceSysregAtahddBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0x87176F00u, "sceSysregAtahddIoEnable", &sysreg_io_en, true);
    reg.register_handler("sceSysreg_driver", 0x8E51EE5Au, "sceSysregUsbhostQueryIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x91143B9Bu, "sceSysregAcquireIntr", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x91616908u, "sceSysregAtahddClkDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xB2B17B0Fu, "sceSysregAtahddBusClockDisable", &sysreg_clk_dis, true);
    reg.register_handler("sceSysreg_driver", 0xB50B1767u, "sceSysregAtahddIoDisable", &sysreg_io_dis, true);
    reg.register_handler("sceSysreg_driver", 0xB85674BCu, "sceSysregUsbhostBusClockEnable", &sysreg_clk_en, true);
    reg.register_handler("sceSysreg_driver", 0xC4330C30u, "sceSysregUsbDplusOpen", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xE0490613u, "sceSysregUsbhostResetDisable", &switch_bit<kResets, 0x2000u, false>, true);
    reg.register_handler("sceSysreg_driver", 0xE40DC039u, "sceSysregAtahddResetEnable", &switch_bit<kResets, 0x1000u, true>, true);
    reg.register_handler("sceSysreg_driver", 0xF450CD9Fu, "sceSysregMsifD1Open", &sysreg_ok, true);
    // 2026-12-28: SHA-1 NID family - SHA-1(name) == NID exactly for each
    // (verified). Same functions as the sysreg_ok siblings registered above
    // (e.g. sceSysregMsifD1Open also at 0xF450CD9F); psplibdoc had listed
    // these NIDs as placeholders. Promoted from sce_pspsdk_extended.cpp.
    reg.register_handler("sceSysreg_driver", 0x2112E686u, "sceSysregMsifD1Open", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x55B18B84u, "sceSysregMsifD1PullDown", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x7B9E9A53u, "sceSysregMsifInsPullUp", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x7BDF0556u, "sceSysregMsifInsOpen", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0x8D0FED1Eu, "sceSysregUsbDplusPullUp", &sysreg_ok, true);
    reg.register_handler("sceSysreg_driver", 0xA46E9CA8u, "sceSysregUsbDplusOpen", &sysreg_ok, true);
}

} // namespace anypsp::prx
