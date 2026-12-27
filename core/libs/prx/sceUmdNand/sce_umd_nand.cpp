#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <unordered_map>

namespace anypsp::prx {
namespace {

void wd_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void wd_one(CpuContext* ctx) { ctx->r[2] = 1; }

// sceUmd / sceUmdMan_driver state
uint32_t g_umd_drive_status = 0x32u; // PSP_UMD_READY | PSP_UMD_INITED | PSP_UMD_PRESENT
uint32_t g_umd_assigned = 1;
uint32_t g_umd_power = 1;
uint32_t g_umd_suspend_mode = 0;
uint32_t g_umd_error_status = 0;
std::unordered_map<uint32_t, uint32_t> g_umd_cbs;

void umd_set_status(CpuContext* ctx) { g_umd_drive_status = ctx->r[4]; ctx->r[2] = 0; }
void umd_get_status(CpuContext* ctx) { ctx->r[2] = g_umd_drive_status; }
void umd_set_assigned(CpuContext* ctx) { g_umd_assigned = ctx->r[4]; ctx->r[2] = 0; }
void umd_get_assigned(CpuContext* ctx) { ctx->r[2] = g_umd_assigned; }
void umd_set_suspend(CpuContext* ctx) { g_umd_suspend_mode = ctx->r[4]; ctx->r[2] = 0; }
void umd_get_suspend(CpuContext* ctx) { ctx->r[2] = g_umd_suspend_mode; }
void umd_set_error(CpuContext* ctx) { g_umd_error_status = ctx->r[4]; ctx->r[2] = 0; }
void umd_get_error(CpuContext* ctx) { ctx->r[2] = g_umd_error_status; }
void umd_get_power(CpuContext* ctx) { ctx->r[2] = g_umd_power; }
void umd_set_power(CpuContext* ctx) { g_umd_power = ctx->r[4]; ctx->r[2] = 0; }
void umd_reg_cb(CpuContext* ctx) { g_umd_cbs[ctx->r[4]] = ctx->r[4]; ctx->r[2] = 0; }
void umd_unreg_cb(CpuContext* ctx) { g_umd_cbs.erase(ctx->r[4]); ctx->r[2] = 0; }

// sceNand_driver state (PSP-1000/2000 32MB/64MB NAND geometry)
bool g_nand_wp = true;
bool g_nand_locked = false;
void nand_wp(CpuContext* ctx) { g_nand_wp = (ctx->r[4] != 0); ctx->r[2] = 0; }
void nand_lock(CpuContext* ctx) { g_nand_locked = true; ctx->r[2] = 0; }
void nand_unlock(CpuContext* ctx) { g_nand_locked = false; ctx->r[2] = 0; }
void nand_page_sz(CpuContext* ctx) { ctx->r[2] = 512; }
void nand_pages_per_blk(CpuContext* ctx) { ctx->r[2] = 32; }
void nand_total_blks(CpuContext* ctx) { ctx->r[2] = 2048; }
void nand_bad_blk(CpuContext* ctx) { ctx->r[2] = 0; }
void nand_verify_ecc(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_umd_nand(nid::NidRegistry& reg) {
    // sceUmd (63 named APIs)
    reg.register_handler("sceUmd", 0x075F1E0Bu, "sceUmdSetDetectUMDCallBackId", &wd_ok, true);
    reg.register_handler("sceUmd", 0x086DDC0Du, "sceUmdRegisterActivateCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x230666E3u, "sceUmdSetDriveStatus", &umd_set_status, true);
    reg.register_handler("sceUmd", 0x27A764A1u, "sceUmdUnRegisterGetUMDInfoCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0x2D81508Du, "sceUmdRegisterDeactivateCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x319ED97Cu, "sceUmdUnRegisterActivateCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0x340B7686u, "sceUmdGetDiscInfo", &wd_ok, true);
    reg.register_handler("sceUmd", 0x3925CBD8u, "sceUmdSetAssignedFlag", &umd_set_assigned, true);
    reg.register_handler("sceUmd", 0x3D0DECD5u, "sceUmdGetUserEventFlagId", &wd_ok, true);
    reg.register_handler("sceUmd", 0x46EBB729u, "sceUmdCheckMedium", &wd_one, true);
    reg.register_handler("sceUmd", 0x4832ABF3u, "sceUmdRegisterReplaceCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x4A9E5E29u, "sceUmdWaitDriveStatCB", &wd_ok, true);
    reg.register_handler("sceUmd", 0x4BA25F4Au, "sceUmdUnRegisterReplaceCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0x4C952ACFu, "sceUmdSetSuspendResumeMode", &umd_set_suspend, true);
    reg.register_handler("sceUmd", 0x5469DC37u, "sceUmdUnRegisterMediaPresentCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0x56202973u, "sceUmdWaitDriveStatWithTimer", &wd_ok, true);
    reg.register_handler("sceUmd", 0x6A41ED25u, "sceUmdGetSuspendResumeMode", &umd_get_suspend, true);
    reg.register_handler("sceUmd", 0x71F81482u, "sceUmdGetErrorStatus", &umd_get_error, true);
    reg.register_handler("sceUmd", 0x7850F057u, "sceUmdRegisterGetUMDInfoCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x87533940u, "sceUmdReplaceProhibit", &wd_ok, true);
    reg.register_handler("sceUmd", 0x8EF08FCEu, "sceUmdWaitDriveStat", &wd_ok, true);
    reg.register_handler("sceUmd", 0x9B22AED7u, "sceUmdSetErrorStatus", &umd_set_error, true);
    reg.register_handler("sceUmd", 0xAE53DC2Du, "sceUmdClearDriveStatus", &wd_ok, true);
    reg.register_handler("sceUmd", 0xAEE7404Du, "sceUmdRegisterUMDCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0xBBB5F05Cu, "sceUmdUnRegisterDeactivateCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0xBD2BDE07u, "sceUmdUnRegisterUMDCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0xC6183D47u, "sceUmdActivate", &wd_ok, true);
    reg.register_handler("sceUmd", 0xCBE9F02Au, "sceUmdReplacePermit", &wd_ok, true);
    reg.register_handler("sceUmd", 0xD01B2DC6u, "sceUmdGetAssignedFlag", &umd_get_assigned, true);
    reg.register_handler("sceUmd", 0xD45D1FE6u, "sceUmdGetDriveStatus", &umd_get_status, true);
    reg.register_handler("sceUmd", 0xE83742BAu, "sceUmdDeactivate", &wd_ok, true);
    reg.register_handler("sceUmd", 0xEB56097Eu, "sceUmdGetDetectUMDCallBackId", &wd_ok, true);
    reg.register_handler("sceUmd", 0xF8352373u, "sceUmdRegisterMediaPresentCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x003E3396u, "sceUmdGetUMDPower", &umd_get_power, true);
    reg.register_handler("sceUmd", 0x04D1AAD9u, "sceUmdUnRegisterPowerOnOffUMDCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0x08709F2Du, "sceUmdAssertLeptonWakeup", &wd_ok, true);
    reg.register_handler("sceUmd", 0x0F7E578Au, "sceUmdGetMediaManIntrEventFlagId", &wd_ok, true);
    reg.register_handler("sceUmd", 0x18624052u, "sceUmdRegisterGetUMDPowerOnOffCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x1A2485D2u, "sceUmdUseUMDDetectIntr", &wd_ok, true);
    reg.register_handler("sceUmd", 0x1E62CCA3u, "sceUmdSetIntrStateFlag", &wd_ok, true);
    reg.register_handler("sceUmd", 0x1FB77367u, "sceUmdRegisterActivateDVDCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x28355079u, "sceUmdRegisterSuspendResumeUMDCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x3342000Cu, "sceUmdIsUMD", &wd_ok, true);
    reg.register_handler("sceUmd", 0x3BA4EC53u, "sceUmdUnuseUMDDetectIntr", &wd_ok, true);
    reg.register_handler("sceUmd", 0x3CE40626u, "sceUmdGetIntrStateFlag", &wd_ok, true);
    reg.register_handler("sceUmd", 0x659587F7u, "sceUmdConvErrno", &wd_ok, true);
    reg.register_handler("sceUmd", 0x6AF9B50Au, "sceUmdCancelWaitDriveStat", &wd_ok, true);
    reg.register_handler("sceUmd", 0x725DFB14u, "sceUmdEnableUMDDetectIntr", &wd_ok, true);
    reg.register_handler("sceUmd", 0x7AA26C9Au, "sceUmdUnRegisterActivateDVDCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0x7F38693Eu, "sceUmdSetDeactivateData", &wd_ok, true);
    reg.register_handler("sceUmd", 0x7F40CC41u, "sceUmdDisableUMDDetectIntr", &wd_ok, true);
    reg.register_handler("sceUmd", 0x84231FCFu, "sceUmdRegisterPowerOnOffUMDCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0x8EF268ACu, "sceUmdUnRegisterInsertEjectUMDCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0x9CADBF19u, "sceUmdSetActivateData", &wd_ok, true);
    reg.register_handler("sceUmd", 0x9DCB2DA6u, "sceUmdSetResumeStatus", &wd_ok, true);
    reg.register_handler("sceUmd", 0xA140DEC2u, "sceUmdUnRegisterGetUMDPowerOnOffCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0xAD1444ABu, "sceUmdUseUMDInMsUsbWlan", &wd_ok, true);
    reg.register_handler("sceUmd", 0xAD18C797u, "sceUmdNegateLeptonWakeup", &wd_ok, true);
    reg.register_handler("sceUmd", 0xB8479844u, "sceUmdCallBackInit", &wd_ok, true);
    reg.register_handler("sceUmd", 0xBE17B77Cu, "sceUmdRegisterInsertEjectUMDCallBack", &umd_reg_cb, true);
    reg.register_handler("sceUmd", 0xE71270FAu, "sceUmdUnRegisterSuspendResumeUMDCallBack", &umd_unreg_cb, true);
    reg.register_handler("sceUmd", 0xF0C51280u, "sceUmdUnuseUMDInMsUsbWlan", &wd_ok, true);
    reg.register_handler("sceUmd", 0xFD3878D6u, "sceUmdSetSuspendStatus", &wd_ok, true);
    // sceUmdMan_driver (122 named APIs)
    reg.register_handler("sceUmdMan_driver", 0x08BD78C1u, "sceUmdManExecAtaCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x08EB09C8u, "sceUmdManSPKDisableIntr", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x0D14D540u, "sceUmdManGetBootFrom", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x0D3EA203u, "sceUmdManTerm", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x0DC8D26Du, "sceUmdManWaitSema", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x108B2322u, "sceUmdExecGetMediaInfoCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x14AAB3FCu, "sceUmdManSyncState", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x14D3381Cu, "sceUmdExecTestCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x18DE1880u, "sceUmdExecPrefetch10Cmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x1B19A313u, "sceUmdExecInquiryCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x1B1BF9FDu, "sceUmdExecRead10Cmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x1F9AFFF4u, "sceUmdManMediaPresent", &wd_one, true);
    reg.register_handler("sceUmdMan_driver", 0x1FBF6078u, "sceUmdManGetPower", &umd_get_power, true);
    reg.register_handler("sceUmdMan_driver", 0x208089C2u, "sceUmdManPowerOnOff", &umd_set_power, true);
    reg.register_handler("sceUmdMan_driver", 0x23C3C3D6u, "sceUmdManSPKEndCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x250E6975u, "sceUmdExecSeekCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x2787078Eu, "sceUmdManUnRegisterImposeCallBack", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x2A08FE9Au, "sceUmdExecPreventAllowMediaCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x2A39569Bu, "sceUmdExecModSenseCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x2C756C37u, "sceUmdManGetErrorStatus", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x2CBE959Bu, "sceUmdExecReqSenseCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x2E49311Eu, "sceUmdManGetFmtVersion", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x39704B6Eu, "sceUmdManSetEnableReadAhead", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x3A437AD7u, "sceUmdManRetryAdjust", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x3D44BABFu, "sceUmdExecReadUMDStructureCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x3DCFAA71u, "sceUmdManTaskIsInQueue", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x405B48A5u, "sceUmdManSPKCheckAuth", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x40BEB9D1u, "sceUmdManDVDDriveStart", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x4217E7F5u, "sceUmdManUnRegisterInsertEjectUMDCallBack", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x42D28DD1u, "sceUmdManGetReadyFlag", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x4581E306u, "sceUmdManGetPowerStat", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x47E2B6D8u, "sceUmdManGetUmdDrive", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x485D4925u, "sceUmdExecSetStreamingCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x4C6BF421u, "sceUmdManSPKStartStep3", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x4EA8EA5Du, "sceUmdManSPKInitConfiguration", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x4FB913A3u, "sceUmdManGetIntrStateFlag", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x5304CA4Au, "sceUmdManStartCommandTimer", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x552F671Au, "sceUmdManSPKRestart", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x58E3718Du, "sceUmdManSPKEnableIntr", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x5A302102u, "sceUmdManUMDDrivePreStart", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x5AA96415u, "sceUmdExecReadCapacityCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x5C026599u, "sceUmdManLPNReadAlive", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x60933ECDu, "sceUmdManIsDvdDrive", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x61C32A52u, "sceUmdExecSetAreaLimitCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x61EB07A5u, "sceUmdExecGetErrorLogCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x63ACFD28u, "sceUmdManSetDisableReadAhead", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x65E1B97Eu, "sceUmdExecGetEventStatusCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x66CB0CC4u, "sceUmdManSPKStartStep5", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x66F94A52u, "sceUmdManProbeRemainIcache", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x68577709u, "sceUmdExecAllocateFromReadCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x6A77A311u, "sceUmdManLPNCreateCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x6CB4A8D6u, "sceUmdManStopCommandTimer", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x6E7FC8F0u, "sceUmdManSPKStartStep4", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x7094E3A7u, "sceUmdExecSetAccessLimitCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x736AE133u, "sceUmdManLPNNegateWakeup", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x73966DE9u, "sceUmdManSPKStartCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x73E49F8Fu, "sceUmdExecClearCacheInfoCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x7C3D307Cu, "sceUmdManSPKGetMKI", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x7DF2A18Du, "sceUmdManSetAlarm", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x7EBAEA9Fu, "sceUmdManSPKStartStep0", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x7ED141FEu, "sceUmdManUMDDriveStart", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x7F482409u, "sceUmdManLeptonReset", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x84410A8Eu, "sceUmdManSetReadAheadSize", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x8609D1E4u, "sceUmdManGetDiscInfo", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x8634FFC7u, "sceUmdManSetUnCachedRead", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x8CFED611u, "sceUmdManStart", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x92F1CC33u, "sceUmdExecAdjustDataCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x93539196u, "sceUmdManGetPowerOnOffStat", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x96527E8Au, "sceUmdManRandTranslationReply", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x9814DCF3u, "sceUmdManGetQueueingTask", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x98345381u, "sceUmdExecReportCacheCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0x9F106F73u, "sceUmdManPollSema", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xA0B257A7u, "sceUmdManSPKStartStep2", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xA49E52E8u, "sceUmdManGpioIntrStart", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xA58946CAu, "sceUmdManSetCommandTimer", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xA8359E04u, "sceUmdManSPKSetupCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xAAA4ED91u, "sceUmdManGetDiscInfo4VSH", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xAF6D5838u, "sceUmdManGetDriveMode", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB0A43DA7u, "sceUmdManSignalSema", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB0A6DC55u, "sceUmdManCancelAlarm", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB2368381u, "sceUmdManCheckDeviceReady", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB2DDE9F8u, "sceUmdManInsertEjectMedia", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB3311B6Eu, "sceUmdManLPNGetVersion", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB4692D7Fu, "sceUmdManUMDDrivePostStart", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB511F821u, "sceUmdManLPNAssertWakeup", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB5CFC459u, "sceUmdManReset", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB69DFDB1u, "sceUmdManSoftReset", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xB989E127u, "sceUmdManLeptonAliveOnOff", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xBD13A488u, "sceUmdManGetProcessingTaskId", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xBEA40117u, "sceUmdManDeleteStateManThread", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xBF88476Fu, "sceUmdExecSetCDSpeedCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xBF8AED79u, "sceUmdManRegisterInsertEjectUMDCallBack", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xC1D7C860u, "sceUmdManGetXferStat", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xC25D7212u, "sceUmdExecGetConfigurationCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xC4A99D78u, "sceUmdManAbort", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xC83EB3E2u, "sceUmdManGpioIntrStop", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xC8D45A7Bu, "sceUmdManSetPowerOnOffStat", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xC984E1CFu, "sceUmdManSPKStartStep1", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xCA68F200u, "sceUmdManChangePowerMode", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xCAD31025u, "sceUmdManStop", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xCC80CFC6u, "sceUmdManActivate", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xCD48F9C2u, "sceUmdManLPNSetVersion", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xCEA5C857u, "sceUmdManSetCachedRead", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xCEE55E3Eu, "sceUmdExecModSelectCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xD1D4F296u, "sceUmdManGetCommandTimerFlag", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xD27D050Eu, "sceUmdManInit", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xD31DAD7Eu, "sceUmdExecSetLockLengthCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xD7A2F4A2u, "sceUmdExecReadDiscInfoCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xDABDB450u, "sceUmdManGpioSetup", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xDF407479u, "sceUmdManDriveStop", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xE192C10Au, "sceUmdManGetUmdDiscInfo", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xE2B0FB78u, "sceUmdManGetMediaFormat", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xE3F448E0u, "sceUmdExecStartStopUnitCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xE5B7EDC5u, "sceUmdExecMechaStatCmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xE779ECEFu, "sceUmdManGetInquiry", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xEC3426D1u, "sceUmdManIsUmdDrive", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xECA9476Eu, "sceUmdManCreateStateManThread", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xF65D819Fu, "sceUmdManRegisterImposeCallBack", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xF7C603A2u, "sceUmdManSPKAuthentication", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xF819E17Cu, "sceUmdExecReadMKICmd", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xFCFEF5FEu, "sceUmdManValidateUMD", &wd_ok, true);
    reg.register_handler("sceUmdMan_driver", 0xFD1A113Au, "sceUmdManSPKStopCmd", &wd_ok, true);
    // sceNand_driver (41 named APIs)
    reg.register_handler("sceNand_driver", 0x01F09203u, "sceNandIsBadBlock", &nand_bad_blk, true);
    reg.register_handler("sceNand_driver", 0x0ADC8686u, "sceNandWriteAccess", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x0F9BBBBDu, "sceNandResume", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x18B78661u, "sceNandVerifyEcc", &nand_verify_ecc, true);
    reg.register_handler("sceNand_driver", 0x2674CFFEu, "sceNandEraseAllBlock", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x2FF6081Bu, "sceNandDetectChipMakersBBM", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x3F76BC21u, "sceNandDumpWearBBMSize", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x41FFA822u, "sceNandUnlock", &nand_unlock, true);
    reg.register_handler("sceNand_driver", 0x5182C394u, "sceNandReadExtraOnly", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x5AC02755u, "sceNandVerifyBlockWithRetry", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x716CD2B2u, "sceNandWriteBlock", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x73A68408u, "sceNandSuspend", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x766756EFu, "sceNandReadAccess", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x7AF7B77Au, "sceNandReset", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x84EE5D76u, "sceNandSetWriteProtect", &nand_wp, true);
    reg.register_handler("sceNand_driver", 0x8932166Au, "sceNandWritePagesRawExtra", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x8933B2E0u, "sceNandEraseBlockWithRetry", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x89BDCA08u, "sceNandReadPages", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x8AF0AB9Fu, "sceNandWritePages", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x9B2AC433u, "sceNandTestBlock", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xA513BB12u, "sceNandInit", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xAE4438C7u, "sceNandLock", &nand_lock, true);
    reg.register_handler("sceNand_driver", 0xB07C41D4u, "sceNandGetPagesPerBlock", &nand_pages_per_blk, true);
    reg.register_handler("sceNand_driver", 0xB2B021E5u, "sceNandWriteBlockWithVerify", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xB795D2EDu, "sceNandCollectEcc", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xBADD5D46u, "sceNandWritePagesRawAll", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xC1376222u, "sceNandGetTotalBlocks", &nand_total_blks, true);
    reg.register_handler("sceNand_driver", 0xC29DA136u, "sceNandDoMarkAsBadBlock", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xC32EA051u, "sceNandReadBlockWithRetry", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xC478C1DEu, "sceNandReadPagesRawAll", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xCE9843E6u, "sceNandGetPageSize", &nand_page_sz, true);
    reg.register_handler("sceNand_driver", 0xD305870Eu, "sceNandEnd", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xD897C343u, "sceNandDetectChip", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xE05AE88Du, "sceNandReadPagesRawExtra", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xE41A11DEu, "sceNandReadStatus", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xEB0A0022u, "sceNandEraseBlock", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xEBA0E6C6u, "sceNandCountChipMakersBBM", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xEF55F193u, "sceNandCalcEcc", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0xFCDF7610u, "sceNandReadId", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x0BEE8F36u, "sceNandSetScramble", &wd_ok, true);
    reg.register_handler("sceNand_driver", 0x88CC9F72u, "sceNandCorrectEcc", &wd_ok, true);
}

} // namespace anypsp::prx
