#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// Wave C helpers & stateful hardware/kernel backing stores
// ---------------------------------------------------------------------------
void wc_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void wc_one(CpuContext* ctx) { ctx->r[2] = 1; }

// SysMemForKernel state
uint32_t g_sysmem_cursor = 0x09100000u;
int32_t g_next_sysmem_uid = 100;
std::unordered_map<int32_t, std::string> g_uid_names;
std::array<uint32_t, 8> g_qtgp{};
uint32_t g_sysmem_status = 0x00020001u;

void sm_memmove(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0 && ctx->r[5] != 0 && ctx->r[6] > 0) {
        std::vector<uint8_t> tmp(ctx->r[6]);
        ctx->mem->read_block(ctx->r[5], tmp.data(), ctx->r[6]);
        ctx->mem->write_block(ctx->r[4], tmp.data(), ctx->r[6]);
    }
    ctx->r[2] = ctx->r[4];
}
void sm_memset32(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0 && ctx->r[6] > 0) {
        const uint32_t count = ctx->r[6] / 4u;
        for (uint32_t i = 0; i < count; ++i) ctx->mem->write_u32(ctx->r[4] + i * 4u, ctx->r[5]);
    }
    ctx->r[2] = ctx->r[4];
}
// sceKernelMemmoveWithFill (uofw sysmem_memory.c:1934): copies `size` bytes
// from src to dst (memmove semantics), then scrubs the entire source region
// [src, src+size) with `fill` — unless one of five short-circuit conditions
// applies:
//   1. (dst & 0x1FFFFFFF) == (src & 0x1FFFFFFF) -> full no-op, returns dst
//   2. (realDst - realSrc) & 3 != 0             -> copy only, no scrub
//   3. (0x2C >> ((dst >> 29) & 7)) & 1          -> copy only, no scrub
//      (never fires for the AnyPSP guest address bands 0x08xxxxxx/0x88xxxxxx)
//   4. (realDst - realSrc) + 63 < 126           -> copy only, no scrub
//   5. dstAlign >= size (whole copy inside the first partial 64B line)
//                                                -> copy only, no scrub
// The aligned path copies and scrubs. uofw splits it into forward/backward
// halves around `realDst >= realSrc` (overlap ordering); the read-then-write
// temporary below is overlap-safe for both directions. Deviations from the
// decompiled source, all deliberate:
// - uofw's `dstAlign = ((dst / 64) * 64) - dst` is a decompiler artifact: for
//   unaligned dst it wraps to a huge value and the later head-chunk copy
//   `memmove(dst, src, dstAlign)` would be nonsense. Reconstructed as
//   `(64 - (dst & 63)) & 63` (bytes to the next 64-byte boundary), consistent
//   with every downstream use (dstAlign == 0 iff dst is 64B-aligned; head
//   chunk = dstAlign bytes; middle chunk = size - dstAlign - dstEndAlign).
// - Overlapping copy+scrub: uofw's interleaved per-chunk loops leave shifted
//   data inside the source region; AnyPSP normalises to "dst receives the
//   memmove result, then the source region is fully scrubbed".
//   Non-overlapping callers (the real use case) are bit-identical to uofw.
// - NULL/zero-size guards follow the repo convention (sm_memmove above,
//   sceKernelMemcpy in KernelLibrary); uofw would fault on such arguments.
void sm_memmove_fill(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t src = ctx->r[5];
    const uint32_t size = ctx->r[6];
    ctx->r[2] = dst;
    if (!ctx->mem || dst == 0 || src == 0 || size == 0) return;
    const uint32_t real_dst = dst & 0x1FFFFFFFu;
    const uint32_t real_src = src & 0x1FFFFFFFu;
    if (real_dst == real_src) return; // short-circuit 1: full no-op
    const uint32_t dist = real_dst - real_src;
    const uint32_t dst_align = (64u - (dst & 63u)) & 63u;
    const bool copy_only = (dist & 3u) != 0u
        || (((0x2Cu >> ((dst >> 29) & 7u)) & 1u) != 0u)
        || (dist + 63u < 126u)
        || (dst_align >= size);
    std::vector<uint8_t> tmp(size);
    ctx->mem->read_block(src, tmp.data(), size);
    ctx->mem->write_block(dst, tmp.data(), size);
    if (!copy_only) {
        const std::vector<uint8_t> scrub(size, static_cast<uint8_t>(ctx->r[7] & 0xFFu));
        ctx->mem->write_block(src, scrub.data(), size);
    }
}
void sm_alloc_part(CpuContext* ctx) {
    const uint32_t sz = (ctx->r[7] + 15u) & ~15u;
    if (sz == 0 || g_sysmem_cursor + sz > 0x09E00000u) {
        ctx->r[2] = 0x800200D9u;
        return;
    }
    const int32_t uid = g_next_sysmem_uid++;
    g_sysmem_cursor += sz;
    ctx->r[2] = static_cast<uint32_t>(uid);
}
void sm_max_free(CpuContext* ctx) { ctx->r[2] = 0x09E00000u - g_sysmem_cursor; }
void sm_mem_size(CpuContext* ctx) { ctx->r[2] = 0x02000000u; }
void sm_rename_uid(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) g_uid_names[static_cast<int32_t>(ctx->r[4])] = ctx->mem->read_cstr(ctx->r[5], 64);
    ctx->r[2] = 0;
}
void sm_get_sys_status(CpuContext* ctx) { ctx->r[2] = g_sysmem_status; }
void sm_set_qtgp2(CpuContext* ctx) { g_qtgp[2] = ctx->r[4]; ctx->r[2] = 0; }
void sm_get_qtgp2(CpuContext* ctx) { ctx->r[2] = g_qtgp[2]; }
void sm_set_qtgp3(CpuContext* ctx) { g_qtgp[3] = ctx->r[4]; ctx->r[2] = 0; }
void sm_get_qtgp3(CpuContext* ctx) { ctx->r[2] = g_qtgp[3]; }

// sceKernelGetUsersystemLibWork (uofw sysmem.c) returns the address of a static
// SceKernelUsersystemLibWork work area that the GE user library fills in via
// sceKernelSetUsersystemLibWork (cmdList, lazy-sync callback, lazy data, size).
// The setter is not present in the trace catalog, so the emulator models the
// area as a dedicated zeroed guest region: the guest sees a valid pointer to an
// all-zero work struct, the state a console would be in when no user library
// ever registered a command list.
constexpr uint32_t kUsersysLibWorkAddr = 0x08FF1000u;
struct WcUsersystemLibWork {
    uint32_t cmd_list;       // s32* cmdList
    uint32_t lazy_sync_addr; // sceGeListUpdateStallAddr_lazy callback
    uint32_t lazy_addr;      // SceGeLazy* lazySyncData
    uint32_t size;           // sizeof(SceKernelUsersystemLibWork)
};
void wc_usersys_work(CpuContext* ctx) {
    WcUsersystemLibWork work{};
    if (ctx->mem) ctx->mem->write_block(kUsersysLibWorkAddr, &work, sizeof(work));
    ctx->r[2] = kUsersysLibWorkAddr;
}

// ModuleMgrForKernel state
int32_t g_mm_mode = 0;
void mm_mode(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_mm_mode); }

// InterruptManagerForKernel state
uint32_t g_intr_state = 1;
uint32_t g_intr_exit_cnt = 0;
uint32_t g_intr_syscall_handler = 0;
void intr_enable(CpuContext* ctx) { g_intr_state = 1; ctx->r[2] = 1; }
void intr_suspend(CpuContext* ctx) { const uint32_t prev = g_intr_state; g_intr_state = 0; ctx->r[2] = prev; }
void intr_resume(CpuContext* ctx) { g_intr_state = ctx->r[4]; ctx->r[2] = 0; }
void intr_exit_cnt(CpuContext* ctx) { ctx->r[2] = g_intr_exit_cnt; }
void intr_set_syscall(CpuContext* ctx) { g_intr_syscall_handler = ctx->r[4]; ctx->r[2] = 0; }
uint64_t host_counter_us() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}
void intr_clk_low(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(host_counter_us() & 0xFFFFFFFFull); }
void intr_clk_high(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(host_counter_us() >> 32); }
void intr_clk_wide(CpuContext* ctx) {
    const uint64_t t = host_counter_us();
    ctx->r[2] = static_cast<uint32_t>(t & 0xFFFFFFFFull);
    ctx->r[3] = static_cast<uint32_t>(t >> 32);
}

// sceSyscon_driver state (clean-room hardware status defaults)
bool g_syscon_wlan = false;
bool g_syscon_usb_pwr = false;
std::array<uint32_t, 4> g_syscon_leds{};
void sc_wlan_on(CpuContext* ctx) { g_syscon_wlan = true; ctx->r[2] = 0; }
void sc_wlan_off(CpuContext* ctx) { g_syscon_wlan = false; ctx->r[2] = 0; }
void sc_ctrl_usb(CpuContext* ctx) { g_syscon_usb_pwr = (ctx->r[4] != 0); ctx->r[2] = 0; }
void sc_ctrl_led(CpuContext* ctx) { g_syscon_leds[ctx->r[4] & 3u] = ctx->r[5]; ctx->r[2] = 0; }
void sc_power_status(CpuContext* ctx) { ctx->r[2] = 0x80u; } // AC online
void sc_power_error(CpuContext* ctx) { ctx->r[2] = 0; }
void sc_is_low_bat(CpuContext* ctx) { ctx->r[2] = 0; }
void sc_umd_switch(CpuContext* ctx) { ctx->r[2] = 0; }
void sc_temp(CpuContext* ctx) { ctx->r[2] = 28; } // nominal 28 C
void sc_bat_cap(CpuContext* ctx) { ctx->r[2] = 1800; }
void sc_digital_key(CpuContext* ctx) { if (ctx->mem && ctx->r[4]) ctx->mem->write_u32(ctx->r[4], 0xFFFFFFFFu); ctx->r[2] = 0; }

} // namespace

void register_sce_kernel_wave_c(nid::NidRegistry& reg) {
    // SysMemForKernel (104 named APIs)
    // 2026-12-27 stub-target audit (git history, "Sixth
    // milestone"): of the 14 SysMemForKernel trace aliases that resolved to
    // wc_ok, sceKernelMemmoveWithFill was promoted to sm_memmove_fill. The
    // other 13 stay safe stubs, blocked on evidence gaps: UID dispatch x4
    // (LookupUIDFunction/CallUIDFunction/CallUIDObjFunction/
    // CallUIDObjCommonFunction — no uofw definition; needs the UID-CB/type
    // function-table layout), partition sizing x5 (MemoryOpen/Close/Extend/
    // ShrinkSize + SizeLockMemoryBlock — needs the partition/segment
    // allocator model and SCE_ERROR_KERNEL_* values), API evaluation x4
    // (ApiEvaluationInit/Report, RegisterApiEvaluation, ApiEvaliationAddData —
    // no uofw definition).
    reg.register_handler("SysMemForKernel", 0x1890BE9Cu, "sceKernelSysMemMemSize", &sm_mem_size, true);
    reg.register_handler("SysMemForKernel", 0x1C4B1713u, "sceKernelMemmove", &sm_memmove, true);
    reg.register_handler("SysMemForKernel", 0x237DBD4Fu, "sceKernelAllocPartitionMemory", &sm_alloc_part, true);
    reg.register_handler("SysMemForKernel", 0x26F96157u, "sceKernelSysMemDump", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x2A3E5280u, "sceKernelQueryMemoryInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x2DB687E9u, "sceKernelIsValidHeap", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x2E3402CCu, "sceKernelRenameUID", &sm_rename_uid, true);
    reg.register_handler("SysMemForKernel", 0x2F808748u, "sceKernelMemset32", &sm_memset32, true);
    reg.register_handler("SysMemForKernel", 0x3905D956u, "sceKernelSysMemCheckCtlBlk", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x39357F07u, "sceKernelGetUIDtype", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x419DB8F4u, "sceKernelRegisterGetIdFunc", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x41FFC7F9u, "sceKernelGetUIDcontrolBlockWithType", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x452E3696u, "sceKernelGetSystemStatus", &sm_get_sys_status, true);
    reg.register_handler("SysMemForKernel", 0x5367923Cu, "sceKernelCallUIDObjFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x55A40B2Cu, "sceKernelQueryMemoryPartitionInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x55BFD686u, "sceKernelSearchUIDbyName", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x55E4719Cu, "sceKernelSetQTGP2", &sm_set_qtgp2, true);
    reg.register_handler("SysMemForKernel", 0x5EBE73DEu, "sceKernelJointMemoryBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x621037F5u, "sceKernelSysMemDumpTail", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x6C1DCD41u, "sceKernelCallUIDFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x6CD838ECu, "sceKernelLookupUIDFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x6D6200DDu, "sceKernelSysMemDumpBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x6D8E0CDFu, "sceKernelGetQTGP3", &sm_get_qtgp3, true);
    reg.register_handler("SysMemForKernel", 0x7591C7DBu, "sceKernelSetCompiledSdkVersion", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x7B3E7441u, "sceKernelMemoryExtendSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x7BE95FA0u, "sceKernelHoldUID", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x80F25772u, "sceKernelIsValidUserAccess", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x811BED79u, "sceKernelSysMemTotalFreeMemSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x82CCA14Fu, "sceKernelQueryMemoryBlockInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x82D3CEE3u, "sceKernelIsKindOf", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x89A74008u, "sceKernelCreateUID", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x8F20C4C0u, "sceKernelDeleteUID", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x915EF4ACu, "sceKernelSeparateMemoryBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x95F5E8DAu, "sceKernelSetSystemStatus", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x960B888Cu, "sceKernelGetAWeDramSaveAddr", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x9D9A5BA1u, "sceKernelGetBlockHeadAddr", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xA089ECA4u, "sceKernelMemset", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xA1ACEA31u, "sceKernelGetId", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xA2A65F0Eu, "sceKernelFillFreeBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xA823047Eu, "sceKernelHeapTotalFreeSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xAD09C397u, "sceKernelCreateUIDtypeInherit", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xB2163AA1u, "sceKernelGetHeapTypeCB", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xB2C7AA36u, "sceKernelSetDdrMemoryProtection", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xBD5941B4u, "sceKernelSysmemIsValidAccess", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xC7E57B9Cu, "sceKernelSetQTGP3", &sm_set_qtgp3, true);
    reg.register_handler("SysMemForKernel", 0xCDA3A2F7u, "sceKernelGetMEeDramSaveAddr", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xCE05CCB7u, "sceKernelCallUIDObjCommonFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xCE5544F4u, "sceKernelResizeMemoryBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xCE8D3DB3u, "sceKernelGetQTGP2", &sm_get_qtgp2, true);
    reg.register_handler("SysMemForKernel", 0xCF4DE78Cu, "sceKernelGetUIDcontrolBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xD1BAB054u, "sceKernelDeleteUIDtype", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xDFAEBD5Bu, "sceKernelIsHold", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xE400FDB0u, "sceKernelSysMemInit", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xEB4C0E1Bu, "sceKernelQueryBlockSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xEE867074u, "sceKernelSizeLockMemoryBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xEFEEBAC7u, "sceKernelGetHeapIDfromVAddr", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xEFF0C6DDu, "sceKernelGetUidManHeapID", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xF6C10E27u, "sceKernelGetSysMemoryInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xFC114573u, "sceKernelGetCompiledSdkVersion", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xFC207849u, "sceKernelPrintUidListAll", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xFE8DEBE0u, "sceKernelReleaseUID", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xFEFC8666u, "sceKernelCreateUIDtype", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x002BA296u, "sceKernelQueryHeapInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x02786087u, "sceKernelRegisterApiEvaluation", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x03808C51u, "sceKernelQueryLowheapInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x049CC735u, "sceKernelApiEvaluationReport", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x071D9804u, "sceKernelApiEvaluationInit", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x0D1D8AC8u, "sceKernelMemmoveWithFill", &sm_memmove_fill, true);
    reg.register_handler("SysMemForKernel", 0x101C3E59u, "sceKernelMemoryCloseSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x1404C1AAu, "sceKernelSetUmdCacheOn", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x181065ABu, "sceKernelMemcpy", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x1F01A9E2u, "sceKernelSysMemRealMemorySize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x1F7F7F40u, "sceKernelApiEvaliationAddData", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x29A5899Bu, "sceKernelSetRebootKernel", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x38495D84u, "sceKernelGetInitialRandomValue", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x39351245u, "sceKernelSetGcovFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x4852F8DDu, "sceKernelSetGprofFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x4EC43DC4u, "sceKernelCallGprofFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x53D50AC2u, "sceKernelPartitionTotalMemSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x719792F1u, "sceKernelMemoryOpenSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x7ECBDBD9u, "sceKernelGetDNAS", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x8A3ACE8Cu, "sceKernelShowBlockList", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x8C0CC205u, "sceKernelGetFilenameBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x9452B542u, "sceKernelGetAWeDramSaveSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x97B18FA8u, "sceKernelCopyGameInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0x9C304ED7u, "sceKernelSetDNAS", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xA0A9185Au, "SysMemUserForUser_D8DE5C1E", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xA262FEF0u, "sceKernelGetAllowReplaceUmd", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xB9F8561Cu, "sceKernelGetMEeDramSaveSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xCBB05241u, "sceKernelSetAllowReplaceUmd", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xCD617A94u, "sceKernelGetGameInfo", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xD2E3A399u, "sceKernelCallGcovFunction", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xDEC0A0D8u, "sceKernelGetCompilerVersion", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xE0058030u, "sceKernelMemoryShrinkSize", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xE0645895u, "sceKernelGetSysmemIdList", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xE40D3A1Du, "sceKernelSetUmdData", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xE9E4D851u, "sceKernelSetFilenameBlock", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xEF2EE8C1u, "sceKernelGetUserSystemLibWork", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xF4390489u, "sceKernelRebootKernel", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xF77D77CBu, "sceKernelSetCompilerVersion", &wc_ok, true);
    reg.register_handler("SysMemForKernel", 0xFE3CF2BCu, "sceKernelGetUsersystemLibWork", &wc_usersys_work, true);
    // ModuleMgrForKernel (41 named APIs)
    // 2026-12-27 stub-target audit (git history, "Seventh
    // milestone"): the five ModuleMgrForKernel aliases that resolve to wc_ok -
    // SearchModuleByName/ByAddress (export NIDs 0xD86DD11B/0x12F99392) and
    // RebootBeforeForKernel/PhaseForKernel/BeforeForUser (0x5FC3B3DA/
    // 0x9B7102E2/0xCC873DFA) - stay safe stubs. Their NIDs are confirmed by
    // uofw/modulemgr_exports.exp, but the evidence set carries no bodies
    // (module.c only has the per-module moduleRebootBefore/moduleRebootPhase
    // pointers at 0x727C/0x7280) and pspmodulemgr_kernel.h documents only
    // SceModuleMgrParam. Search-by-name/address would also need a module
    // registry that mm_load's synthetic UIDs do not populate.
    reg.register_handler("ModuleMgrForKernel", 0x04B7BD22u, "sceKernelSearchModuleByName", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0x23425E93u, "sceKernelLoadModuleVSHPlain", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x437214AEu, "sceKernelLoadModuleWithApitype", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x54D9E02Eu, "sceKernelSearchModuleByAddress", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0x5F0CC575u, "sceKernelRebootBeforeForUser", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0x6DE9FF11u, "sceKernelLoadModuleForLoadExecForUser", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x91B87FAEu, "sceKernelLoadModuleVSHByID", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xABE84F8Au, "sceKernelLoadModuleBufferWithApitype", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xB49FFB9Eu, "sceKernelRebootBeforeForKernel", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0xBA889C07u, "sceKernelLoadModuleBuffer", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xF0CAC59Eu, "sceKernelLoadModuleBufferVSH", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x0CE03872u, "sceKernelLoadModuleForLoadExecVSHMs5", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x25E1F458u, "sceKernelLoadModuleBootInitBtcnf", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x30727524u, "sceKernelLoadModuleForLoadExecNpDrm", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x3E4FEDDCu, "sceKernelLoadModuleToBlock", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x49C5B9E1u, "sceKernelLoadModuleForLoadExecVSHMs2", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x4E62C48Au, "sceKernelLoadModuleBufferForKernel", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x53CA70EEu, "sceKernelLoadModuleBufferForRebootKernel", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x5799EE32u, "sceKernelLoadModuleBufferForExitVSHKernel", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x5C88479Bu, "sceKernelLoadModuleDeci", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x61EC6AB0u, "sceKernelModuleMgrMode", &mm_mode, true);
    reg.register_handler("ModuleMgrForKernel", 0x667C1174u, "sceKernelLoadModuleBufferForExitVSHVSH", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x6723BBFFu, "sceKernelLoadModuleForLoadExecVSHMs1", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x74690AEBu, "sceKernelLoadModuleByIDBootInitConfig", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x853A6C16u, "sceKernelLoadModuleForLoadExecVSHDiscEmu", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x896C15B6u, "sceKernelLoadModuleForLoadExecVSHDiscUpdater", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x92EDEBD0u, "sceKernelLoadModuleForLoadExecVSHDiscDebug", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x939E4270u, "sceKernelLoadModuleForKernel", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0x9F3AD1E9u, "sceKernelLoadModuleBufferForExitGame", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xA40EC254u, "sceKernelSetNpDrmGetModuleKeyFunction", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0xA6E8C1F5u, "sceKernelRebootPhaseForKernel", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0xAB77DC5Au, "sceKernelLoadModuleBootInitConfig", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xB5DDABD3u, "sceKernelLoadModuleBufferForLoadExecBufferVSHUsbWlanDebug", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xC3DDABEFu, "sceKernelNpDrmGetModuleKey", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0xCE70664Bu, "sceKernelLoadModuleBufferForLoadExecBufferVSHUsbWlan", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xE8422026u, "sceKernelLoadModuleForLoadExecVSHMs6", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xECC2EAA9u, "sceKernelLoadModuleForLoadExecVSHMs3", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xEE6E8F49u, "sceKernelStopUnloadSelfModuleWithStatus", &wc_ok, true);
    reg.register_handler("ModuleMgrForKernel", 0xEF7A7F02u, "sceKernelLoadModuleBufferBootInitBtcnf", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xF07E1A2Fu, "sceKernelLoadModuleForLoadExecVSHMs4", &load_module_stand_in, true);
    reg.register_handler("ModuleMgrForKernel", 0xF80F3C96u, "sceKernelLoadModuleBufferBootInitConfig", &load_module_stand_in, true);
    // InterruptManagerForKernel (33 named APIs)
    // 2026-12-27 stub-target audit (git history, "Seventh
    // milestone"): the nine aliases resolving to wc_ok - CallSubIntrHandler,
    // CallUserIntrHandler, QueryIntrHandlerInfo, QueryInterruptManCB,
    // UnSupportIntr, SaveThreadContext, ReleaseContextHooks, GetSyscallRA and
    // QuerySystemCall - stay safe stubs: the uofw evidence set has no
    // interrupt-manager bodies, pspintrman_kernel.h only documents the
    // QuerySystemCall sign convention (usable only with a syscall table
    // AnyPSP does not expose to guests), and ROADMAP.md requires hardware
    // probing instead of invented behavior for undocumented imports.
    reg.register_handler("InterruptManagerForKernel", 0x00B6B0F3u, "QueryInterruptManCB", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x02314986u, "sceKernelCpuEnableIntr", &intr_enable, true);
    reg.register_handler("InterruptManagerForKernel", 0x02475AAFu, "sceKernelIsInterruptOccurred", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x0E224D66u, "SupportIntr", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x0FC68A56u, "sceKernelSetPrimarySyscallHandler", &intr_set_syscall, true);
    reg.register_handler("InterruptManagerForKernel", 0x15894D0Bu, "sceKernelSetUserModeIntrHanlerAcceptable", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x272766F8u, "sceKernelRegisterDebuggerIntrHandler", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x27BC9A45u, "UnSupportIntr", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x2CD783A1u, "RegisterContextHooks", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x2DC9709Bu, "_sceKernelGetCpuClockCounterLow", &intr_clk_low, true);
    reg.register_handler("InterruptManagerForKernel", 0x30C08374u, "sceKernelGetCpuClockCounter", &intr_clk_low, true);
    reg.register_handler("InterruptManagerForKernel", 0x35634A64u, "sceKernelGetCpuClockCounterWide", &intr_clk_wide, true);
    reg.register_handler("InterruptManagerForKernel", 0x43A7BBDCu, "sceKernelSetIntrLogging", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x43CD40EFu, "ReturnToThread", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x468BC716u, "sceKernelGetInterruptExitCount", &intr_exit_cnt, true);
    reg.register_handler("InterruptManagerForKernel", 0x494D6D2Bu, "sceKernelResumeIntr", &intr_resume, true);
    reg.register_handler("InterruptManagerForKernel", 0x55242A8Bu, "ReleaseContextHooks", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x750E2507u, "sceKernelSuspendIntr", &intr_suspend, true);
    reg.register_handler("InterruptManagerForKernel", 0x85F7766Du, "SaveThreadContext", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x8B61808Bu, "sceKernelQuerySystemCall", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0xB386A459u, "sceKernelReleaseDebuggerIntrHandler", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0xB5A15B30u, "sceKernelSetIntrLevel", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0xCDC86B64u, "sceKernelCallSubIntrHandler", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0xD6878EB6u, "sceKernelGetUserIntrStack", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0xE9E652A9u, "_sceKernelGetCpuClockCounterHigh", &intr_clk_high, true);
    reg.register_handler("InterruptManagerForKernel", 0xF4454E44u, "sceKernelCallUserIntrHandler", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0xF4D443F3u, "sceKernelRegisterSystemCallTable", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x07E138EEu, "sceKernelClearIntrLogging", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x20804B41u, "sceKernelGetIntrSyscallFrame", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x36B1EF81u, "sceKernelQueryIntrHandlerInfo", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x7A05D976u, "RegisterSubIntrruptMonitor", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0x7EF7500Fu, "ReleaseSubIntrruptMonitor", &wc_ok, true);
    reg.register_handler("InterruptManagerForKernel", 0xDD55A192u, "sceKernelGetSyscallRA", &wc_ok, true);
    // sceSyscon_driver (150 named APIs)
    // 2026-12-27 stub-target audit (git history, "Seventh
    // milestone"): WriteClock/ReadClock/WriteAlarm/ReadAlarm/BatteryGetInfo -
    // the five sceSyscon aliases that resolve to wc_ok - stay safe stubs: no
    // uofw body, pspsyscon.h does not declare them, and the RTC register
    // format plus the BatteryGetInfo record layout are undocumented (cf. the
    // ROADMAP sceVshHw note).
    reg.register_handler("sceSyscon_driver", 0x00E7B6C2u, "sceSysconCtrlAnalogXYPolling", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x01677F91u, "sceSysconCtrlVoltage", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x081826B4u, "sceSysconSuspend", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x08234E6Du, "sceSysconReceiveSetParam", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x08DA3752u, "sceSysconCtrlTachyonVoltage", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x09721F7Fu, "sceSysconGetPowerStatus", &sc_power_status, true);
    reg.register_handler("sceSyscon_driver", 0x0A771482u, "sceSysconInit", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x0E8560F9u, "sceSysconWlanOn", &sc_wlan_on, true);
    reg.register_handler("sceSyscon_driver", 0x1165C864u, "sceSysconBatteryWriteNVM", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x138747DEu, "sceSysconGetUmdSwitch", &sc_umd_switch, true);
    reg.register_handler("sceSyscon_driver", 0x1602ED0Du, "sceSysconCmdCancel", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x18BFBE65u, "sceSysconCtrlLED", &sc_ctrl_led, true);
    reg.register_handler("sceSyscon_driver", 0x1B17D3E3u, "sceSysconGetTachyonAvcPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x1B60C8ADu, "sceSysconWlanOff", &sc_wlan_off, true);
    reg.register_handler("sceSyscon_driver", 0x284FE366u, "sceSysconBatteryGetLimitTime", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x2B9E6A06u, "sceSysconGetPowerError", &sc_power_error, true);
    reg.register_handler("sceSyscon_driver", 0x2EE82492u, "sceSysconCtrlTachyonWDT", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x32CFD20Fu, "sceSysconIsLowBattery", &sc_is_low_bat, true);
    reg.register_handler("sceSyscon_driver", 0x34C36FF9u, "sceSysconGetDigitalKey", &sc_digital_key, true);
    reg.register_handler("sceSyscon_driver", 0x36E28C5Fu, "sceSysconBatteryAuth", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x373EC933u, "sceSysconBatteryGetElec", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x3987FEA3u, "sceSysconCtrlUsbPower", &sc_ctrl_usb, true);
    reg.register_handler("sceSyscon_driver", 0x3AC3D2A4u, "sceSysconCmdExecAsync", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x3B657A27u, "sceSysconGetTachyonTemp", &sc_temp, true);
    reg.register_handler("sceSyscon_driver", 0x3C6DB1C5u, "sceSysconCtrlTachyonVmePower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x3C739F57u, "sceSysconGetHRPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x3DE38336u, "sceSysconReadPommelReg", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x44439604u, "sceSysconCtrlHRPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x48AB0E44u, "sceSysconGetLeptonPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x4C0EE2FAu, "sceSysconBatteryGetChargeTime", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x4C539345u, "sceSysconBatteryGetTotalElec", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x52B74B6Cu, "sceSysconGetTachyonAwPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x53072985u, "sceSysconSetWlanSwitchCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x56931095u, "sceSysconResume", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x5B9ACC97u, "sceSysconCmdExec", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x5EE92F3Cu, "sceSysconSetDebugHandlers", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x5F19C00Fu, "sceSysconGetLcdPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x5FF1D610u, "sceSysconSetPollingMode", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x628F2351u, "sceSysconGetMsPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x65EB6096u, "sceSysconWriteScratchPad", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x6848D817u, "sceSysconSetUmdSwitchCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x68EF0BEFu, "sceSysconBatteryReadNVM", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x6A53F3F8u, "sceSysconBatteryGetStatusCap", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x6C911742u, "sceSysconWriteAlarm", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7016161Cu, "sceSysconGetWlanPowerStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x70C10E61u, "sceSysconBatteryGetTemp", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x71135D7Du, "sceSysconBatteryGetFullCap", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x71AE1BCEu, "sceSysconGetHRPowerStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7479DB05u, "sceSysconSetHoldSwitchCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x75025299u, "sceSysconBatteryGetStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x75D22BF8u, "sceSysconBatteryGetElecAD", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7A805EE4u, "sceSysconReadAlarm", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7BCC5EAEu, "sceSysconGetTimeStamp", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7BE86143u, "sceSysconMsOff", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7CBD4522u, "sceSysconBatteryGetIFC", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7EC5A957u, "sceSysconGetBaryonVersion", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x806D4D6Cu, "sceSysconWritePolestarReg", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x82861DE2u, "sceSysconBatteryGetRCap", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x86D4CAD8u, "sceSysconGetBaryonStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x87671B18u, "sceSysconBatteryGetVoltAD", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x876CA580u, "sceSysconBatteryGetCap", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x882F0AABu, "sceSysconGetTachyonWDTStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x8A4519F5u, "sceSysconCtrlLeptonPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x8BDEBB1Eu, "sceSysconBatteryGetVolt", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x8CBC7987u, "sceSysconResetDevice", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x8DDA4CA6u, "sceSysconGetTachyonVmePowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x91E183CBu, "sceSysconPowerSuspend", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x92D16FC7u, "sceSysconEnd", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x9478F399u, "sceSysconCtrlLcdPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x992C22C2u, "sceSysconSendSetParam", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x99BBB24Cu, "sceSysconCtrlMsPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xA068B3D0u, "sceSysconSetAlarmCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xA9AEF39Fu, "sceSysconGetWakeUpReq", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xAD555CE5u, "sceSysconSetLowBatteryCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xB2558E37u, "sceSysconCtrlTachyonAwPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xB5105D51u, "sceSysconBatteryGetCycle", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xB71B98A8u, "sceSysconBatteryGetTempAD", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xB8919D79u, "sceSysconMsOn", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xBDA16E46u, "sceSysconGetWlanSwitch", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xBE27FE66u, "sceSysconCtrlPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xC4D66C1Du, "sceSysconReadClock", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xC5075828u, "sceSysconForbidChargeBattery", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xC7634A7Au, "sceSysconWriteClock", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xC8439C57u, "sceSysconPowerStandby", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xC8D97773u, "_sceSysconGetBaryonTimeStamp", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xCC04A978u, "sceSysconGetWlanLedCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xD1B501E8u, "sceSysconWritePommelReg", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xD5340103u, "sceSysconBatteryGetSerial", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xD8471760u, "sceSysconReadPolestarReg", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE00BFC9Eu, "_sceSysconGetBaryonVersion", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE0DDFE18u, "sceSysconGetHPConnect", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE20D08FEu, "sceSysconIsAcSupplied", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE448FD3Fu, "sceSysconBatteryNop", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE540E532u, "sceSysconSetAcSupplyCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE5E35721u, "sceSysconCtrlTachyonAvcPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE6B74CB9u, "sceSysconNop", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE7E87741u, "sceSysconGetPommelVersion", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xEA5B9823u, "sceSysconIsAlarmed", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xEAB13FBEu, "sceSysconPermitChargeBattery", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xEB277C88u, "sceSysconReadScratchPad", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xEC0DE439u, "sceSysconGetPowerSwitch", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xEC37C549u, "sceSysconGetWlanPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xEE81C5B1u, "sceSysconGetUsbPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF0ED3255u, "sceSysconCtrlWlanPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF281805Du, "sceSysconSetPowerSwitchCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF350F666u, "sceSysconCmdSync", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF6BB4649u, "sceSysconGetHoldSwitch", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF775BC34u, "sceSysconGetWakeUpFactor", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF9193EC3u, "sceSysconSetWlanPowerCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xFA4C4518u, "sceSysconBatteryGetInfo", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xFB148FB6u, "sceSysconGetPolestarVersion", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xFC32141Au, "sceSysconGetPowerSupplyStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x04EEFD03u, "sceSysconSetHddPowerCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x051186F3u, "sceSysconGetHddPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x05727A0Bu, "sceSysconGetGSensorCarib", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x07A0C260u, "sceSysconWriteGSensorReg", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x09076E54u, "sceSysconGetBattVoltAD", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x19D5A97Au, "sceSysconCtrlCharge", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x1A08CD66u, "sceSysconCtrlDvePower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x204F23FFu, "sceSysconGetBaryonStatus2", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x25F47F96u, "sceSysconGetVideoCable", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x3357EE5Cu, "sceSysconIsFalling", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x38DA2411u, "sceSysconGetBattVolt", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x3AB3AEEFu, "sceSysconReadGSensorReg", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x565EF519u, "sceSysconGetFallingDetectTime", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x56A73EDDu, "sceSysconGetBtPowerStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x58531E69u, "sceSysconSetGSensorCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x59CD0449u, "sceSysconGetGValue", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x610E0FD5u, "sceSysconGetNandPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x64FA0B22u, "_sceSysconGetUsbPowerType", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x72EDA9AFu, "sceSysconGetGSensorVersion", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x7C8A5503u, "sceSysconGetScvCode", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x805180D1u, "sceSysconSetHRPowerCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x88FDB279u, "sceSysconSetBtSwitchCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x8EDF1AD7u, "sceSysconGetBtPowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x93A3B23Eu, "sceSysconSetGSensorCarib", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x9C4266FCu, "sceSysconCtrlBtPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0x9E6E060Fu, "sceSysconSetAffirmativeRertyMode", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xA6776FB4u, "sceSysconGetBtSwitch", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xA80D6AC6u, "sceSysconCtrlNandPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xA8E34316u, "sceSysconSetHRWakeupCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xA975F224u, "sceSysconCtrlHddPower", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xAA1B32D4u, "sceSysconSetAcSupply2Callback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xBAAECDF8u, "sceSysconSetBtPowerCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xBBFB70C0u, "sceSysconSetHPConnectCallback", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xC68F1573u, "sceSysconCtrlGSensor", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xCE76F93Eu, "sceSysconGetDvePowerCtrl", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xE9FF8226u, "sceSysconSetUSBStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF953EF93u, "sceSysconGetHRWakeupStatus", &wc_ok, true);
    reg.register_handler("sceSyscon_driver", 0xF9FDAFA5u, "sceSysconGetHddPowerStatus", &wc_ok, true);
}

} // namespace anypsp::prx
