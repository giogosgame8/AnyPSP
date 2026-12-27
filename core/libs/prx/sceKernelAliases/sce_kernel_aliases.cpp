#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

nid::NidHandler lookup_user_handler(const nid::NidRegistry& reg, const char* user_lib, const char* name) {
    const std::string_view sv{name};
    if (const auto* entry = reg.lookup(user_lib, nid::compute_nid(sv))) {
        if (entry->handler) return entry->handler;
    }
    // Some APIs are registered under their driver NID rather than the SHA-1
    // NID (e.g. the scePower clock variants and scePowerCheckWlanCoexistenceClock
    // in sceCoreExtras), so the NID lookup above can miss even though a real
    // handler exists. Fall back to a name scan over implemented entries in the
    // same library before giving up.
    for (const auto& entry : reg.entries()) {
        if (entry.implemented && entry.handler && entry.library == user_lib &&
            entry.name == sv) {
            return entry.handler;
        }
    }
    return [](CpuContext* ctx) { ctx->r[2] = 0x8002013Cu; };
}

} // namespace

void register_sce_kernel_aliases(nid::NidRegistry& reg) {
    nid::NidHandler h = nullptr;
    // InterruptManagerForKernel (8 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "InterruptManager", "sceKernelSuspendSubIntr"); reg.register_handler("InterruptManagerForKernel", 0x5CB5A78Bu, "sceKernelSuspendSubIntr", h, true);
    h = lookup_user_handler(reg, "InterruptManager", "sceKernelResumeSubIntr"); reg.register_handler("InterruptManagerForKernel", 0x7860E0DCu, "sceKernelResumeSubIntr", h, true);
    h = lookup_user_handler(reg, "InterruptManager", "sceKernelDisableSubIntr"); reg.register_handler("InterruptManagerForKernel", 0x8A389411u, "sceKernelDisableSubIntr", h, true);
    h = lookup_user_handler(reg, "InterruptManager", "sceKernelRegisterSubIntrHandler"); reg.register_handler("InterruptManagerForKernel", 0xCA04A2B9u, "sceKernelRegisterSubIntrHandler", h, true);
    h = lookup_user_handler(reg, "InterruptManager", "QueryIntrHandlerInfo"); reg.register_handler("InterruptManagerForKernel", 0xD2E8363Fu, "QueryIntrHandlerInfo", h, true);
    h = lookup_user_handler(reg, "InterruptManager", "sceKernelReleaseSubIntrHandler"); reg.register_handler("InterruptManagerForKernel", 0xD61E6961u, "sceKernelReleaseSubIntrHandler", h, true);
    h = lookup_user_handler(reg, "InterruptManager", "sceKernelEnableSubIntr"); reg.register_handler("InterruptManagerForKernel", 0xFB8E22ECu, "sceKernelEnableSubIntr", h, true);
    h = lookup_user_handler(reg, "InterruptManager", "sceKernelIsSubInterruptOccurred"); reg.register_handler("InterruptManagerForKernel", 0xFC4374B8u, "sceKernelIsSubInterruptOccurred", h, true);
    // LoadExecForKernel (2 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "LoadExecForUser", "sceKernelExitGameWithStatus"); reg.register_handler("LoadExecForKernel", 0x2AC9954Bu, "sceKernelExitGameWithStatus", h, true);
    h = lookup_user_handler(reg, "LoadExecForUser", "sceKernelLoadExec"); reg.register_handler("LoadExecForKernel", 0xBD2F1094u, "sceKernelLoadExec", h, true);
    // ModuleMgrForKernel (6 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "ModuleMgrForUser", "sceKernelLoadModuleMs"); reg.register_handler("ModuleMgrForKernel", 0x710F61B5u, "sceKernelLoadModuleMs", h, true);
    h = lookup_user_handler(reg, "ModuleMgrForUser", "sceKernelLoadModuleByID"); reg.register_handler("ModuleMgrForKernel", 0xB7F46618u, "sceKernelLoadModuleByID", h, true);
    h = lookup_user_handler(reg, "ModuleMgrForUser", "sceKernelStopModule"); reg.register_handler("ModuleMgrForKernel", 0xD1FF982Au, "sceKernelStopModule", h, true);
    h = lookup_user_handler(reg, "ModuleMgrForUser", "sceKernelGetModuleIdByAddress"); reg.register_handler("ModuleMgrForKernel", 0xD8B73127u, "sceKernelGetModuleIdByAddress", h, true);
    h = lookup_user_handler(reg, "ModuleMgrForUser", "sceKernelGetModuleId"); reg.register_handler("ModuleMgrForKernel", 0xF0A26395u, "sceKernelGetModuleId", h, true);
    h = lookup_user_handler(reg, "ModuleMgrForUser", "sceKernelLoadModuleBufferUsbWlan"); reg.register_handler("ModuleMgrForKernel", 0xF9275D98u, "sceKernelLoadModuleBufferUsbWlan", h, true);
    // ThreadManForKernel (68 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelGetVTimerTime"); reg.register_handler("ThreadManForKernel", 0x034A921Fu, "sceKernelGetVTimerTime", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelRegisterThreadEventHandler"); reg.register_handler("ThreadManForKernel", 0x0C106E53u, "sceKernelRegisterThreadEventHandler", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelTryLockMutex"); reg.register_handler("ThreadManForKernel", 0x0DDCD2C9u, "sceKernelTryLockMutex", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelUSec2SysClock"); reg.register_handler("ThreadManForKernel", 0x110DEC9Au, "sceKernelUSec2SysClock", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDelaySysClockThreadCB"); reg.register_handler("ThreadManForKernel", 0x1181E963u, "sceKernelDelaySysClockThreadCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDonateWakeupThread"); reg.register_handler("ThreadManForKernel", 0x1AF94D03u, "sceKernelDonateWakeupThread", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCreateVTimer"); reg.register_handler("ThreadManForKernel", 0x20FFF560u, "sceKernelCreateVTimer", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelGetCallbackCount"); reg.register_handler("ThreadManForKernel", 0x2A3D44FFu, "sceKernelGetCallbackCount", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReleaseWaitThread"); reg.register_handler("ThreadManForKernel", 0x2C34E053u, "sceKernelReleaseWaitThread", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelWaitEventFlagCB"); reg.register_handler("ThreadManForKernel", 0x328C546Au, "sceKernelWaitEventFlagCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDeleteVTimer"); reg.register_handler("ThreadManForKernel", 0x328F9E52u, "sceKernelDeleteVTimer", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelMsgPipe"); reg.register_handler("ThreadManForKernel", 0x349B864Du, "sceKernelCancelMsgPipe", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCheckCallback"); reg.register_handler("ThreadManForKernel", 0x349D6D6Cu, "sceKernelCheckCallback", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReferLwMutexStatusByID"); reg.register_handler("ThreadManForKernel", 0x4C145944u, "sceKernelReferLwMutexStatusByID", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelGetThreadStackFreeSize"); reg.register_handler("ThreadManForKernel", 0x52089CA1u, "sceKernelGetThreadStackFreeSize", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSetVTimerHandlerWide"); reg.register_handler("ThreadManForKernel", 0x53B00E9Au, "sceKernelSetVTimerHandlerWide", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSetVTimerTime"); reg.register_handler("ThreadManForKernel", 0x542AD630u, "sceKernelSetVTimerTime", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelLockMutexCB"); reg.register_handler("ThreadManForKernel", 0x5BF4DD27u, "sceKernelLockMutexCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReferSystemStatus"); reg.register_handler("ThreadManForKernel", 0x627E6F3Au, "sceKernelReferSystemStatus", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDelayThreadCB"); reg.register_handler("ThreadManForKernel", 0x68DA9E36u, "sceKernelDelayThreadCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelUnlockMutex"); reg.register_handler("ThreadManForKernel", 0x6B30100Fu, "sceKernelUnlockMutex", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelWaitSemaCB"); reg.register_handler("ThreadManForKernel", 0x6D212BACu, "sceKernelWaitSemaCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelChangeThreadPriority"); reg.register_handler("ThreadManForKernel", 0x71BC9871u, "sceKernelChangeThreadPriority", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReferTlsplStatus"); reg.register_handler("ThreadManForKernel", 0x721067F3u, "sceKernelReferTlsplStatus", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReleaseThreadEventHandler"); reg.register_handler("ThreadManForKernel", 0x72F3C145u, "sceKernelReleaseThreadEventHandler", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReceiveMsgPipe"); reg.register_handler("ThreadManForKernel", 0x74829B76u, "sceKernelReceiveMsgPipe", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCreateMsgPipe"); reg.register_handler("ThreadManForKernel", 0x7C0DC2A0u, "sceKernelCreateMsgPipe", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSendMsgPipeCB"); reg.register_handler("ThreadManForKernel", 0x7C41F2C2u, "sceKernelSendMsgPipeCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSleepThreadCB"); reg.register_handler("ThreadManForKernel", 0x82826F70u, "sceKernelSleepThreadCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelWaitThreadEndCB"); reg.register_handler("ThreadManForKernel", 0x840E8133u, "sceKernelWaitThreadEndCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelGetCallbackNest"); reg.register_handler("ThreadManForKernel", 0x8672E3D0u, "sceKernelGetCallbackNest", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSendMsgPipe"); reg.register_handler("ThreadManForKernel", 0x876DBFADu, "sceKernelSendMsgPipe", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelMutex"); reg.register_handler("ThreadManForKernel", 0x87D9223Cu, "sceKernelCancelMutex", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelTrySendMsgPipe"); reg.register_handler("ThreadManForKernel", 0x884C9F90u, "sceKernelTrySendMsgPipe", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelSema"); reg.register_handler("ThreadManForKernel", 0x8FFDF9A2u, "sceKernelCancelSema", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelRotateThreadReadyQueue"); reg.register_handler("ThreadManForKernel", 0x912354A7u, "sceKernelRotateThreadReadyQueue", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSleepThread"); reg.register_handler("ThreadManForKernel", 0x9ACE131Eu, "sceKernelSleepThread", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelFpl"); reg.register_handler("ThreadManForKernel", 0xA8AA591Fu, "sceKernelCancelFpl", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReferMutexStatus"); reg.register_handler("ThreadManForKernel", 0xA9C2CB9Au, "sceKernelReferMutexStatus", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelLockMutex"); reg.register_handler("ThreadManForKernel", 0xB011B11Fu, "sceKernelLockMutex", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelGetVTimerBase"); reg.register_handler("ThreadManForKernel", 0xB3A59970u, "sceKernelGetVTimerBase", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelGetVTimerBaseWide"); reg.register_handler("ThreadManForKernel", 0xB7C18B77u, "sceKernelGetVTimerBaseWide", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCreateMutex"); reg.register_handler("ThreadManForKernel", 0xB7D098C6u, "sceKernelCreateMutex", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelCallback"); reg.register_handler("ThreadManForKernel", 0xBA4051D6u, "sceKernelCancelCallback", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSysClock2USec"); reg.register_handler("ThreadManForKernel", 0xBA6B92E2u, "sceKernelSysClock2USec", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDelaySysClockThread"); reg.register_handler("ThreadManForKernel", 0xBD123D9Eu, "sceKernelDelaySysClockThread", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelGetVTimerTimeWide"); reg.register_handler("ThreadManForKernel", 0xC0B3FFD2u, "sceKernelGetVTimerTimeWide", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelStartVTimer"); reg.register_handler("ThreadManForKernel", 0xC68D9437u, "sceKernelStartVTimer", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelUSec2SysClockWide"); reg.register_handler("ThreadManForKernel", 0xC8CD158Cu, "sceKernelUSec2SysClockWide", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelEventFlag"); reg.register_handler("ThreadManForKernel", 0xCD203292u, "sceKernelCancelEventFlag", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelStopVTimer"); reg.register_handler("ThreadManForKernel", 0xD0AEEE87u, "sceKernelStopVTimer", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCheckThreadStack"); reg.register_handler("ThreadManForKernel", 0xD13BDE95u, "sceKernelCheckThreadStack", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelVTimerHandler"); reg.register_handler("ThreadManForKernel", 0xD2D615EFu, "sceKernelCancelVTimerHandler", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelWakeupThread"); reg.register_handler("ThreadManForKernel", 0xD59EAD2Fu, "sceKernelWakeupThread", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSetVTimerHandler"); reg.register_handler("ThreadManForKernel", 0xD8B299AEu, "sceKernelSetVTimerHandler", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelTryReceiveMsgPipe"); reg.register_handler("ThreadManForKernel", 0xDF52098Fu, "sceKernelTryReceiveMsgPipe", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSysClock2USecWide"); reg.register_handler("ThreadManForKernel", 0xE1619D7Cu, "sceKernelSysClock2USecWide", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelAllocateFplCB"); reg.register_handler("ThreadManForKernel", 0xE7282CB6u, "sceKernelAllocateFplCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCreateCallback"); reg.register_handler("ThreadManForKernel", 0xE81CAF8Fu, "sceKernelCreateCallback", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelChangeCurrentThreadAttr"); reg.register_handler("ThreadManForKernel", 0xEA748E31u, "sceKernelChangeCurrentThreadAttr", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDeleteCallback"); reg.register_handler("ThreadManForKernel", 0xEDBA5844u, "sceKernelDeleteCallback", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDeleteMsgPipe"); reg.register_handler("ThreadManForKernel", 0xF0B7DA1Cu, "sceKernelDeleteMsgPipe", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelFreeFpl"); reg.register_handler("ThreadManForKernel", 0xF6414A71u, "sceKernelFreeFpl", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelDeleteMutex"); reg.register_handler("ThreadManForKernel", 0xF8170FBEu, "sceKernelDeleteMutex", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelSetVTimerTimeWide"); reg.register_handler("ThreadManForKernel", 0xFB6425C3u, "sceKernelSetVTimerTimeWide", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReceiveMsgPipeCB"); reg.register_handler("ThreadManForKernel", 0xFBFA697Du, "sceKernelReceiveMsgPipeCB", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelCancelWakeupThread"); reg.register_handler("ThreadManForKernel", 0xFCCFAD26u, "sceKernelCancelWakeupThread", h, true);
    h = lookup_user_handler(reg, "ThreadManForUser", "sceKernelReferThreadRunStatus"); reg.register_handler("ThreadManForKernel", 0xFFC36A14u, "sceKernelReferThreadRunStatus", h, true);
    // sceChnnlsv_driver (6 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceChnnlsv", "sceSdCleanList"); reg.register_handler("sceChnnlsv_driver", 0x21BE78B4u, "sceSdCleanList", h, true);
    h = lookup_user_handler(reg, "sceChnnlsv", "sceSdSetMember"); reg.register_handler("sceChnnlsv_driver", 0x850A7FA1u, "sceSdSetMember", h, true);
    h = lookup_user_handler(reg, "sceChnnlsv", "sceSdCreateList"); reg.register_handler("sceChnnlsv_driver", 0xABFDFC8Bu, "sceSdCreateList", h, true);
    h = lookup_user_handler(reg, "sceChnnlsv", "sceSdGetLastIndex"); reg.register_handler("sceChnnlsv_driver", 0xC4C494F8u, "sceSdGetLastIndex", h, true);
    h = lookup_user_handler(reg, "sceChnnlsv", "sceSdSetIndex"); reg.register_handler("sceChnnlsv_driver", 0xE7833020u, "sceSdSetIndex", h, true);
    h = lookup_user_handler(reg, "sceChnnlsv", "sceSdRemoveValue"); reg.register_handler("sceChnnlsv_driver", 0xF21A1FCAu, "sceSdRemoveValue", h, true);
    // sceDisplay_driver (1 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetVblankRest"); reg.register_handler("sceDisplay_driver", 0x69B53541u, "sceDisplayGetVblankRest", h, true);
    // sceG729_driver (12 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceG729", "sceG729DecodeExit"); reg.register_handler("sceG729_driver", 0x13F1028Au, "sceG729DecodeExit", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729DecodeInitResource"); reg.register_handler("sceG729_driver", 0x17C11696u, "sceG729DecodeInitResource", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729DecodeCore"); reg.register_handler("sceG729_driver", 0x3489D1F3u, "sceG729DecodeCore", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729DecodeInit"); reg.register_handler("sceG729_driver", 0x55E14F75u, "sceG729DecodeInit", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729EncodeExit"); reg.register_handler("sceG729_driver", 0x5A409D1Bu, "sceG729EncodeExit", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729DecodeReset"); reg.register_handler("sceG729_driver", 0x74804D93u, "sceG729DecodeReset", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729DecodeTermResource"); reg.register_handler("sceG729_driver", 0x890B86AEu, "sceG729DecodeTermResource", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729EncodeReset"); reg.register_handler("sceG729_driver", 0x8C87A2CAu, "sceG729EncodeReset", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729EncodeTermResource"); reg.register_handler("sceG729_driver", 0x94714D50u, "sceG729EncodeTermResource", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729EncodeInitResource"); reg.register_handler("sceG729_driver", 0xAA1E5462u, "sceG729EncodeInitResource", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729EncodeInit"); reg.register_handler("sceG729_driver", 0xCFCD367Cu, "sceG729EncodeInit", h, true);
    h = lookup_user_handler(reg, "sceG729", "sceG729EncodeCore"); reg.register_handler("sceG729_driver", 0xDB7259D5u, "sceG729EncodeCore", h, true);
    // sceHprm_driver (7 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceHprm", "sceHprmPeekCurrentKey"); reg.register_handler("sceHprm_driver", 0x1910B327u, "sceHprmPeekCurrentKey", h, true);
    h = lookup_user_handler(reg, "sceHprm", "sceHprmIsRemoteExist"); reg.register_handler("sceHprm_driver", 0x208DB1BDu, "sceHprmIsRemoteExist", h, true);
    h = lookup_user_handler(reg, "sceHprm", "sceHprmIsMicrophoneExist"); reg.register_handler("sceHprm_driver", 0x219C58F1u, "sceHprmIsMicrophoneExist", h, true);
    h = lookup_user_handler(reg, "sceHprm", "sceHprmPeekLatch"); reg.register_handler("sceHprm_driver", 0x2BCEC83Eu, "sceHprmPeekLatch", h, true);
    h = lookup_user_handler(reg, "sceHprm", "sceHprmUnregitserCallback"); reg.register_handler("sceHprm_driver", 0x444ED0B7u, "sceHprmUnregitserCallback", h, true);
    h = lookup_user_handler(reg, "sceHprm", "sceHprmIsHeadphoneExist"); reg.register_handler("sceHprm_driver", 0x7E69EDA4u, "sceHprmIsHeadphoneExist", h, true);
    h = lookup_user_handler(reg, "sceHprm", "sceHprmRegisterCallback"); reg.register_handler("sceHprm_driver", 0xC7154136u, "sceHprmRegisterCallback", h, true);
    // sceImpose_driver (11 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceImpose", "sceImposeGetHomePopup"); reg.register_handler("sceImpose_driver", 0x0F341BE4u, "sceImposeGetHomePopup", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeGetLanguageMode"); reg.register_handler("sceImpose_driver", 0x24FD7BCFu, "sceImposeGetLanguageMode", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeSetLanguageMode"); reg.register_handler("sceImpose_driver", 0x36AA6E91u, "sceImposeSetLanguageMode", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeHomeButton"); reg.register_handler("sceImpose_driver", 0x381BD9E7u, "sceImposeHomeButton", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeSetHomePopup"); reg.register_handler("sceImpose_driver", 0x5595A71Au, "sceImposeSetHomePopup", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeSetUMDPopup"); reg.register_handler("sceImpose_driver", 0x72189C48u, "sceImposeSetUMDPopup", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeSetParam"); reg.register_handler("sceImpose_driver", 0x810FB7FBu, "sceImposeSetParam", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeGetBatteryIconStatus"); reg.register_handler("sceImpose_driver", 0x8C943191u, "sceImposeGetBatteryIconStatus", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeGetBacklightOffTime"); reg.register_handler("sceImpose_driver", 0x8F6E3518u, "sceImposeGetBacklightOffTime", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeSetBacklightOffTime"); reg.register_handler("sceImpose_driver", 0x967F6D4Au, "sceImposeSetBacklightOffTime", h, true);
    h = lookup_user_handler(reg, "sceImpose", "sceImposeGetUMDPopup"); reg.register_handler("sceImpose_driver", 0xE0887BC8u, "sceImposeGetUMDPopup", h, true);
    // sceMpegbase_driver (7 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceMpegbase", "sceMpegBaseCscAvcRange"); reg.register_handler("sceMpegbase_driver", 0x304882E1u, "sceMpegBaseCscAvcRange", h, true);
    h = lookup_user_handler(reg, "sceMpegbase", "sceMpegBaseCscInit"); reg.register_handler("sceMpegbase_driver", 0x492B5E4Bu, "sceMpegBaseCscInit", h, true);
    h = lookup_user_handler(reg, "sceMpegbase", "sceMpegBaseYCrCbCopy"); reg.register_handler("sceMpegbase_driver", 0x7AC0321Au, "sceMpegBaseYCrCbCopy", h, true);
    h = lookup_user_handler(reg, "sceMpegbase", "sceMpegBaseCscAvc"); reg.register_handler("sceMpegbase_driver", 0x91929A21u, "sceMpegBaseCscAvc", h, true);
    h = lookup_user_handler(reg, "sceMpegbase", "sceMpegBaseYCrCbCopyVme"); reg.register_handler("sceMpegbase_driver", 0xBE45C284u, "sceMpegBaseYCrCbCopyVme", h, true);
    h = lookup_user_handler(reg, "sceMpegbase", "sceMpegBasePESpacketCopy"); reg.register_handler("sceMpegbase_driver", 0xBEA18F91u, "sceMpegBasePESpacketCopy", h, true);
    h = lookup_user_handler(reg, "sceMpegbase", "sceMpegBaseCscVme"); reg.register_handler("sceMpegbase_driver", 0xCE8EB837u, "sceMpegBaseCscVme", h, true);
    // sceNetIfhandle_driver (4 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceNetIfhandle_lib", "sceNetMallocInternal"); reg.register_handler("sceNetIfhandle_driver", 0x15CFE3C0u, "sceNetMallocInternal", h, true);
    h = lookup_user_handler(reg, "sceNetIfhandle_lib", "sceNetFreeInternal"); reg.register_handler("sceNetIfhandle_driver", 0x76BAD213u, "sceNetFreeInternal", h, true);
    h = lookup_user_handler(reg, "sceNetIfhandle", "sceNetGetDropRate"); reg.register_handler("sceNetIfhandle_driver", 0xC80181A2u, "sceNetGetDropRate", h, true);
    h = lookup_user_handler(reg, "sceNetIfhandle", "sceNetSetDropRate"); reg.register_handler("sceNetIfhandle_driver", 0xFD8585E1u, "sceNetSetDropRate", h, true);
    // sceP3da_driver (2 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceP3da", "sceP3daBridgeInit"); reg.register_handler("sceP3da_driver", 0x374500A5u, "sceP3daBridgeInit", h, true);
    h = lookup_user_handler(reg, "sceP3da", "sceP3daBridgeExit"); reg.register_handler("sceP3da_driver", 0x43F756A2u, "sceP3daBridgeExit", h, true);
    // scePaf (1 API wired to the existing real user-mode handler)
    // 2026-12-27 PSPSDK export audit (docs/dev/OVERNIGHT_STATUS.md, "Eighth
    // milestone"): SHA-1("sce_paf_private_fread") = 0x503BA324 (little-endian
    // prefix, verified against five named sceMpeg imports), matching the PSPSDK
    // placeholder import scePaf_503BA324 in vsh/scePaf.S.
    // 2026-12-27 name<->NID cross-reference audit ("Ninth milestone"): the same
    // stub file also imports the name at 0x07A5F495, but psp_niddb_verified.xml
    // lists 0x07A5F495 as sce_paf_private_fputc and SHA-1 of that name equals
    // 0x07A5F495 — the PSPSDK label there is a typo (NID correct, name wrong).
    // Wave I now registers the fputc name at 0x07A5F495 (paf_ok safe stub); the
    // lookup below resolves that entry and wires the fread NID 0x503BA324 to the
    // same handler. The pending catalog entry at 0x503BA324 was removed from
    // sce_pspsdk_extended.cpp so the lookup resolves to paf_ok instead of the
    // pending stub itself.
    h = lookup_user_handler(reg, "scePaf", "sce_paf_private_fputc"); reg.register_handler("scePaf", 0x503BA324u, "sce_paf_private_fread", h, true);
    // scePower_driver (9 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "scePower", "scePowerEncodeUBattery"); reg.register_handler("scePower_driver", 0x3951AF53u, "scePowerEncodeUBattery", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerSetClockFrequency300"); reg.register_handler("scePower_driver", 0x545A7F3Cu, "scePowerSetClockFrequency300", h, true);
    // NOTE: scePowerCheckWlanCoexistenceClock has conflicting NIDs in-tree:
    // 0x693F6CF0 here vs 0xA85880D0 in sceCoreExtras (neither is the SHA-1 of
    // the name). The name-based lookup fallback below wires both to the same
    // ce_ok handler, so behavior is consistent; the true NID is unverified.
    h = lookup_user_handler(reg, "scePower", "scePowerCheckWlanCoexistenceClock"); reg.register_handler("scePower_driver", 0x693F6CF0u, "scePowerCheckWlanCoexistenceClock", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerSetClockFrequency280"); reg.register_handler("scePower_driver", 0xA4E93389u, "scePowerSetClockFrequency280", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetWlanActivity"); reg.register_handler("scePower_driver", 0xCE2032CDu, "scePowerGetWlanActivity", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerRequestSuspendTouchAndGo"); reg.register_handler("scePower_driver", 0xD1FFF513u, "scePowerRequestSuspendTouchAndGo", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerSetClockFrequency350"); reg.register_handler("scePower_driver", 0xEBD177D6u, "scePowerSetClockFrequency350", h, true);
    // 2026-12-27 PSPSDK export audit (docs/dev/OVERNIGHT_STATUS.md, "Eighth
    // milestone"): 0x2B51FE2F/0x2875994B are the SHA-1 NIDs of
    // scePowerGetWlanActivity/scePowerRequestSuspendTouchAndGo; PSPSDK imports
    // them from scePower under those names (scePower.S) and from
    // scePower_driver under placeholder names (scePower_driver.S) with the same
    // NIDs, matching the driver re-export pattern of the clock-frequency
    // variants above. Wired to the same ce_ok safe stubs as the user-mode
    // entries; the pending catalog entries at these driver NIDs were removed
    // from sce_pspsdk_extended.cpp.
    h = lookup_user_handler(reg, "scePower", "scePowerGetWlanActivity"); reg.register_handler("scePower_driver", 0x2B51FE2Fu, "scePowerGetWlanActivity", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerRequestSuspendTouchAndGo"); reg.register_handler("scePower_driver", 0x2875994Bu, "scePowerRequestSuspendTouchAndGo", h, true);
    // sceReg_driver (20 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceReg", "sceRegCloseCategory"); reg.register_handler("sceReg_driver", 0x0CAE832Bu, "sceRegCloseCategory", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegFlushCategory"); reg.register_handler("sceReg_driver", 0x0D69BF40u, "sceRegFlushCategory", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegSetKeyValue"); reg.register_handler("sceReg_driver", 0x17768E14u, "sceRegSetKeyValue", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegOpenCategory"); reg.register_handler("sceReg_driver", 0x1D8A762Eu, "sceRegOpenCategory", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetKeyValue"); reg.register_handler("sceReg_driver", 0x28A8E98Au, "sceRegGetKeyValue", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetKeysNum"); reg.register_handler("sceReg_driver", 0x2C0DB9DDu, "sceRegGetKeysNum", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetKeys"); reg.register_handler("sceReg_driver", 0x2D211135u, "sceRegGetKeys", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetKeyValueByName"); reg.register_handler("sceReg_driver", 0x30BE0259u, "sceRegGetKeyValueByName", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegRemoveKey"); reg.register_handler("sceReg_driver", 0x3615BC87u, "sceRegRemoveKey", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegFlushRegistry"); reg.register_handler("sceReg_driver", 0x39461B4Du, "sceRegFlushRegistry", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegRemoveCategory"); reg.register_handler("sceReg_driver", 0x4CA16893u, "sceRegRemoveCategory", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegCreateKey"); reg.register_handler("sceReg_driver", 0x57641A81u, "sceRegCreateKey", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetCategoryListAtRoot"); reg.register_handler("sceReg_driver", 0x835ECE6Fu, "sceRegGetCategoryListAtRoot", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegOpenRegistry"); reg.register_handler("sceReg_driver", 0x92E41280u, "sceRegOpenRegistry", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegExit"); reg.register_handler("sceReg_driver", 0x9B25EDF1u, "sceRegExit", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetCategoryNumAtRoot"); reg.register_handler("sceReg_driver", 0xBE8C1263u, "sceRegGetCategoryNumAtRoot", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetKeyInfoByName"); reg.register_handler("sceReg_driver", 0xC5768D02u, "sceRegGetKeyInfoByName", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegGetKeyInfo"); reg.register_handler("sceReg_driver", 0xD4475AA8u, "sceRegGetKeyInfo", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegRemoveRegistry"); reg.register_handler("sceReg_driver", 0xDEDA92BFu, "sceRegRemoveRegistry", h, true);
    h = lookup_user_handler(reg, "sceReg", "sceRegCloseRegistry"); reg.register_handler("sceReg_driver", 0xFA8A5739u, "sceRegCloseRegistry", h, true);
    // sceSircs_driver (4 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceSircs", "sceSircsEnd"); reg.register_handler("sceSircs_driver", 0x19155A2Fu, "sceSircsEnd", h, true);
    h = lookup_user_handler(reg, "sceSircs", "sceSircsInit"); reg.register_handler("sceSircs_driver", 0x62411801u, "sceSircsInit", h, true);
    h = lookup_user_handler(reg, "sceSircs", "sceSircsSend"); reg.register_handler("sceSircs_driver", 0x71EEF62Du, "sceSircsSend", h, true);
    h = lookup_user_handler(reg, "sceSircs", "sceSircsReceive"); reg.register_handler("sceSircs_driver", 0x83381633u, "sceSircsReceive", h, true);
    // sceUsbAcc_driver (2 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceUsbAcc", "sceUsbAccGetInfo"); reg.register_handler("sceUsbAcc_driver", 0x0CD7D4AAu, "sceUsbAccGetInfo", h, true);
    h = lookup_user_handler(reg, "sceUsbAcc", "sceUsbAccGetAuthStat"); reg.register_handler("sceUsbAcc_driver", 0x79A1C743u, "sceUsbAccGetAuthStat", h, true);
    // sceUsbCam_driver (49 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetupMic"); reg.register_handler("sceUsbCam_driver", 0x03ED7A82u, "sceUsbCamSetupMic", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetMicGain"); reg.register_handler("sceUsbCam_driver", 0x08AEE98Au, "sceUsbCamSetMicGain", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetContrast"); reg.register_handler("sceUsbCam_driver", 0x09C26C7Eu, "sceUsbCamSetContrast", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetupStillEx"); reg.register_handler("sceUsbCam_driver", 0x0A41A298u, "sceUsbCamSetupStillEx", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetAutoImageReverseState"); reg.register_handler("sceUsbCam_driver", 0x11A1F128u, "sceUsbCamGetAutoImageReverseState", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetupVideo"); reg.register_handler("sceUsbCam_driver", 0x17F7B2FBu, "sceUsbCamSetupVideo", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStillPollInputEnd"); reg.register_handler("sceUsbCam_driver", 0x1A46CFE7u, "sceUsbCamStillPollInputEnd", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetEvLevel"); reg.register_handler("sceUsbCam_driver", 0x1D686870u, "sceUsbCamSetEvLevel", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetEvLevel"); reg.register_handler("sceUsbCam_driver", 0x2BCD50C0u, "sceUsbCamGetEvLevel", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetupMicEx"); reg.register_handler("sceUsbCam_driver", 0x2E930264u, "sceUsbCamSetupMicEx", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamReadMicBlocking"); reg.register_handler("sceUsbCam_driver", 0x36636925u, "sceUsbCamReadMicBlocking", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetSaturation"); reg.register_handler("sceUsbCam_driver", 0x383E9FA8u, "sceUsbCamGetSaturation", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamReadMic"); reg.register_handler("sceUsbCam_driver", 0x3DC0088Eu, "sceUsbCamReadMic", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetupStill"); reg.register_handler("sceUsbCam_driver", 0x3F0CF289u, "sceUsbCamSetupStill", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamUnregisterLensRotationCallback"); reg.register_handler("sceUsbCam_driver", 0x41EE8797u, "sceUsbCamUnregisterLensRotationCallback", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetLensDirection"); reg.register_handler("sceUsbCam_driver", 0x4C34F553u, "sceUsbCamGetLensDirection", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetBrightness"); reg.register_handler("sceUsbCam_driver", 0x4F3D84D5u, "sceUsbCamSetBrightness", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStopMic"); reg.register_handler("sceUsbCam_driver", 0x5145868Au, "sceUsbCamStopMic", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStartVideo"); reg.register_handler("sceUsbCam_driver", 0x574A8C3Fu, "sceUsbCamStartVideo", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetMicDataLength"); reg.register_handler("sceUsbCam_driver", 0x5778B452u, "sceUsbCamGetMicDataLength", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStillInputBlocking"); reg.register_handler("sceUsbCam_driver", 0x61BE5CACu, "sceUsbCamStillInputBlocking", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetSharpness"); reg.register_handler("sceUsbCam_driver", 0x622F83CCu, "sceUsbCamSetSharpness", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetAntiFlicker"); reg.register_handler("sceUsbCam_driver", 0x6784E6A8u, "sceUsbCamSetAntiFlicker", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStopVideo"); reg.register_handler("sceUsbCam_driver", 0x6CF32CB9u, "sceUsbCamStopVideo", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetSaturation"); reg.register_handler("sceUsbCam_driver", 0x6E205974u, "sceUsbCamSetSaturation", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetBrightness"); reg.register_handler("sceUsbCam_driver", 0x70F522C5u, "sceUsbCamGetBrightness", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStillWaitInputEnd"); reg.register_handler("sceUsbCam_driver", 0x7563AFA1u, "sceUsbCamStillWaitInputEnd", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamReadVideoFrameBlocking"); reg.register_handler("sceUsbCam_driver", 0x7DAC0C71u, "sceUsbCamReadVideoFrameBlocking", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStartMic"); reg.register_handler("sceUsbCam_driver", 0x82A64030u, "sceUsbCamStartMic", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetReverseMode"); reg.register_handler("sceUsbCam_driver", 0x951BEDF5u, "sceUsbCamSetReverseMode", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetImageEffectMode"); reg.register_handler("sceUsbCam_driver", 0x994471E0u, "sceUsbCamGetImageEffectMode", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamReadVideoFrame"); reg.register_handler("sceUsbCam_driver", 0x99D86281u, "sceUsbCamReadVideoFrame", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetZoom"); reg.register_handler("sceUsbCam_driver", 0x9E8AAF8Du, "sceUsbCamGetZoom", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetContrast"); reg.register_handler("sceUsbCam_driver", 0xA063A957u, "sceUsbCamGetContrast", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStillCancelInput"); reg.register_handler("sceUsbCam_driver", 0xA720937Cu, "sceUsbCamStillCancelInput", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetAntiFlicker"); reg.register_handler("sceUsbCam_driver", 0xAA7D94BAu, "sceUsbCamGetAntiFlicker", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamWaitReadMicEnd"); reg.register_handler("sceUsbCam_driver", 0xB048A67Du, "sceUsbCamWaitReadMicEnd", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetZoom"); reg.register_handler("sceUsbCam_driver", 0xC484901Fu, "sceUsbCamSetZoom", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetupVideoEx"); reg.register_handler("sceUsbCam_driver", 0xCFE9E999u, "sceUsbCamSetupVideoEx", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamRegisterLensRotationCallback"); reg.register_handler("sceUsbCam_driver", 0xD293A100u, "sceUsbCamRegisterLensRotationCallback", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamSetImageEffectMode"); reg.register_handler("sceUsbCam_driver", 0xD4876173u, "sceUsbCamSetImageEffectMode", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetReverseMode"); reg.register_handler("sceUsbCam_driver", 0xD5279339u, "sceUsbCamGetReverseMode", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetReadVideoFrameSize"); reg.register_handler("sceUsbCam_driver", 0xDF9D0C92u, "sceUsbCamGetReadVideoFrameSize", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStillGetInputLength"); reg.register_handler("sceUsbCam_driver", 0xE5959C36u, "sceUsbCamStillGetInputLength", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamPollReadMicEnd"); reg.register_handler("sceUsbCam_driver", 0xF8847F60u, "sceUsbCamPollReadMicEnd", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamWaitReadVideoFrameEnd"); reg.register_handler("sceUsbCam_driver", 0xF90B2293u, "sceUsbCamWaitReadVideoFrameEnd", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamAutoImageReverseSW"); reg.register_handler("sceUsbCam_driver", 0xF93C4669u, "sceUsbCamAutoImageReverseSW", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamStillInput"); reg.register_handler("sceUsbCam_driver", 0xFB0A6C5Du, "sceUsbCamStillInput", h, true);
    h = lookup_user_handler(reg, "sceUsbCam", "sceUsbCamGetSharpness"); reg.register_handler("sceUsbCam_driver", 0xFDB68C23u, "sceUsbCamGetSharpness", h, true);
    // sceUsbGps_driver (12 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsSetInitDataLocation"); reg.register_handler("sceUsbGps_driver", 0x268F95CAu, "sceUsbGpsSetInitDataLocation", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsGetPowerSaveMode"); reg.register_handler("sceUsbGps_driver", 0x31F95CDEu, "sceUsbGpsGetPowerSaveMode", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsGetInitDataLocation"); reg.register_handler("sceUsbGps_driver", 0x54D26AA4u, "sceUsbGpsGetInitDataLocation", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsGetStaticNavMode"); reg.register_handler("sceUsbGps_driver", 0x5881C826u, "sceUsbGpsGetStaticNavMode", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsSaveInitData"); reg.register_handler("sceUsbGps_driver", 0x69E4AAA8u, "sceUsbGpsSaveInitData", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsClose"); reg.register_handler("sceUsbGps_driver", 0x6EED4811u, "sceUsbGpsClose", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsGetState"); reg.register_handler("sceUsbGps_driver", 0x7C16AC3Au, "sceUsbGpsGetState", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsGetData"); reg.register_handler("sceUsbGps_driver", 0x934EC2B2u, "sceUsbGpsGetData", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsSetPowerSaveMode"); reg.register_handler("sceUsbGps_driver", 0x9D8F99E8u, "sceUsbGpsSetPowerSaveMode", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsOpen"); reg.register_handler("sceUsbGps_driver", 0x9F267D34u, "sceUsbGpsOpen", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsReset"); reg.register_handler("sceUsbGps_driver", 0xA259CD67u, "sceUsbGpsReset", h, true);
    h = lookup_user_handler(reg, "sceUsbGps", "sceUsbGpsSetStaticNavMode"); reg.register_handler("sceUsbGps_driver", 0xA8ED0BC2u, "sceUsbGpsSetStaticNavMode", h, true);
    // sceUsbMic_driver (7 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceUsbMic", "sceUsbMicPollInputEnd"); reg.register_handler("sceUsbMic_driver", 0x06128E42u, "sceUsbMicPollInputEnd", h, true);
    h = lookup_user_handler(reg, "sceUsbMic", "sceUsbMicInputBlocking"); reg.register_handler("sceUsbMic_driver", 0x2E6DCDCDu, "sceUsbMicInputBlocking", h, true);
    h = lookup_user_handler(reg, "sceUsbMic", "sceUsbMicInputInitEx"); reg.register_handler("sceUsbMic_driver", 0x45310F07u, "sceUsbMicInputInitEx", h, true);
    h = lookup_user_handler(reg, "sceUsbMic", "sceUsbMicInput"); reg.register_handler("sceUsbMic_driver", 0x5F7F368Du, "sceUsbMicInput", h, true);
    h = lookup_user_handler(reg, "sceUsbMic", "sceUsbMicGetInputLength"); reg.register_handler("sceUsbMic_driver", 0x63400E20u, "sceUsbMicGetInputLength", h, true);
    h = lookup_user_handler(reg, "sceUsbMic", "sceUsbMicInputInit"); reg.register_handler("sceUsbMic_driver", 0xB8E536EBu, "sceUsbMicInputInit", h, true);
    h = lookup_user_handler(reg, "sceUsbMic", "sceUsbMicWaitInputEnd"); reg.register_handler("sceUsbMic_driver", 0xF899001Cu, "sceUsbMicWaitInputEnd", h, true);
    // sceUsb_driver (10 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceUsb", "sceUsbGetDrvState"); reg.register_handler("sceUsb_driver", 0x112CC951u, "sceUsbGetDrvState", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbWaitCancel"); reg.register_handler("sceUsb_driver", 0x1C360735u, "sceUsbWaitCancel", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbGetDrvList"); reg.register_handler("sceUsb_driver", 0x4E537366u, "sceUsbGetDrvList", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbActivate"); reg.register_handler("sceUsb_driver", 0x586DB82Cu, "sceUsbActivate", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbWaitState"); reg.register_handler("sceUsb_driver", 0x5BE0E002u, "sceUsbWaitState", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbWaitStateCB"); reg.register_handler("sceUsb_driver", 0x616F2B61u, "sceUsbWaitStateCB", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbStart"); reg.register_handler("sceUsb_driver", 0xAE5DE6AFu, "sceUsbStart", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbGetState"); reg.register_handler("sceUsb_driver", 0xC21645A4u, "sceUsbGetState", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbStop"); reg.register_handler("sceUsb_driver", 0xC2464FA0u, "sceUsbStop", h, true);
    h = lookup_user_handler(reg, "sceUsb", "sceUsbDeactivate"); reg.register_handler("sceUsb_driver", 0xC572A9C8u, "sceUsbDeactivate", h, true);
    // sceUsbstor_driver (1 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceUsbstor", "sceUsbstorGetStatus"); reg.register_handler("sceUsbstor_driver", 0x60066CFEu, "sceUsbstorGetStatus", h, true);
    // sceWlanDrv_driver (1 APIs wired to existing real user-mode handlers)
    h = lookup_user_handler(reg, "sceWlanDrv", "sceWlanDevIsPowerOn"); reg.register_handler("sceWlanDrv_driver", 0x996E5994u, "sceWlanDevIsPowerOn", h, true);
    // Resolved from pspdev/psp-ghidra-scripts (12 exact matches to real handlers)
    h = lookup_user_handler(reg, "sceGe_user", "sceGeListUpdateStallAddr"); reg.register_handler("sceGe_driver", 0x7CFD2733u, "sceGeListUpdateStallAddr", h, true);
    h = lookup_user_handler(reg, "sceAudio", "sceAudioSRCChReserve"); reg.register_handler("sceAudio_driver", 0x38553111u, "sceAudioSRCChReserve", h, true);
    h = lookup_user_handler(reg, "sceAudio", "sceAudioSRCChRelease"); reg.register_handler("sceAudio_driver", 0x5C37C0AEu, "sceAudioSRCChRelease", h, true);
    h = lookup_user_handler(reg, "sceAudio", "sceAudioGetChannelRestLength"); reg.register_handler("sceAudio_driver", 0xB011922Fu, "sceAudioGetChannelRestLength", h, true);
    h = lookup_user_handler(reg, "sceAudio", "sceAudioSRCOutputBlocking"); reg.register_handler("sceAudio_driver", 0xE0727056u, "sceAudioSRCOutputBlocking", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerSetPowerSwMode"); reg.register_handler("scePower_driver", 0x0CD21B1Fu, "scePowerSetPowerSwMode", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetPowerSwMode"); reg.register_handler("scePower_driver", 0x165CE085u, "scePowerGetPowerSwMode", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetInnerTemp"); reg.register_handler("scePower_driver", 0x23436A4Au, "scePowerGetInnerTemp", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBacklightMaximum"); reg.register_handler("scePower_driver", 0x442BFBACu, "scePowerGetBacklightMaximum", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIsSuspendRequired"); reg.register_handler("scePower_driver", 0x78A1A796u, "scePowerIsSuspendRequired", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetForceSuspendCapacity"); reg.register_handler("scePower_driver", 0xE8E4E204u, "scePowerGetForceSuspendCapacity", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryFullCapacity"); reg.register_handler("scePower_driver", 0xFD18A0FFu, "scePowerGetBatteryFullCapacity", h, true);
    // Resolved from Spenon-dev/PSPLibDoc ePSPVitaLibDoc_3.73.xml (exact matches to real handlers)
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetBrightness"); reg.register_handler("sceDisplay_driver", 0x0043973Fu, "sceDisplayGetBrightness", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplaySetResumeMode"); reg.register_handler("sceDisplay_driver", 0x03F16FD4u, "sceDisplaySetResumeMode", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBusClockFrequencyInt"); reg.register_handler("scePower_driver", 0x04711DFBu, "scePowerGetBusClockFrequencyInt", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerBatteryUpdateInfo"); reg.register_handler("scePower_driver", 0x0DA940D2u, "scePowerBatteryUpdateInfo", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerTick"); reg.register_handler("scePower_driver", 0x0EFEE60Eu, "scePowerTick", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIdleTimerEnable"); reg.register_handler("scePower_driver", 0x1E3B1FAEu, "scePowerIdleTimerEnable", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetFramePerSec"); reg.register_handler("sceDisplay_driver", 0x1EAA0BDCu, "sceDisplayGetFramePerSec", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetVcount"); reg.register_handler("sceDisplay_driver", 0x1FBE8856u, "sceDisplayGetVcount", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBusClockFrequencyFloat"); reg.register_handler("scePower_driver", 0x1FF8DA3Bu, "scePowerGetBusClockFrequencyFloat", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerUnregisterCallback"); reg.register_handler("scePower_driver", 0x315B8CB6u, "scePowerUnregisterCallback", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryLifePercent"); reg.register_handler("scePower_driver", 0x31AEA94Cu, "scePowerGetBatteryLifePercent", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplaySetHoldMode"); reg.register_handler("sceDisplay_driver", 0x3552AB11u, "sceDisplaySetHoldMode", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryTemp"); reg.register_handler("scePower_driver", 0x40870DACu, "scePowerGetBatteryTemp", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryRemainCapacity"); reg.register_handler("scePower_driver", 0x41ADFF48u, "scePowerGetBatteryRemainCapacity", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerSetClockFrequency"); reg.register_handler("scePower_driver", 0x469989ADu, "scePowerSetClockFrequency", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetResumeMode"); reg.register_handler("sceDisplay_driver", 0x46CC2336u, "sceDisplayGetResumeMode", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerSetCpuClockFrequency"); reg.register_handler("scePower_driver", 0x53808CBBu, "scePowerSetCpuClockFrequency", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIsRequest"); reg.register_handler("scePower_driver", 0x566B8353u, "scePowerIsRequest", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayIsVblank"); reg.register_handler("sceDisplay_driver", 0x572D7804u, "sceDisplayIsVblank", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayWaitVblankCB"); reg.register_handler("sceDisplay_driver", 0x58E8680Eu, "sceDisplayWaitVblankCB", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerVolatileMemUnlock"); reg.register_handler("scePower_driver", 0x5978B1C2u, "scePowerVolatileMemUnlock", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerRequestSuspend"); reg.register_handler("scePower_driver", 0x5C1333B7u, "scePowerRequestSuspend", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryChargingStatus"); reg.register_handler("scePower_driver", 0x67492C52u, "scePowerGetBatteryChargingStatus", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerVolatileMemLock"); reg.register_handler("scePower_driver", 0x70F42744u, "scePowerVolatileMemLock", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayIsVsync"); reg.register_handler("sceDisplay_driver", 0x71695015u, "sceDisplayIsVsync", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerRegisterCallback"); reg.register_handler("scePower_driver", 0x766CD857u, "scePowerRegisterCallback", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIsBatteryCharging"); reg.register_handler("scePower_driver", 0x7A9EA6DEu, "scePowerIsBatteryCharging", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetLowBatteryCapacity"); reg.register_handler("scePower_driver", 0x7B908CAAu, "scePowerGetLowBatteryCapacity", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIsPowerOnline"); reg.register_handler("scePower_driver", 0x872F4ECEu, "scePowerIsPowerOnline", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIsBatteryExist"); reg.register_handler("scePower_driver", 0x8C873AA7u, "scePowerIsBatteryExist", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIdleTimerDisable"); reg.register_handler("scePower_driver", 0x961A06A5u, "scePowerIdleTimerDisable", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryElec"); reg.register_handler("scePower_driver", 0x993B8C4Au, "scePowerGetBatteryElec", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayIsForeground"); reg.register_handler("sceDisplay_driver", 0x99E358F1u, "sceDisplayIsForeground", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerRequestStandby"); reg.register_handler("scePower_driver", 0x9B44CFD9u, "scePowerRequestStandby", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplaySetFrameBuf"); reg.register_handler("sceDisplay_driver", 0xA38B3F89u, "sceDisplaySetFrameBuf", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerVolatileMemTryLock"); reg.register_handler("scePower_driver", 0xA882AEB7u, "scePowerVolatileMemTryLock", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayWaitVblankStart"); reg.register_handler("sceDisplay_driver", 0xB0942511u, "sceDisplayWaitVblankStart", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetResumeCount"); reg.register_handler("scePower_driver", 0xB45C9066u, "scePowerGetResumeCount", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerSetBusClockFrequency"); reg.register_handler("scePower_driver", 0xB71A8B2Fu, "scePowerSetBusClockFrequency", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryLifeTime"); reg.register_handler("scePower_driver", 0xC79F9157u, "scePowerGetBatteryLifeTime", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayAdjustAccumulatedHcount"); reg.register_handler("sceDisplay_driver", 0xD81A8FF9u, "sceDisplayAdjustAccumulatedHcount", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetCpuClockFrequencyFloat"); reg.register_handler("scePower_driver", 0xDC4395E2u, "scePowerGetCpuClockFrequencyFloat", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetIdleTimer"); reg.register_handler("scePower_driver", 0xDF336CDEu, "scePowerGetIdleTimer", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayWaitVblankStartCB"); reg.register_handler("sceDisplay_driver", 0xE38CA615u, "sceDisplayWaitVblankStartCB", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetCurrentHcount"); reg.register_handler("sceDisplay_driver", 0xEC80D435u, "sceDisplayGetCurrentHcount", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerGetBatteryVolt"); reg.register_handler("scePower_driver", 0xF7DE0E81u, "scePowerGetBatteryVolt", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetAccumulatedHcount"); reg.register_handler("sceDisplay_driver", 0xF84D16CCu, "sceDisplayGetAccumulatedHcount", h, true);
    h = lookup_user_handler(reg, "scePower", "scePowerIsLowBattery"); reg.register_handler("scePower_driver", 0xFA651CE1u, "scePowerIsLowBattery", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayGetFrameBuf"); reg.register_handler("sceDisplay_driver", 0xFBB369FDu, "sceDisplayGetFrameBuf", h, true);
    h = lookup_user_handler(reg, "sceDisplay", "sceDisplayWaitVblank"); reg.register_handler("sceDisplay_driver", 0xFE5884EFu, "sceDisplayWaitVblank", h, true);
}

} // namespace anypsp::prx
