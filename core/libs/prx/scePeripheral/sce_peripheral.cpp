#include "libs/prx/scePeripheral/sce_peripheral.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

uint32_t g_usb_state = 0;

// Remote buttons use the same make/break/press/release layout as the controller.
RemoteSample g_remote;
uint32_t g_idle_cancel_keys = 0;
struct RemoteLatch {
    uint32_t make = 0;
    uint32_t released = 0;
    uint32_t press = 0;
    uint32_t release = 0;
};
RemoteLatch g_latch;

void sceHprmIsHeadphoneExist(CpuContext* ctx) {
    ctx->r[2] = g_remote.headphones;
}
void sceHprmIsRemoteExist(CpuContext* ctx) {
    ctx->r[2] = g_remote.remote;
}
void sceHprmIsMicrophoneExist(CpuContext* ctx) {
    ctx->r[2] = g_remote.microphone;
}
void sceHprmGetCableType(CpuContext* ctx) {
    ctx->r[2] = g_remote.cable_type;
}
void sceHprmGetIdleCancelKey(CpuContext* ctx) {
    ctx->r[2] = g_idle_cancel_keys;
}
void sceHprmSetIdleCancelKey(CpuContext* ctx) {
    g_idle_cancel_keys = ctx->r[4];
    ctx->r[2] = 0;
}
void sceHprmReset(CpuContext* ctx) {
    g_idle_cancel_keys = 0;
    g_latch = {};
    ctx->r[2] = 0;
}
void sceHprmPeekCurrentKey(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4])
        ctx->mem->write_u32(ctx->r[4], g_remote.keys);
    ctx->r[2] = 0;
}
void remote_latch(CpuContext* ctx, bool consume) {
    const auto addr = ctx->r[4];
    ctx->r[2] = 0x80000103u;
    if (!ctx->mem || !addr)
        return;
    try {
        (void)ctx->mem->host_ptr(addr, 16);
        ctx->mem->write_u32(addr, g_latch.make);
        ctx->mem->write_u32(addr + 4, g_latch.released);
        ctx->mem->write_u32(addr + 8, g_latch.press);
        ctx->mem->write_u32(addr + 12, g_latch.release);
    } catch (const MemoryAccessError&) {
        return;
    }
    if (consume)
        g_latch = {};
    ctx->r[2] = 0;
}
void sceHprmReadLatch(CpuContext* ctx) {
    remote_latch(ctx, true);
}
void sceHprmPeekLatch(CpuContext* ctx) {
    remote_latch(ctx, false);
}

bool g_wlan_active = false;
void scePowerWlanActivate(CpuContext* ctx) {
    g_wlan_active = true;
    ctx->r[2] = 0;
}
void scePowerWlanDeactivate(CpuContext* ctx) {
    g_wlan_active = false;
    ctx->r[2] = 0;
}
void scePowerGetWlanActivity(CpuContext* ctx) {
    ctx->r[2] = g_wlan_active;
}

// sceWlanDrv
void sceWlanGetSwitchState(CpuContext* ctx) { ctx->r[2] = 0; } // WLAN switch off
void sceWlanDevIsPowerOn(CpuContext* ctx) {
    ctx->r[2] = g_wlan_active;
}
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

void set_remote_sample(RemoteSample sample) {
    constexpr uint32_t key_mask = 0xBDu;
    sample.keys = sample.remote ? sample.keys & key_mask : 0;
    const auto pressed = sample.keys & ~g_remote.keys;
    if (pressed & g_idle_cancel_keys)
        reset_power_idle_timer();
    g_latch.make |= pressed;
    g_latch.released |= g_remote.keys & ~sample.keys;
    g_latch.press |= sample.keys;
    g_latch.release |= key_mask & ~sample.keys;
    g_remote = sample;
}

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

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceHprm", 0x71B5FB67u, "sceHprmGetHpDetect", &sceHprmIsHeadphoneExist,
                         true);
    reg.register_handler("sceHprm_driver", 0x404D9DE4u, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0x62CDFB12u, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0x8660B535u, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0x8BF555E5u, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0xA742948Bu, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0xADE4B1F4u, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0xB2BEADB8u, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0xC1777D84u, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0xF5DBC7AAu, "sceHprmGetCableType", &sceHprmGetCableType,
                         true);
    reg.register_handler("sceHprm_driver", 0x370DDC12u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x57DABC13u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x71B5FB67u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x8A898B38u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x9975BBAEu, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0xB05CD4A2u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0xB94389F6u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0xC91124C7u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0xCA90EB48u, "sceHprmGetHpDetect",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x971AE8FBu, "sceHprmGetIdleCancelKey",
                         &sceHprmGetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0xD3F17366u, "sceHprmGetIdleCancelKey",
                         &sceHprmGetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0x11941056u, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x2E49469Cu, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x3459F450u, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x53E366EBu, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x8F2559DEu, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x9024F74Cu, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0xEB94C2B6u, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0xFA4A25A7u, "sceHprmIsHeadphoneExist",
                         &sceHprmIsHeadphoneExist, true);
    reg.register_handler("sceHprm_driver", 0x52C355F7u, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0x5A71AC93u, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0x9B916290u, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0xAA6C1367u, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0xAD158331u, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0xE0F76A26u, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0xF15E1F4Du, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0xF526CE88u, "sceHprmIsMicrophoneExist",
                         &sceHprmIsMicrophoneExist, true);
    reg.register_handler("sceHprm_driver", 0x0682085Au, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0x4C9BEDA4u, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0x7FA77FBDu, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0xBC8B81EFu, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0xE74DF62Cu, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0xEFCFD0C5u, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0xF430D614u, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0xF7FA0802u, "sceHprmIsRemoteExist",
                         &sceHprmIsRemoteExist, true);
    reg.register_handler("sceHprm_driver", 0x00CFE490u, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x0611587Fu, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x1F64B227u, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x5C2303A1u, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x8C882D86u, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0xA6751FC1u, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0xF4191F6Du, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0xF9CF4242u, "sceHprmPeekLatch", &sceHprmPeekLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x370C1FC7u, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x5FC5E53Bu, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x605DEA7Au, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x8C728076u, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0xA176B12Du, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0xA3A87975u, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0xA6E8D4F0u, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0xE9B776BEu, "sceHprmReadLatch", &sceHprmReadLatch,
                         true);
    reg.register_handler("sceHprm_driver", 0x01B664C1u, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0x1F631BD7u, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0x3A15B093u, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0x47C9A7FFu, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0x4D1E622Cu, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0x96FA0B2Fu, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0xB192B250u, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0xC00DE13Fu, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0xED8742E9u, "sceHprmReset", &sceHprmReset, true);
    reg.register_handler("sceHprm_driver", 0x1E9B5518u, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0x220BD082u, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0x2F17A548u, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0x416A26D7u, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0x4A1FDBBEu, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0x5CE3A57Bu, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0x9CCC5936u, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0xD3B636E5u, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("sceHprm_driver", 0xF04591FAu, "sceHprmSetIdleCancelKey",
                         &sceHprmSetIdleCancelKey, true);
    reg.register_handler("scePower", 0x2B51FE2Fu, "scePowerGetWlanActivity",
                         &scePowerGetWlanActivity, true);
    reg.register_handler("scePower_driver", 0x2B51FE2Fu, "scePowerGetWlanActivity",
                         &scePowerGetWlanActivity, true);
    reg.register_handler("scePower_driver", 0x2C6EBF4Bu, "scePowerGetWlanActivity",
                         &scePowerGetWlanActivity, true);
    reg.register_handler("scePower_driver", 0x9377FDEEu, "scePowerGetWlanActivity",
                         &scePowerGetWlanActivity, true);
    reg.register_handler("scePower_driver", 0xCE9C5F0Eu, "scePowerGetWlanActivity",
                         &scePowerGetWlanActivity, true);
    reg.register_handler("scePower_driver", 0x2638EF48u, "scePowerWlanActivate",
                         &scePowerWlanActivate, true);
    reg.register_handler("scePower_driver", 0x6121DF53u, "scePowerWlanActivate",
                         &scePowerWlanActivate, true);
    reg.register_handler("scePower_driver", 0x6D2CA84Bu, "scePowerWlanActivate",
                         &scePowerWlanActivate, true);
    reg.register_handler("scePower_driver", 0x9D3E1FCFu, "scePowerWlanActivate",
                         &scePowerWlanActivate, true);
    reg.register_handler("scePower_driver", 0xA8909AE1u, "scePowerWlanActivate",
                         &scePowerWlanActivate, true);
    reg.register_handler("scePower_driver", 0x23BB0A60u, "scePowerWlanDeactivate",
                         &scePowerWlanDeactivate, true);
    reg.register_handler("scePower_driver", 0x5D311801u, "scePowerWlanDeactivate",
                         &scePowerWlanDeactivate, true);
    reg.register_handler("scePower_driver", 0x8C6BEFD9u, "scePowerWlanDeactivate",
                         &scePowerWlanDeactivate, true);
    reg.register_handler("scePower_driver", 0x9FBAEE3Du, "scePowerWlanDeactivate",
                         &scePowerWlanDeactivate, true);
    reg.register_handler("scePower_driver", 0xBB9E6960u, "scePowerWlanDeactivate",
                         &scePowerWlanDeactivate, true);
}

} // namespace anypsp::prx
