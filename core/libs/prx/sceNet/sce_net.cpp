#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdio>

namespace anypsp::prx {
namespace {

void sceNetInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetFreeThreadinfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetThreadAbort(CpuContext* ctx) { ctx->r[2] = 0; }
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

void sceNetInetInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetGetErrno(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetClose(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetRecv(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetSend(CpuContext* ctx) { ctx->r[2] = ctx->r[6]; }
void sceNetInetSetsockopt(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetGetsockopt(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetSocket(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetInetConnect(CpuContext* ctx) { ctx->r[2] = 0xFFFFFFFFu; } // offline
void sceNetInetBind(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetListen(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetAccept(CpuContext* ctx) { ctx->r[2] = 0xFFFFFFFFu; }
void sceNetInetSelect(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetGetsockname(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetGetpeername(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetSendto(CpuContext* ctx) { ctx->r[2] = ctx->r[6]; }
void sceNetInetRecvfrom(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetInetAton(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetShutdown(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetSendmsg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetInetAddr(CpuContext* ctx) { ctx->r[2] = 0xFFFFFFFFu; }
void sceNetInetInetNtop(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetInetInetPton(CpuContext* ctx) { ctx->r[2] = 0; }

void sceNetResolverInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetResolverTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetResolverCreate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetResolverDelete(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetResolverStartNtoA(CpuContext* ctx) { ctx->r[2] = 0x80410401u; } // offline
void sceNetResolverStartAtoN(CpuContext* ctx) { ctx->r[2] = 0x80410401u; } // offline
void sceNetResolverStop(CpuContext* ctx) { ctx->r[2] = 0; }

void sceNetApctlInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlDisconnect(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlConnect(CpuContext* ctx) { ctx->r[2] = 0x80410A04u; } // offline
void sceNetApctlGetState(CpuContext* ctx) { ctx->r[2] = 0; } // Disconnected
void sceNetApctlGetInfo(CpuContext* ctx) { ctx->r[2] = 0x80410A04u; } // not connected

// Additional sceNet
void sceNetGetMallocStat(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4] + 0, 0x20000u); // pool
        ctx->mem->write_u32(ctx->r[4] + 4, 0x20000u); // maximum
        ctx->mem->write_u32(ctx->r[4] + 8, 0x20000u); // free
    }
    ctx->r[2] = 0;
}

// Additional sceNetApctl
void sceNetApctlAddHandler(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetApctlAddInternal03Handler(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetApctlAddInternalHandler(CpuContext* ctx) { ctx->r[2] = 1; }
void sceNetApctlDelHandler(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlDelInternal03Handler(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlDelInternalHandler(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlGetBSSDescEntry(CpuContext* ctx) { ctx->r[2] = 0x80410A04u; }
void sceNetApctlGetBSSDescEntry2(CpuContext* ctx) { ctx->r[2] = 0x80410A04u; }
void sceNetApctlGetBSSDescEntryUser(CpuContext* ctx) { ctx->r[2] = 0x80410A04u; }
void sceNetApctlGetBSSDescIDList(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], 0);
    ctx->r[2] = 0;
}
void sceNetApctlGetBSSDescIDList2(CpuContext* ctx) { sceNetApctlGetBSSDescIDList(ctx); }
void sceNetApctlGetBSSDescIDListUser(CpuContext* ctx) { sceNetApctlGetBSSDescIDList(ctx); }
void sceNetApctlScan(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlScanSSID2(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetApctlScanUser(CpuContext* ctx) { ctx->r[2] = 0; }

// Additional sceNetResolver
void sceNetResolverPollAsync(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetResolverStartAtoNAsync(CpuContext* ctx) { ctx->r[2] = 0x80410401u; }
void sceNetResolverStartNtoAAsync(CpuContext* ctx) { ctx->r[2] = 0x80410401u; }
void sceNetResolverWaitAsync(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_net(nid::NidRegistry& reg) {
    reg.register_by_name("sceNet", "sceNetInit", &sceNetInit, true);
    reg.register_by_name("sceNet", "sceNetTerm", &sceNetTerm, true);
    reg.register_by_name("sceNet", "sceNetFreeThreadinfo", &sceNetFreeThreadinfo, true);
    reg.register_by_name("sceNet", "sceNetThreadAbort", &sceNetThreadAbort, true);
    reg.register_by_name("sceNet", "sceNetEtherNtostr", &sceNetEtherNtostr, true);
    reg.register_by_name("sceNet", "sceNetEtherStrton", &sceNetEtherStrton, true);
    reg.register_by_name("sceNet", "sceNetGetLocalEtherAddr", &sceNetGetLocalEtherAddr, true);
    reg.register_by_name("sceNetInet", "sceNetInetInit", &sceNetInetInit, true);
    reg.register_by_name("sceNetInet", "sceNetInetTerm", &sceNetInetTerm, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetErrno", &sceNetInetGetErrno, true);
    reg.register_by_name("sceNetInet", "sceNetInetClose", &sceNetInetClose, true);
    reg.register_by_name("sceNetInet", "sceNetInetRecv", &sceNetInetRecv, true);
    reg.register_by_name("sceNetInet", "sceNetInetSend", &sceNetInetSend, true);
    reg.register_by_name("sceNetInet", "sceNetInetSetsockopt", &sceNetInetSetsockopt, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetsockopt", &sceNetInetGetsockopt, true);
    reg.register_by_name("sceNetInet", "sceNetInetSocket", &sceNetInetSocket, true);
    reg.register_by_name("sceNetInet", "sceNetInetConnect", &sceNetInetConnect, true);
    reg.register_by_name("sceNetInet", "sceNetInetBind", &sceNetInetBind, true);
    reg.register_by_name("sceNetInet", "sceNetInetListen", &sceNetInetListen, true);
    reg.register_by_name("sceNetInet", "sceNetInetAccept", &sceNetInetAccept, true);
    reg.register_by_name("sceNetInet", "sceNetInetSelect", &sceNetInetSelect, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetsockname", &sceNetInetGetsockname, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetpeername", &sceNetInetGetpeername, true);
    reg.register_by_name("sceNetInet", "sceNetInetSendto", &sceNetInetSendto, true);
    reg.register_by_name("sceNetInet", "sceNetInetRecvfrom", &sceNetInetRecvfrom, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetAton", &sceNetInetInetAton, true);
    reg.register_by_name("sceNetInet", "sceNetInetShutdown", &sceNetInetShutdown, true);
    reg.register_by_name("sceNetInet", "sceNetInetSendmsg", &sceNetInetSendmsg, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetAddr", &sceNetInetInetAddr, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetNtop", &sceNetInetInetNtop, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetPton", &sceNetInetInetPton, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverInit", &sceNetResolverInit, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverTerm", &sceNetResolverTerm, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverCreate", &sceNetResolverCreate, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverDelete", &sceNetResolverDelete, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartNtoA", &sceNetResolverStartNtoA, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartAtoN", &sceNetResolverStartAtoN, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStop", &sceNetResolverStop, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlInit", &sceNetApctlInit, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlTerm", &sceNetApctlTerm, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDisconnect", &sceNetApctlDisconnect, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlConnect", &sceNetApctlConnect, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetState", &sceNetApctlGetState, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetInfo", &sceNetApctlGetInfo, true);
    reg.register_by_name("sceNet", "sceNetGetMallocStat", &sceNetGetMallocStat, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddHandler", &sceNetApctlAddHandler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddInternal03Handler", &sceNetApctlAddInternal03Handler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddInternalHandler", &sceNetApctlAddInternalHandler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelHandler", &sceNetApctlDelHandler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelInternal03Handler", &sceNetApctlDelInternal03Handler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelInternalHandler", &sceNetApctlDelInternalHandler, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescEntry", &sceNetApctlGetBSSDescEntry, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescEntry2", &sceNetApctlGetBSSDescEntry2, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescEntryUser", &sceNetApctlGetBSSDescEntryUser, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescIDList", &sceNetApctlGetBSSDescIDList, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescIDList2", &sceNetApctlGetBSSDescIDList2, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescIDListUser", &sceNetApctlGetBSSDescIDListUser, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlScan", &sceNetApctlScan, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlScanSSID2", &sceNetApctlScanSSID2, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlScanUser", &sceNetApctlScanUser, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverPollAsync", &sceNetResolverPollAsync, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartAtoNAsync", &sceNetResolverStartAtoNAsync, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartNtoAAsync", &sceNetResolverStartNtoAAsync, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverWaitAsync", &sceNetResolverWaitAsync, true);
}

} // namespace anypsp::prx
