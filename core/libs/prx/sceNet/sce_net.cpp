#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdio>

namespace anypsp::prx {
namespace {

constexpr uint32_t kBadPointer = 0x80410103u, kNoSuchThread = 0x80410104u;
constexpr uint32_t kPoolHeader = 0x20;
uint32_t g_pool_size = 0;
bool g_initialized = false;

void sceNetInit(CpuContext* ctx) {
    g_initialized = true;
    g_pool_size = ctx->r[4] > kPoolHeader ? ctx->r[4] - kPoolHeader : 0u;
    ctx->r[2] = 0;
}
void sceNetTerm(CpuContext* ctx) {
    g_initialized = false;
    inet::forget_all_threads();
    ctx->r[2] = 0;
}
void sceNetFreeThreadinfo(CpuContext* ctx) {
    const uint32_t thread = ctx->r[4];
    if (!thread_exists(thread)) { ctx->r[2] = kNoSuchThread; return; }
    inet::forget_thread(thread);
    ctx->r[2] = 0;
}
void sceNetThreadAbort(CpuContext* ctx) {
    const uint32_t thread = ctx->r[4];
    if (!thread_exists(thread)) { ctx->r[2] = kNoSuchThread; return; }
    inet::abort_thread(ctx, thread);
    ctx->r[2] = 0;
}
/// Writes the address as text and returns its length.
void sceNetEtherNtostr(CpuContext* ctx) {
    const uint32_t from = ctx->r[4], to = ctx->r[5];
    ctx->r[2] = 0;
    if (!ctx->mem || from == 0 || to == 0) return;
    uint8_t mac[6]{};
    ctx->mem->read_block(from, mac, sizeof(mac));
    char text[18]{};
    std::snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    ctx->mem->write_block(to, text, sizeof(text));
    ctx->r[2] = sizeof(text) - 1;
}

/// Takes two digits, leaves out a character, and so on, whatever is there: also after the end of
/// the text. The result is the last number.
void sceNetEtherStrton(CpuContext* ctx) {
    const uint32_t from = ctx->r[4], to = ctx->r[5];
    ctx->r[2] = 0;
    if (!ctx->mem || from == 0 || to == 0) return;
    const auto digit = [&](uint32_t address) -> uint32_t {
        constexpr uint32_t kNoDigit = 9999999; // as recordings of a PSP show
        const uint8_t c = ctx->mem->read_u8(address);
        if (c >= '0' && c <= '9') return c - uint32_t{'0'};
        if (c >= 'a' && c <= 'z') return c - uint32_t{'a'} + 10u;
        if (c >= 'A' && c <= 'Z') return c - uint32_t{'A'} + 10u;
        return kNoDigit;
    };
    for (uint32_t i = 0; i < 6u; ++i) {
        ctx->r[2] = digit(from + i * 3u) * 16u + digit(from + i * 3u + 1u);
        ctx->mem->write_u8(to + i, static_cast<uint8_t>(ctx->r[2]));
    }
}
void sceNetGetLocalEtherAddr(CpuContext* ctx) {
    // It is not known before the radio has been used.
    if (!adhoc::radio_used()) { ctx->r[2] = 0x80410180u; return; }
    if (ctx->mem && ctx->r[4]) adhoc::write_mac(*ctx->mem, ctx->r[4], adhoc::local_mac());
    ctx->r[2] = 0;
}


/// The library's memory is here outside of the guest's, so all of it is free.
void sceNetGetMallocStat(CpuContext* ctx) {
    const uint32_t to = ctx->r[4];
    if (to == 0) { ctx->r[2] = kBadPointer; return; }
    for (uint32_t i = 0; i < 3u; ++i) ctx->mem->write_u32(to + i * 4u, g_pool_size); // size, most in use, free
    ctx->r[2] = 0;
}

// Only for the kernel's own libraries.
void sceNetApctlAddInternal03Handler(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetApctlAddInternalHandler(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetApctlDelInternal03Handler(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlDelInternalHandler(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

bool inet::net_initialized() { return g_initialized; }

void register_sce_net(nid::NidRegistry& reg) {
    inet::register_inet(reg);
    inet::register_apctl(reg);
    inet::register_resolver(reg);
    reg.register_by_name("sceNet", "sceNetInit", &sceNetInit, true);
    reg.register_by_name("sceNet", "sceNetTerm", &sceNetTerm, true);
    reg.register_by_name("sceNet", "sceNetFreeThreadinfo", &sceNetFreeThreadinfo, true);
    reg.register_by_name("sceNet", "sceNetThreadAbort", &sceNetThreadAbort, true);
    reg.register_by_name("sceNet", "sceNetEtherNtostr", &sceNetEtherNtostr, true);
    reg.register_by_name("sceNet", "sceNetEtherStrton", &sceNetEtherStrton, true);
    reg.register_by_name("sceNet", "sceNetGetLocalEtherAddr", &sceNetGetLocalEtherAddr, true);
    reg.register_by_name("sceNet", "sceNetGetMallocStat", &sceNetGetMallocStat, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddInternal03Handler", &sceNetApctlAddInternal03Handler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddInternalHandler", &sceNetApctlAddInternalHandler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelInternal03Handler", &sceNetApctlDelInternal03Handler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelInternalHandler", &sceNetApctlDelInternalHandler, true);
}

} // namespace anypsp::prx
