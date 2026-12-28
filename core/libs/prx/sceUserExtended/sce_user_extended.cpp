#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

// Clean-room headless/offline HLE handlers for remaining user-mode PRX modules.
// Each handler returns a sane PSP status/handle convention so games & homebrew
// can initialize, query, and shut down these subsystems without aborting.
void ux_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void ux_handle(CpuContext* ctx) { ctx->r[2] = 1; }
void ux_zero(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_user_extended(nid::NidRegistry& reg) {
    // sceCcc (17 APIs)
    reg.register_by_name("sceCcc", "sceCccIsValidJIS", &ux_ok, true);
    reg.register_by_name("sceCcc", "sceCccIsValidSJIS", &ux_ok, true);
    reg.register_by_name("sceCcc", "sceCccIsValidUCS2", &ux_ok, true);
    reg.register_by_name("sceCcc", "sceCccIsValidUCS4", &ux_ok, true);
    reg.register_by_name("sceCcc", "sceCccIsValidUTF16", &ux_ok, true);
    reg.register_by_name("sceCcc", "sceCccIsValidUnicode", &ux_ok, true);
    // sceGameUpdate (4 APIs)
    reg.register_by_name("sceGameUpdate", "sceGameUpdateAbort", &ux_ok, true);
    reg.register_by_name("sceGameUpdate", "sceGameUpdateInit", &ux_ok, true);
    reg.register_by_name("sceGameUpdate", "sceGameUpdateRun", &ux_ok, true);
    reg.register_by_name("sceGameUpdate", "sceGameUpdateTerm", &ux_ok, true);
    // sceLibFont (28 APIs)
    reg.register_by_name("sceLibFont", "sceFontCalcMemorySize", &ux_ok, true);
    // sceLibFttt (28 APIs)
    reg.register_by_name("sceLibFttt", "sceFontCalcMemorySize", &ux_ok, true);
    // sceMp4 (25 APIs)
    reg.register_by_name("sceMp4", "sceMp4AacDecodeExit", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecodeInit", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecodeInitResource", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4AacDecodeTermResource", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetAacAuWithoutSampleBuf", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetAacTrackInfoData", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetAvcAuWithoutSampleBuf", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetAvcParamSet", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetAvcTrackInfoData", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetMetaData", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetMetaDataInfo", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetMovieInfo", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetNumberOfSpecificTrack", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetSampleInfo", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetSampleNum", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetSampleNumWithTimeStamp", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetTrackEditList", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4GetTrackNumOfEditList", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4PutSampleNum", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4RegistTrack", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4SearchSyncSampleNum", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufFlush", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufPut", &ux_ok, true);
    reg.register_by_name("sceMp4", "sceMp4TrackSampleBufQueryMemSize", &ux_zero, true);
    reg.register_by_name("sceMp4", "sceMp4UnregistTrack", &ux_ok, true);
    // sceNetApctl_lib (5 APIs)
    reg.register_by_name("sceNetApctl_lib", "sceNetApctlAddInternalHandler", &ux_ok, true);
    reg.register_by_name("sceNetApctl_lib", "sceNetApctlDelInternalHandler", &ux_ok, true);
    reg.register_by_name("sceNetApctl_lib", "sceNetApctlGetBSSDescEntry", &ux_ok, true);
    reg.register_by_name("sceNetApctl_lib", "sceNetApctlGetBSSDescIDList", &ux_ok, true);
    reg.register_by_name("sceNetApctl_lib", "sceNetApctlScan", &ux_ok, true);
    // sceNetIfhandle (2 APIs)
    reg.register_by_name("sceNetIfhandle", "sceNetGetDropRate", &ux_ok, true);
    reg.register_by_name("sceNetIfhandle", "sceNetSetDropRate", &ux_ok, true);
    // sceNetIfhandle_lib (2 APIs)
    reg.register_by_name("sceNetIfhandle_lib", "sceNetFreeInternal", &ux_ok, true);
    reg.register_by_name("sceNetIfhandle_lib", "sceNetMallocInternal", &ux_ok, true);
    // sceNet_lib (12 APIs)
    reg.register_by_name("sceNet_lib", "sceNetMemcmp", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetMemmove", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetRand", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetSprintf", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrcasecmp", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrchr", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrcmp", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrcpy", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrlen", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrncmp", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrncpy", &ux_ok, true);
    reg.register_by_name("sceNet_lib", "sceNetStrtoul", &ux_ok, true);
    // sceNpDrm (6 APIs)
    reg.register_by_name("sceNpDrm", "sceNpDrmClearLicenseeKey", &ux_ok, true);
    reg.register_by_name("sceNpDrm", "sceNpDrmEdataGetDataSize", &ux_ok, true);
    reg.register_by_name("sceNpDrm", "sceNpDrmEdataSetupKey", &ux_ok, true);
    reg.register_by_name("sceNpDrm", "sceNpDrmOpen", &ux_handle, true);
    reg.register_by_name("sceNpDrm", "sceNpDrmRenameCheck", &ux_ok, true);
    reg.register_by_name("sceNpDrm", "sceNpDrmSetLicenseeKey", &ux_ok, true);
    // scePspNpDrm_user (6 APIs)
    reg.register_by_name("scePspNpDrm_user", "sceNpDrmClearLicenseeKey", &ux_ok, true);
    reg.register_by_name("scePspNpDrm_user", "sceNpDrmEdataGetDataSize", &ux_ok, true);
    reg.register_by_name("scePspNpDrm_user", "sceNpDrmEdataSetupKey", &ux_ok, true);
    reg.register_by_name("scePspNpDrm_user", "sceNpDrmOpen", &ux_handle, true);
    reg.register_by_name("scePspNpDrm_user", "sceNpDrmRenameCheck", &ux_ok, true);
    reg.register_by_name("scePspNpDrm_user", "sceNpDrmSetLicenseeKey", &ux_ok, true);
    // sceUsbCam (30 APIs)
    reg.register_by_name("sceUsbCam", "sceUsbCamAutoImageReverseSW", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetAntiFlicker", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetContrast", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetMicDataLength", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetReadVideoFrameSize", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetReverseMode", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetSharpness", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetZoom", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamPollReadMicEnd", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadMic", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadVideoFrameBlocking", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamRegisterLensRotationCallback", &ux_handle, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetAntiFlicker", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetImageEffectMode", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetMicGain", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetZoom", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupMicEx", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupStill", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupStillEx", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupVideoEx", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillCancelInput", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillGetInputLength", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillInput", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillInputBlocking", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillPollInputEnd", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillWaitInputEnd", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStopMic", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamUnregisterLensRotationCallback", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamWaitReadMicEnd", &ux_ok, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamWaitReadVideoFrameEnd", &ux_ok, true);
    // sceUsbGps (13 APIs)
    reg.register_by_name("sceUsbGps", "sceUsbGpsClose", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetData", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetInitDataLocation", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetPowerSaveMode", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetState", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsGetStaticNavMode", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsOpen", &ux_handle, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsReset", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsResetInitialPosition", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSaveInitData", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSetInitDataLocation", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSetPowerSaveMode", &ux_ok, true);
    reg.register_by_name("sceUsbGps", "sceUsbGpsSetStaticNavMode", &ux_ok, true);
    // sceUsbMic (7 APIs)
    reg.register_by_name("sceUsbMic", "sceUsbMicGetInputLength", &ux_ok, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInput", &ux_ok, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInputBlocking", &ux_ok, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInputInit", &ux_ok, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicInputInitEx", &ux_ok, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicPollInputEnd", &ux_ok, true);
    reg.register_by_name("sceUsbMic", "sceUsbMicWaitInputEnd", &ux_ok, true);
    // sceVideocodec (12 APIs)
    reg.register_by_name("sceVideocodec", "sceVideocodecDecode", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecDelete", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetEDRAM", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetFrameCrop", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetSEI", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecGetVersion", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecInit", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecOpen", &ux_handle, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecReleaseEDRAM", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecScanHeader", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecSetMemory", &ux_ok, true);
    reg.register_by_name("sceVideocodec", "sceVideocodecStop", &ux_ok, true);
    // sceVshBridge (3 APIs)
    reg.register_by_name("sceVshBridge", "vshCtrlReadBufferPositive", &ux_ok, true);
    reg.register_by_name("sceVshBridge", "vshKernelExitVSH", &ux_ok, true);
    reg.register_by_name("sceVshBridge", "vshKernelLoadModuleBufferVSH", &ux_handle, true);
    // semaphore (2 APIs)
    reg.register_by_name("semaphore", "sceUtilsBufferCopyByPollingWithRange", &ux_ok, true);
    reg.register_by_name("semaphore", "sceUtilsBufferCopyWithRange", &ux_ok, true);
}

} // namespace anypsp::prx
