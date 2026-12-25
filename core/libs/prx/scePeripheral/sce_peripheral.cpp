#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

uint32_t g_usb_state = 0;

// sceHprm (headphone remote)
void sceHprmIsHeadphoneExist(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHprmIsRemoteExist(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHprmIsMicrophoneExist(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHprmPeekCurrentKey(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], 0);
    ctx->r[2] = 0;
}
void sceHprmReadLatch(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4] + 0, 0);
        ctx->mem->write_u32(ctx->r[4] + 4, 0);
        ctx->mem->write_u32(ctx->r[4] + 8, 0);
        ctx->mem->write_u32(ctx->r[4] + 12, 0);
    }
    ctx->r[2] = 0;
}
void sceHprmPeekLatch(CpuContext* ctx) { sceHprmReadLatch(ctx); }

// sceWlanDrv
void sceWlanGetSwitchState(CpuContext* ctx) { ctx->r[2] = 0; } // WLAN switch off
void sceWlanDevIsPowerOn(CpuContext* ctx) { ctx->r[2] = 0; }
void sceWlanGetEtherAddr(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint8_t mac[6] = {0x02, 0x00, 0x00, 0x41, 0x50, 0x50}; // locally administered
        ctx->mem->write_block(ctx->r[4], mac, sizeof(mac));
    }
    ctx->r[2] = 0;
}

// sceUsb
void sceUsbStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbStop(CpuContext* ctx) { g_usb_state = 0; ctx->r[2] = 0; }
void sceUsbGetState(CpuContext* ctx) { ctx->r[2] = g_usb_state; }
void sceUsbActivate(CpuContext* ctx) { g_usb_state = 0x200u; ctx->r[2] = 0; }
void sceUsbDeactivate(CpuContext* ctx) { g_usb_state = 0; ctx->r[2] = 0; }
void sceUsbGetDrvList(CpuContext* ctx) { ctx->r[2] = 0; }

// sceOpenPSID (synthetic non-Sony clean-room ID)
void sceOpenPSIDGetOpenPSID(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint8_t id[16] = {0x41, 0x6E, 0x79, 0x50, 0x53, 0x50, 0, 0,
                                0, 0, 0, 0, 0, 0, 0, 1};
        ctx->mem->write_block(ctx->r[4], id, sizeof(id));
    }
    ctx->r[2] = 0;
}

// scePsmf (PlayStation Movie Format)
void scePsmfInit(CpuContext* ctx) { ctx->r[2] = 0; }
void scePsmfTerm(CpuContext* ctx) { ctx->r[2] = 0; }
void scePsmfSpecifyStream(CpuContext* ctx) { ctx->r[2] = 0; }
void scePsmfGetVideoInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void scePsmfGetAudioInfo(CpuContext* ctx) { ctx->r[2] = 0; }

// sceUsbstorBoot
void sceUsbstorBootRegisterNotifyCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootUnregisterNotifyCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootSetCapacity(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootGetDataSize(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootTell(CpuContext* ctx) { ctx->r[2] = 0; }

// sceChnnlsv (clean-room stubs, zero Sony keys)
void sceSdCreateList(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSdSetMember(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSdCleanList(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSdSetIndex(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSdRemoveValue(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSdGetLastIndex(CpuContext* ctx) { ctx->r[2] = 0; }

// Additional sceHprm
void sceHprmRegisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceHprmUnregitserCallback(CpuContext* ctx) { ctx->r[2] = 0; }

// Additional sceUsb
void sceUsbGetDrvState(CpuContext* ctx) { ctx->r[2] = 0x100u; } // stopped
void sceUsbWaitCancel(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbWaitState(CpuContext* ctx) { ctx->r[2] = g_usb_state; }
void sceUsbWaitStateCB(CpuContext* ctx) { ctx->r[2] = g_usb_state; }

// sceUsbAcc
void sceUsbAccGetAuthStat(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbAccGetInfo(CpuContext* ctx) { ctx->r[2] = 0; }

// sceUsbstor & additional sceUsbstorBoot
void sceUsbstorGetStatus(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootRegisterNotify(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootUnregisterNotify(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootSetLoadAddr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUsbstorBootSetStatus(CpuContext* ctx) { ctx->r[2] = 0; }

// sceOpenPSIDGetProductCode (clean-room synthetic non-Sony ID)
void sceOpenPSIDGetProductCode(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint8_t code[8] = {'A', 'N', 'Y', 'P', 'S', 'P', '0', '1'};
        ctx->mem->write_block(ctx->r[4], code, sizeof(code));
    }
    ctx->r[2] = 0;
}

// sceSircs (IR transceiver)
void sceSircsInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSircsEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSircsSend(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSircsReceive(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_peripheral(nid::NidRegistry& reg) {
    reg.register_by_name("sceHprm", "sceHprmIsHeadphoneExist", &sceHprmIsHeadphoneExist, true);
    reg.register_by_name("sceHprm", "sceHprmIsRemoteExist", &sceHprmIsRemoteExist, true);
    reg.register_by_name("sceHprm", "sceHprmIsMicrophoneExist", &sceHprmIsMicrophoneExist, true);
    reg.register_by_name("sceHprm", "sceHprmPeekCurrentKey", &sceHprmPeekCurrentKey, true);
    reg.register_by_name("sceHprm", "sceHprmReadLatch", &sceHprmReadLatch, true);
    reg.register_by_name("sceHprm", "sceHprmPeekLatch", &sceHprmPeekLatch, true);

    reg.register_by_name("sceWlanDrv", "sceWlanGetSwitchState", &sceWlanGetSwitchState, true);
    reg.register_by_name("sceWlanDrv", "sceWlanDevIsPowerOn", &sceWlanDevIsPowerOn, true);
    reg.register_by_name("sceWlanDrv", "sceWlanGetEtherAddr", &sceWlanGetEtherAddr, true);
    reg.register_by_name("sceWlanDrv_lib", "sceWlanGetSwitchState", &sceWlanGetSwitchState, true);
    reg.register_by_name("sceWlanDrv_lib", "sceWlanDevIsPowerOn", &sceWlanDevIsPowerOn, true);
    reg.register_by_name("sceWlanDrv_lib", "sceWlanGetEtherAddr", &sceWlanGetEtherAddr, true);

    reg.register_by_name("sceUsb", "sceUsbStart", &sceUsbStart, true);
    reg.register_by_name("sceUsb", "sceUsbStop", &sceUsbStop, true);
    reg.register_by_name("sceUsb", "sceUsbGetState", &sceUsbGetState, true);
    reg.register_by_name("sceUsb", "sceUsbActivate", &sceUsbActivate, true);
    reg.register_by_name("sceUsb", "sceUsbDeactivate", &sceUsbDeactivate, true);
    reg.register_by_name("sceUsb", "sceUsbGetDrvList", &sceUsbGetDrvList, true);

    reg.register_by_name("sceOpenPSID", "sceOpenPSIDGetOpenPSID", &sceOpenPSIDGetOpenPSID, true);

    reg.register_by_name("scePsmf", "scePsmfInit", &scePsmfInit, true);
    reg.register_by_name("scePsmf", "scePsmfTerm", &scePsmfTerm, true);
    reg.register_by_name("scePsmf", "scePsmfSpecifyStream", &scePsmfSpecifyStream, true);
    reg.register_by_name("scePsmf", "scePsmfGetVideoInfo", &scePsmfGetVideoInfo, true);
    reg.register_by_name("scePsmf", "scePsmfGetAudioInfo", &scePsmfGetAudioInfo, true);

    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootRegisterNotifyCallback", &sceUsbstorBootRegisterNotifyCallback, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootUnregisterNotifyCallback", &sceUsbstorBootUnregisterNotifyCallback, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootSetCapacity", &sceUsbstorBootSetCapacity, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootGetDataSize", &sceUsbstorBootGetDataSize, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootTell", &sceUsbstorBootTell, true);

    reg.register_by_name("sceChnnlsv", "sceSdCreateList", &sceSdCreateList, true);
    reg.register_by_name("sceChnnlsv", "sceSdSetMember", &sceSdSetMember, true);
    reg.register_by_name("sceChnnlsv", "sceSdCleanList", &sceSdCleanList, true);
    reg.register_by_name("sceChnnlsv", "sceSdSetIndex", &sceSdSetIndex, true);
    reg.register_by_name("sceChnnlsv", "sceSdRemoveValue", &sceSdRemoveValue, true);
    reg.register_by_name("sceChnnlsv", "sceSdGetLastIndex", &sceSdGetLastIndex, true);

    reg.register_by_name("sceHprm", "sceHprmRegisterCallback", &sceHprmRegisterCallback, true);
    reg.register_by_name("sceHprm", "sceHprmUnregitserCallback", &sceHprmUnregitserCallback, true);
    reg.register_by_name("sceUsb", "sceUsbGetDrvState", &sceUsbGetDrvState, true);
    reg.register_by_name("sceUsb", "sceUsbWaitCancel", &sceUsbWaitCancel, true);
    reg.register_by_name("sceUsb", "sceUsbWaitState", &sceUsbWaitState, true);
    reg.register_by_name("sceUsb", "sceUsbWaitStateCB", &sceUsbWaitStateCB, true);
    reg.register_by_name("sceUsbAcc", "sceUsbAccGetAuthStat", &sceUsbAccGetAuthStat, true);
    reg.register_by_name("sceUsbAcc", "sceUsbAccGetInfo", &sceUsbAccGetInfo, true);
    reg.register_by_name("sceUsbstor", "sceUsbstorGetStatus", &sceUsbstorGetStatus, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootRegisterNotify", &sceUsbstorBootRegisterNotify, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootUnregisterNotify", &sceUsbstorBootUnregisterNotify, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootSetLoadAddr", &sceUsbstorBootSetLoadAddr, true);
    reg.register_by_name("sceUsbstorBoot", "sceUsbstorBootSetStatus", &sceUsbstorBootSetStatus, true);
    reg.register_by_name("sceOpenPSID", "sceOpenPSIDGetProductCode", &sceOpenPSIDGetProductCode, true);
    reg.register_by_name("sceSircs", "sceSircsInit", &sceSircsInit, true);
    reg.register_by_name("sceSircs", "sceSircsEnd", &sceSircsEnd, true);
    reg.register_by_name("sceSircs", "sceSircsSend", &sceSircsSend, true);
    reg.register_by_name("sceSircs", "sceSircsReceive", &sceSircsReceive, true);
}

} // namespace anypsp::prx
