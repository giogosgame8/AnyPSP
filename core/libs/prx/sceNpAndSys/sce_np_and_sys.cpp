#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace anypsp::prx {
namespace {

// Clean-room offline/non-privileged HLE handlers for PSN (sceNp/sceNpAuth/sceNpMatching2),
// scePauth, sceResmgr, SystemCtrlForKernel/User, SysclibForUser, and ArkCtrl.
// Uses explicit public NIDs for modules whose firmware NIDs are non-SHA1.
void np_sys_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void np_sys_offline(CpuContext* ctx) { ctx->r[2] = 0x80550504u; }

// Nobody is signed in to the PlayStation Network, and no account or ticket is made up. Errors by their names in PPSSPP.
constexpr uint32_t kNpBadArgument = 0x80550003u, kNpAuthBadArgument = 0x80550311u, kNpAuthUnknown = 0x80550480u,
                   kNpNotSignedIn = 0x8055050Bu;

void np_not_signed_in(CpuContext* ctx) { ctx->r[2] = kNpNotSignedIn; }
bool usable(uint32_t address) { return address != 0 && address % 4u == 0; }

// The age and the limits belong to the account.
void sceNpGetContentRatingFlag(CpuContext* ctx) {
    ctx->r[2] = usable(ctx->r[4]) && usable(ctx->r[5]) ? kNpNotSignedIn : kNpBadArgument;
}
void sceNpGetChatRestrictionFlag(CpuContext* ctx) { ctx->r[2] = usable(ctx->r[4]) ? kNpNotSignedIn : kNpBadArgument; }
/// Would ask Sony's server for a ticket and then call the program back.
void sceNpAuthCreateStartRequest(CpuContext* ctx) { ctx->r[2] = usable(ctx->r[4]) ? kNpNotSignedIn : kNpAuthBadArgument; }
/// PPSSPP gives the same without a user name.
void sceNpAuthGetTicket(CpuContext* ctx) { ctx->r[2] = ctx->r[5] != 0 ? kNpAuthUnknown : kNpAuthBadArgument; }

// Tickets of the PlayStation Network. Limits, order of the checks and errors as recordings of a
// PSP show them (pspautotests net/npauth/ticketparam).
constexpr uint32_t kTicketNoCookie = 0x8055030Fu, kTicketVersion = 0x80550310u, kTicketNoSuchParam = 0x80550503u,
                   kTicketSize = 0x80550505u, kTicketDamaged = 0x80550603u;
constexpr uint32_t kTicketTextRoom = 256;

/// Copies one value of a ticket, whose numbers are big-endian, to a buffer of kTicketTextRoom bytes.
void read_ticket_value(GuestMemory& mem, uint32_t type, uint32_t value, uint32_t length, uint32_t buffer) {
    enum Type : uint32_t { Empty = 0, Number32 = 1, Number64 = 2, Text = 4, Date = 7, Bytes = 8, Pair = 0x3011 };
    if (type == Empty) return; // the buffer keeps what the value before it left there
    for (uint32_t i = 0; i < kTicketTextRoom; ++i) mem.write_u8(buffer + i, 0);
    const auto reversed = [&](uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) mem.write_u8(buffer + i, mem.read_u8(value + count - 1u - i));
    };
    switch (type) {
    case Number32: reversed(4); break;
    case Number64:
    case Date: reversed(8); break;
    case Text:
    case Bytes:
        for (uint32_t i = 0; i < std::min(length, kTicketTextRoom - 1u); ++i)
            mem.write_u8(buffer + i, mem.read_u8(value + i));
        break;
    case Pair:
        reversed(2);
        for (uint32_t i = 2; i < 4u; ++i) mem.write_u8(buffer + i, mem.read_u8(value + i));
        break;
    default: break;
    }
}

uint32_t ticket_param(GuestMemory& mem, uint32_t ticket, uint32_t size, uint32_t param, uint32_t buffer) {
    constexpr uint32_t kSmallest = 4, kLargest = 0x10000, kCookie = 11, kSection = 0x3000, kHeader = 12;
    constexpr std::array<uint32_t, kCookie> kTypes = {8, 1, 7, 7, 2, 4, 8, 4, 8, 1, 7};
    const auto big16 = [&](uint32_t at) { return uint32_t{mem.read_u8(ticket + at)} << 8 | mem.read_u8(ticket + at + 1u); };
    for (uint32_t i = 0; i < kTicketTextRoom; ++i) mem.write_u8(buffer + i, 0);
    if (size < kSmallest || size > kLargest) return kTicketSize;
    if (param > kCookie) return kTicketNoSuchParam;
    const uint32_t major = big16(0) >> 12, minor = big16(0) & 0xFFu;
    if (!(major == 2u && minor == 1u) && !(major == 3u && minor == 0u)) return kTicketVersion;
    if (param == kCookie) return kTicketNoCookie;
    if (size < kHeader || big16(8) != kSection) return kTicketDamaged;
    uint32_t at = kHeader;
    for (uint32_t i = 0; i <= param; ++i) {
        if (at + 4u > size) return kTicketDamaged;
        const uint32_t type = big16(at), length = big16(at + 2u);
        at += 4u;
        if (at + length > size) return kTicketDamaged;
        read_ticket_value(mem, type, ticket + at, length, buffer);
        if (type != kTypes[i]) return kTicketDamaged;
        at += length;
    }
    return 0u;
}

// int sceNpAuthGetTicketParam(const void* ticket, int size, int param, void* buffer)
void sceNpAuthGetTicketParam(CpuContext* ctx) {
    ctx->r[2] = ticket_param(*ctx->mem, ctx->r[4], ctx->r[5], ctx->r[6], ctx->r[7]);
}

} // namespace

void register_sce_np_and_sys(nid::NidRegistry& reg) {
    reg.stands_for_missing(&np_sys_ok);
    // ArkCtrl (4 APIs)
    reg.register_handler("ArkCtrl", 0xB00B1E55u, "sctrlArkGetConfig", &np_sys_ok, true);
    reg.register_handler("ArkCtrl", 0x6EAFC03Du, "sctrlArkSetConfig", &np_sys_ok, true);
    reg.register_handler("ArkCtrl", 0x8476E2F1u, "sctrlArkExitLauncher", &np_sys_ok, true);
    reg.register_handler("ArkCtrl", 0x65C8280Fu, "sctrlArkIsLauncher", &np_sys_ok, true);
    // SysclibForUser (6 APIs)
    reg.register_handler("SysclibForUser", 0x4C0FE24Cu, "user_malloc", &np_sys_ok, true);
    reg.register_handler("SysclibForUser", 0xA65E8BC4u, "oe_free", &np_sys_ok, true);
    reg.register_handler("SysclibForUser", 0xB19C939Au, "user_memalign", &np_sys_ok, true);
    reg.register_handler("SysclibForUser", 0xBC7554DFu, "strcasecmp", &np_sys_ok, true);
    reg.register_handler("SysclibForUser", 0xAC7554DFu, "strncasecmp", &np_sys_ok, true);
    reg.register_handler("SysclibForUser", 0x7F8A6F23u, "bcmp", &np_sys_ok, true);
    // SystemCtrlForKernel (34 APIs)
    reg.register_handler("SystemCtrlForKernel", 0x1C90BECBu, "sctrlHENSetStartModuleHandler", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x78E46415u, "sctrlHENFindDriver", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x159AF5CCu, "sctrlHENFindFunction", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x72F47790u, "sctrlHookImportByNID", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xF988C1DCu, "sctrlHENPatchSyscall", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x56CEAF00u, "sctrlKernelQuerySystemCall", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xB00B1E55u, "sctrlArkGetConfig", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x16C3B7EEu, "sctrlSEGetConfig", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xBA21998Eu, "sctrlSEGetUmdFile", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x5A35C948u, "sctrlSESetUmdFile", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x70B92B45u, "sctrlSEGetBootConfFileIndex", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xBC939DC1u, "sctrlSESetBootConfFileIndex", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x31C6160Du, "sctrlSESetDiscType", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xB47C9D77u, "sctrlSEGetVersion", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x1090A2E1u, "sctrlHENGetVersion", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x5328B431u, "sctrlHENGetMinorVersion", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x22A45DB7u, "sctrlHENIsToolKit", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xEB74FE45u, "sctrlKernelSetUserLevel", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x2D10FB28u, "sctrlKernelLoadExecVSHWithApitype", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xABA7F1B0u, "sctrlKernelLoadExecVSHMs2", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xAF22D576u, "sctrlKernelLoadExecVSHEf2", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x2794CCF4u, "sctrlKernelExitVSH", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xF9584CADu, "oe_malloc", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xA65E8BC4u, "oe_free", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x869F24E9u, "hookImportByNID", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x1DDDAD0Cu, "sctrlSESetConfig", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x16100529u, "LZ4_decompress_fast", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x76C382FFu, "lzo1x_decompress", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x17691875u, "sctrlFlushCache", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x221400A6u, "sctrlSetStartModuleExtra", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x23833651u, "sctrlGetThreadUIDByName", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xD67E7551u, "sctrlSEGetConfigInternal", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0xDB39A3ECu, "sctrlHENHijackFunction", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForKernel", 0x18B687A6u, "sctrlHENGetRebootexConfig", &np_sys_ok, true);
    // SystemCtrlForUser (18 APIs)
    reg.register_handler("SystemCtrlForUser", 0x159AF5CCu, "sctrlHENFindFunction", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x2D10FB28u, "sctrlKernelLoadExecVSHWithApitype", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x5328B431u, "sctrlHENGetMinorVersion", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x5A35C948u, "sctrlSESetUmdFile", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0xBC939DC1u, "sctrlSESetBootConfFileIndex", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0xB00B1E55u, "sctrlArkGetConfig", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x2794CCF4u, "sctrlKernelExitVSH", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x1090A2E1u, "sctrlHENGetVersion", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x16C3B7EEu, "sctrlSEGetConfig", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x1DDDAD0Cu, "sctrlSESetConfig", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0xBA21998Eu, "sctrlSEGetUmdFile", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x70B92B45u, "sctrlSEGetBootConfFileIndex", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x17691875u, "sctrlFlushCache", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x1C90BECBu, "sctrlHENSetStartModuleHandler", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x22A45DB7u, "sctrlHENIsToolKit", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0x72F47790u, "sctrlHookImportByNID", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0xB47C9D77u, "sctrlSEGetVersion", &np_sys_ok, true);
    reg.register_handler("SystemCtrlForUser", 0xDB39A3ECu, "sctrlHENHijackFunction", &np_sys_ok, true);
    // sceNp
    reg.register_handler("sceNp", 0x857B47D3u, "sceNpInit", &np_sys_ok, true);
    reg.register_handler("sceNp", 0x37E1E274u, "sceNpTerm", &np_sys_ok, true);
    reg.register_handler("sceNp", 0x4B5C71C8u, "sceNpGetOnlineId", &np_not_signed_in, true);
    reg.register_handler("sceNp", 0x633B5F71u, "sceNpGetNpId", &np_not_signed_in, true);
    reg.register_handler("sceNp", 0x7E0864DFu, "sceNpGetUserProfile", &np_not_signed_in, true);
    reg.register_handler("sceNp", 0xA0BE3C4Bu, "sceNpGetAccountRegion", &np_not_signed_in, true);
    reg.register_handler("sceNp", 0xCDCC21D3u, "sceNpGetMyLanguages", &np_not_signed_in, true);
    reg.register_handler("sceNp", 0xBB069A87u, "sceNpGetContentRatingFlag", &sceNpGetContentRatingFlag, true);
    reg.register_handler("sceNp", 0x1D60AE4Bu, "sceNpGetChatRestrictionFlag", &sceNpGetChatRestrictionFlag, true);
    // sceNpAuth. Ending a request succeeds in PPSSPP also when there is none.
    reg.register_handler("sceNpAuth", 0xCD86A656u, "sceNpAuthCreateStartRequest", &sceNpAuthCreateStartRequest, true);
    reg.register_handler("sceNpAuth", 0x3F1C1F70u, "sceNpAuthGetTicket", &sceNpAuthGetTicket, true);
    reg.register_handler("sceNpAuth", 0xD99455DDu, "sceNpAuthAbortRequest", &np_sys_ok, true);
    reg.register_handler("sceNpAuth", 0x72BB0467u, "sceNpAuthDestroyRequest", &np_sys_ok, true);
    reg.register_handler("sceNpAuth", 0x5A3CB57Au, "sceNpAuthGetTicketParam", &sceNpAuthGetTicketParam, true);
    reg.register_handler("sceNpAuth", 0xA1DE86F8u, "sceNpAuthInit", &np_sys_ok, true);
    reg.register_handler("sceNpAuth", 0x4EC1F667u, "sceNpAuthTerm", &np_sys_ok, true);
    reg.register_handler("sceNpAuth", 0x75FB0AE3u, "sceNpAuthGetEntitlementIdList", &np_not_signed_in, true);
    // sceNpMatching2: nothing here works yet
    reg.register_handler("sceNpMatching2", 0x2E61F6E1u, "sceNpMatching2Init", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x8BF37D8Cu, "sceNpMatching2Term", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x5030CC53u, "sceNpMatching2CreateContext", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x190FF903u, "sceNpMatching2ContextStart", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x2B3892FCu, "sceNpMatching2ContextStop", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x3DE70241u, "sceNpMatching2DestroyContext", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x22F38DAFu, "sceNpMatching2GetMemoryStat", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0xA3C298D1u, "sceNpMatching2RegisterSignalingCallback", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0xF47342FCu, "sceNpMatching2GetServerIdListLocal", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x4EE3A8ECu, "sceNpMatching2GetServerInfo", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0xC870535Au, "sceNpMatching2LeaveRoom", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0xAAD0946Au, "sceNpMatching2CreateJoinRoom", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x81C13E6Du, "sceNpMatching2SearchRoom", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x55F7837Fu, "sceNpMatching2SendRoomChatMessage", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x12C5A111u, "sceNpMatching2GetRoomDataExternalList", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x6D6D0C75u, "sceNpMatching2SignalingGetConnectionStatus", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x7BBFC427u, "sceNpMatching2JoinRoom", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0x97529ECCu, "sceNpMatching2KickoutRoomMember", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0xA53E7C69u, "sceNpMatching2GetWorldInfoList", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0xE6C93DBDu, "sceNpMatching2SetRoomDataInternal", &np_sys_offline, false);
    reg.register_handler("sceNpMatching2", 0xFADBA9DBu, "sceNpMatching2AbortRequest", &np_sys_offline, false);
}

} // namespace anypsp::prx
