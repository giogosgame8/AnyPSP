#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

// Clean-room Wave G: hardware & kernel drivers (Dmacplus, MScm, Lcdc, Ata, Power, LoadExec).
void wg_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void wg_one(CpuContext* ctx) { ctx->r[2] = 1; }
void wg_lcdc_width(CpuContext* ctx) { ctx->r[2] = 480; }
void wg_lcdc_height(CpuContext* ctx) { ctx->r[2] = 272; }
void wg_ms_inserted(CpuContext* ctx) { ctx->r[2] = 1; }

} // namespace

void register_sce_wave_g(nid::NidRegistry& reg) {
    reg.stands_for_missing(&wg_ok);
    // sceDmacplus_driver (53 named APIs)
    reg.register_handler("sceDmacplus_driver", 0x0DA570C1u, "sceDmacplusAcquireIntr", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x168836CFu, "sceDmacplusAvcSuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x1D73DDA8u, "sceDmacplusAvcDoAVCdec", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x1E7483D0u, "sceDmacplusAvcQuerySuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x1F5A80D0u, "sceDmacplusMe2ScInit", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x241601AEu, "sceDmacplusLcdcGetFormat", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x28558DBFu, "sceDmacplusSc128TryMemcpy", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x29B50A82u, "sceDmacplusLcdcSetBaseAddr", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x2D5940FFu, "sceDmacplusMe2ScLLI", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x3438DA0Bu, "sceDmacplusSc2MeLLI", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x3A98EE05u, "sceDmacplusAvcSync", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x3DB353DBu, "sceDmacplusSc128Suspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x410ED0DDu, "sceDmacplusSc128QuerySuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x42BEB349u, "sceDmacplusLcdcResume", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x4B980588u, "sceDmacplusSc2MeNormal16", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x4F1B8D26u, "sceDmacplusSc128End", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x576522BCu, "sceDmacplusLcdcDisable", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x58C380BBu, "sceDmacplusLcdcGetBaseAddr", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x58DE4914u, "sceDmacplusSc2MeSync", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x5E32C8AFu, "sceDmacplusAvcResume", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x6AA3D654u, "sceDmacplusQueryIntr", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x6D4F8BD7u, "sceDmacplusMe2ScSuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x74323807u, "sceDmacplusAvcDoVME", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x78A55D62u, "sceDmacplusMe2ScResume", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x7AAE5443u, "sceDmacplusAvcEnd", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x853C5EC6u, "sceDmacplusSuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x8AE579CDu, "sceDmacplusLcdcSetFormat", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x9393B40Du, "sceDmacplusMe2ScQuerySuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0x97DCBBBFu, "sceDmacplusSc128Resume", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xA7B05225u, "sceDmacplusEnableIntr", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xAB49D2CBu, "sceDmacplusMe2ScSync", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xB2EFA681u, "sceDmacplusAvcSetDestConf", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xB6592A56u, "sceDmacplusSc128Init", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xBE693828u, "sceDmacplusMe2ScNormal16", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xBEC10779u, "sceDmacplusAvcInit", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xBF939272u, "sceDmacplusDisableIntr", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xC3236D69u, "sceDmacplusLcdcQuerySuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xC5B75E09u, "sceDmacplusSc2MeResume", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xC748491Du, "sceDmacplusQuerySuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xC7D33466u, "sceDmacplusSc128Memcpy", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xC8336549u, "sceDmacplusLcdcSuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xCDB039A7u, "sceDmacplusLcdcEnd", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xD0464B29u, "sceDmacplusSc2MeQuerySuspend", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xD1E1567Eu, "sceDmacplusMe2ScEnd", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xD49A5922u, "sceDmacplusResume", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xDF32F547u, "sceDmacplusInit", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xE6219C61u, "sceDmacplusEnd", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xF7DEC189u, "sceDmacplusSc2MeEnd", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xF8C7C180u, "sceDmacplusLcdcEnable", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xFD183BCFu, "sceDmacplusSc128LLI", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xFD8B15BCu, "sceDmacplusSc2MeInit", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xFE3F3228u, "sceDmacplusLcdcInit", &wg_ok, true);
    reg.register_handler("sceDmacplus_driver", 0xFEE3392Cu, "sceDmacplusSc2MeSuspend", &wg_ok, true);
    // sceMScm_driver (46 named APIs)
    reg.register_handler("sceMScm_driver", 0x0128147Bu, "sceMScmWriteMSReg", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x08A1EC6Bu, "sceMScmUnRegisterCLD", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x0A054CDAu, "sceMScmHCLastStatus", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x0D8D6A54u, "sceMScmQueryMSCMStatus", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x12BD8FECu, "sceMScmRegisterCLD", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x18DD6E90u, "sceMScmWaitAndEndDMA", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x21183216u, "sceMScmWriteDataPIO", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x2AD0A649u, "sceMScmGetSlotState", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x2D7C40FAu, "sceMScmWaitHCIntr", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x34124B97u, "sceMScmTPCGetIntHelper", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x36921225u, "sceMScmTPCReadShortData", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x3FFE76E5u, "sceMScmTPCSetCmdHelper", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x42A40895u, "sceMScmReadMSReg", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x4451D813u, "sceMScmDetachCLD", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x46AAC4E5u, "sceMScmSendTPCDMA", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x494FB570u, "sceMScmTPCExSetCmdHelper", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x4E4C3099u, "sceMScmIconStartUcode", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x4E923738u, "sceMScmStartModule", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x4FA42259u, "sceMScmTPCExSetCmd", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x54B3A3F1u, "sceMScmGetCLDM", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x5AB92658u, "sceMScmGetRegisteredCLDMCount", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x5BAAB238u, "sceMScmRegisterCLDM", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x68C14F25u, "sceMScmStopModule", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x6C8AEF0Bu, "sceMScmWriteMSRegHelper", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x6F4F7E4Cu, "sceMScmIconStopUcode", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x7B5396BAu, "sceMScmSetPullDownReg", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x907D7766u, "sceMScmSendTPC", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x97290A44u, "sceMScmStartWriteDataDMA", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0x9A5CB5CCu, "sceMScmUnRegisterCLDM", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xAA67D87Au, "sceMScmResetHC", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xB01C378Cu, "sceMScmClearALEvents", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xB1D1C718u, "sceMScmSetHCTransferMode", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xBE455B5Du, "sceMScmReadDataPIO", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xC003705Du, "sceMScmIconLoadUcode", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xCBB2BF6Fu, "sceMScmReadMSRegHelper", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xCFD8F662u, "sceMScmIconResetIcon", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xD6DB3199u, "sceMScmGetHCTransferMode", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xDE188BB6u, "sceMScmStartReadDataDMA", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xE24B5D0Cu, "sceMScmHCSetBusyCount", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xEF42A4A3u, "sceMScmTPCWriteShortData", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xF0CC24D1u, "sceMScmSetPullDownRegByDesc", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xF1133DAFu, "sceMScmTPCSetRWRegAdrs", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xF1924A06u, "sceMScmSetSlotPower", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xF82AF926u, "sceMScmTPCSetCmd", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xFCD92C74u, "sceMScmGetSlotPower", &wg_ok, true);
    reg.register_handler("sceMScm_driver", 0xFF6C50D8u, "sceMScmTPCGetInt", &wg_ok, true);
    // sceLcdc_driver (20 named APIs)
    reg.register_handler("sceLcdc_driver", 0x01F72D52u, "sceLcdcReadUnderflow", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x0214C485u, "sceLcdcDisable", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x069F1235u, "sceLcdcSetMode", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x0E8E8774u, "sceLcdcEnd", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x181A79C0u, "sceLcdcGetVsyncTimings", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x2D754437u, "sceLcdcReadVPC", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x30F4F885u, "sceLcdcSetHOffset", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x3505CFF1u, "sceLcdcReset", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x401E37B5u, "sceLcdcGetCyclesPerPixel", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x431799CBu, "sceLcdcEnable", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x4859FB73u, "sceLcdcCheckMode", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x6B405E8Fu, "sceLcdcReadHPC", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0x8B828467u, "sceLcdcGetMode", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0xA66D6D1Cu, "sceLcdcGetPixelClockFreq", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0xB55500A3u, "sceLcdcInit", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0xC44044E9u, "sceLcdcGetHsyncFreq", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0xC6F10C77u, "sceLcdcResume", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0xD963AFE5u, "sceLcdcGetVsyncFreq", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0xDCD51769u, "sceLcdcSuspend", &wg_ok, true);
    reg.register_handler("sceLcdc_driver", 0xDE3D8FD2u, "sceLcdcGetLcdcClockFreq", &wg_ok, true);
    // sceAta_driver (73 named APIs)
    reg.register_handler("sceAta_driver", 0x010F750Bu, "sceAtaExecSetFeaturesCmd", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x01248DA2u, "sceAtaAhbClearIntr", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x071D3D4Du, "sceAtaTerm", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x0B53CAD8u, "sceAtaGetByteLimitCount", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x110D3739u, "sceAtaSetDriveStat", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x12805193u, "sceAtaAhbSetupBus", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x1C29566Bu, "sceAtaGetIntrStateFlag", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x1C8DA2FDu, "sceAtaSetDeviceIntr", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x1DF6C4D2u, "sceAtaExecCmd", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x1E6202F8u, "sceAtaAhbGetIntrMask", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x1F05F48Cu, "sceAtaCheckXferReady", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x298DDC3Du, "sceAtaAhbInit", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x2AE26E08u, "sceAtaSetDescriptorTableIntr", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x2E32045Au, "sceAtaAhbSetIntrMask", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x322460B6u, "sceAtaAhbSetAHBCtl", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x3A61BF97u, "sceAtaIsNormalDriveStat", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x3AA3FA39u, "sceAtaSelectDevice", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x4844EB0Cu, "sceAtaAhbSetPioTiming", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x52D9A4CAu, "sceAtaGetAtaDrive", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x68DEA2FFu, "sceAtaClearIntrStateFlag", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x6C58F096u, "sceAtaWaitBusBusy1", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x6DE1C65Fu, "sceAtaAccessDataPortIE", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x6E639701u, "sceAtaScanDevice", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x6FC42083u, "sceAtaIsDvdDrive", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x6FD8E2ABu, "sceAtaDisplayReqSense", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x7BBA095Cu, "sceAtaClearDriveStat", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x7C6B31D8u, "sceAtaDisplayIPD", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x7DE9E14Au, "sceAtaAhbEnableIntr", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x7F551D66u, "sceAtaSetIntrStateFlag", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x84E14690u, "sceAtaCheckPacketCmdComplete", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x8CADA96Bu, "sceAtaAhbGetDDRSize", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x943FC7ACu, "sceAtaAhbGetDevStat", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x9AE67E14u, "sceAtaGetDriveStat", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x9CA52F94u, "sceAtaExecIPDCmd", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0x9D98086Eu, "sceAtaSetBusErrorIntr", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xA62258FDu, "sceAtaAhbGetRevisionId", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xA77C230Bu, "sceAtaWaitBusBusyIE", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xAB66789Bu, "sceAtaExecCmdIE", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xAC800B1Du, "sceAtaDisableClkIo", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xAC84FF0Au, "sceAtaAhbSetUDMATiming", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xACCEE63Fu, "sceAtaDoSoftResetBit", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xACFF7CB5u, "sceAtaIsReadableDriveStat", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xAE100256u, "sceAtaAhbSetAtaBlock", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xB176BB2Eu, "sceAtaInit", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xB6BED47Eu, "sceAtaAccessDataPort", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xB7F5B2CAu, "sceAtaSetIntrFlag", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xB863FD83u, "sceAtaCheckDeviceReady", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xB985F2B0u, "sceAtaAhbSetDDRSize", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xB9C9F2E4u, "sceAtaExecSeekCmd", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xBA09142Au, "sceAtaCheckXferReadyIE", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xBDD30DEEu, "sceAtaExecPacketCmdIE", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xBDEA51A5u, "sceAtaExecIdleStandbyCmd", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xBE07B3A7u, "sceAtaGetErrorCodeFromReqSense", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xC10F87ABu, "sceAtaAhbGetEventFlag", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xC21318E6u, "sceAtaWaitBusBusy2", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xC4060B8Au, "sceAtaExecDeviceResetCmd", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xC74F04B7u, "sceAtaExecPacketCmd", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xC7B02795u, "sceAtaCheckPacketCmdCompleteIE", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xC8BC8B83u, "sceAtaStart", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xCDC50BF0u, "sceAtaStop", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xD1E6E175u, "sceAtaEnableClkIo", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xD6BF0B85u, "sceAtaAhbSetMDMATiming", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xD8E525CBu, "sceAtaGetIntrFlag", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xDCC8A89Eu, "sceAtaIsUmdDrive", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xE3F01009u, "sceAtaAhbReadIntr", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xEBB91566u, "sceAtaSetupAtaBlock", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xEFE3C7FAu, "sceAtaAccessDataPortTS", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xF512A273u, "sceAtaAhbSetPioCtl", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xF6AC2E5Du, "sceAtaAhbTerm", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xF76A5B9Cu, "sceAtaAhbGetAtaBlock", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xFC7B031Eu, "sceAtaExecPacketCmdTS", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xFCF939D9u, "sceAtaGetAtaCallBack", &wg_ok, true);
    reg.register_handler("sceAta_driver", 0xFDDF4C74u, "sceAtaExecPSPResetCmd", &wg_ok, true);
    // scePower_driver (36 named APIs)
    // 2026-12-28 verdict: five of these (RebootStart 79DB9421, LimitScCpuClock
    // D24E6BEB, GetLedOffTiming E8685403, SetWakeupCondition F535D928,
    // LimitPllClock F9B4DEA1) are SHA-1 twins of pending psplibdoc entries;
    // they stay wg_ok stubs until firmware behavioral evidence exists.
    reg.register_handler("scePower_driver", 0x1BA2FCAEu, "scePowerSetIdleCallback", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x35B7662Eu, "scePowerGetSectionDescriptionEntry", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x79DB9421u, "scePowerRebootStart", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x9CE06934u, "scePowerInit", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xAD5BB433u, "scePowerEnd", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xD24E6BEBu, "scePowerLimitScCpuClock", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xE8685403u, "scePowerGetLedOffTiming", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xF535D928u, "scePowerSetWakeupCondition", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xF9B4DEA1u, "scePowerLimitPllClock", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x018AB235u, "scePowerSetDdrVoltage", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x0655D7C3u, "scePowerGetCurrentDdrStrength", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x071160B1u, "scePowerGetBatteryType", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x114B75ABu, "scePowerSetExclusiveWlan", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x12F8302Du, "scePowerSetTachyonVoltage", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x13D7CCE4u, "scePowerSetPllUseMask", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x16F965C9u, "scePowerGetDdrStrength", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x4E32E9B8u, "scePowerGetWatchDog", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x5F5006D2u, "scePowerGetUsbChargingCapability", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x6CF50928u, "scePowerLockForKernel", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x75906F9Au, "scePowerGetDdrVoltage", &wg_ok, true);
    reg.register_handler("scePower_driver", 0x9127E5B2u, "scePowerGetCurrentDdrVoltage", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xBADA8332u, "scePowerGetTachyonVoltage", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xC3024FE6u, "scePowerUnlockForKernel", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xD13377F7u, "scePowerSetDdrStrength", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xD7DD9D38u, "scePowerGetCurrentTachyonVoltage", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xE52B4362u, "scePowerCheckWlanCondition", &wg_ok, true);
    reg.register_handler("scePower_driver", 0xEEFB2ACFu, "scePowerLimitScBusClock", &wg_ok, true);
    // LoadExecForKernel (18 named APIs)
    reg.register_handler("LoadExecForKernel", 0x015DA036u, "sceKernelLoadExecBufferVSHUsbWlan", &wg_ok, true);
    reg.register_handler("LoadExecForKernel", 0x4D5C75BEu, "sceKernelLoadExecFromHost", &wg_ok, true);
    reg.register_handler("LoadExecForKernel", 0x62C459E1u, "sceKernelLoadExecBufferVSHPlain", &wg_ok, true);
    reg.register_handler("LoadExecForKernel", 0x71A1D738u, "sceKernelLoadExecBufferPlain", &wg_ok, true);
    reg.register_handler("LoadExecForKernel", 0x918782E8u, "sceKernelLoadExecBufferVSHFromHost", &wg_ok, true);
    reg.register_handler("LoadExecForKernel", 0xAC085B9Eu, "sceKernelLoadExecVSHFromHost", &wg_ok, true);
    reg.register_handler("LoadExecForKernel", 0xBB28E9B7u, "sceKernelLoadExecBufferPlain0", &wg_ok, true);
}

} // namespace anypsp::prx
