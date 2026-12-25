#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

// Clean-room offline/non-privileged HLE handlers for PSN (sceNp/sceNpAuth/sceNpMatching2),
// scePauth, sceResmgr, SystemCtrlForKernel/User, SysclibForUser, and ArkCtrl.
// Uses explicit public NIDs for modules whose firmware NIDs are non-SHA1.
void np_sys_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void np_sys_offline(CpuContext* ctx) { ctx->r[2] = 0x80550504u; }

} // namespace

void register_sce_np_and_sys(nid::NidRegistry& reg) {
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
    // sceNp (5 APIs)
    reg.register_handler("sceNp", 0x4B5C71C8u, "sceNpGetOnlineId", &np_sys_offline, true);
    reg.register_handler("sceNp", 0x633B5F71u, "sceNpGetNpId", &np_sys_offline, true);
    reg.register_handler("sceNp", 0x7E0864DFu, "sceNpGetUserProfile", &np_sys_offline, true);
    reg.register_handler("sceNp", 0xA0BE3C4Bu, "sceNpGetAccountRegion", &np_sys_offline, true);
    reg.register_handler("sceNp", 0xCDCC21D3u, "sceNpGetMyLanguages", &np_sys_offline, true);
    // sceNpAuth (2 APIs)
    reg.register_handler("sceNpAuth", 0x5A3CB57Au, "sceNpAuthGetTicketParam", &np_sys_offline, true);
    reg.register_handler("sceNpAuth", 0x75FB0AE3u, "sceNpAuthGetEntitlementIdList", &np_sys_offline, true);
    // sceNpMatching2 (21 APIs)
    reg.register_handler("sceNpMatching2", 0x2E61F6E1u, "sceNpMatching2Init", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x8BF37D8Cu, "sceNpMatching2Term", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x5030CC53u, "sceNpMatching2CreateContext", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x190FF903u, "sceNpMatching2ContextStart", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x2B3892FCu, "sceNpMatching2ContextStop", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x3DE70241u, "sceNpMatching2DestroyContext", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x22F38DAFu, "sceNpMatching2GetMemoryStat", &np_sys_offline, true);
    reg.register_handler("sceNpMatching2", 0xA3C298D1u, "sceNpMatching2RegisterSignalingCallback", &np_sys_offline, true);
    reg.register_handler("sceNpMatching2", 0xF47342FCu, "sceNpMatching2GetServerIdListLocal", &np_sys_offline, true);
    reg.register_handler("sceNpMatching2", 0x4EE3A8ECu, "sceNpMatching2GetServerInfo", &np_sys_offline, true);
    reg.register_handler("sceNpMatching2", 0xC870535Au, "sceNpMatching2LeaveRoom", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0xAAD0946Au, "sceNpMatching2CreateJoinRoom", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x81C13E6Du, "sceNpMatching2SearchRoom", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x55F7837Fu, "sceNpMatching2SendRoomChatMessage", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x12C5A111u, "sceNpMatching2GetRoomDataExternalList", &np_sys_offline, true);
    reg.register_handler("sceNpMatching2", 0x6D6D0C75u, "sceNpMatching2SignalingGetConnectionStatus", &np_sys_offline, true);
    reg.register_handler("sceNpMatching2", 0x7BBFC427u, "sceNpMatching2JoinRoom", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0x97529ECCu, "sceNpMatching2KickoutRoomMember", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0xA53E7C69u, "sceNpMatching2GetWorldInfoList", &np_sys_offline, true);
    reg.register_handler("sceNpMatching2", 0xE6C93DBDu, "sceNpMatching2SetRoomDataInternal", &np_sys_ok, true);
    reg.register_handler("sceNpMatching2", 0xFADBA9DBu, "sceNpMatching2AbortRequest", &np_sys_ok, true);
}

} // namespace anypsp::prx
