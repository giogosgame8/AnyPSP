// sceUsbCam and sceUsbAcc: the camera and other accessories for the USB port. None is ever attached here, so what is left
// of them are the answers of a PSP without a camera, as documented by uOFW (usbcam.c, usbacc.c).
#include "libs/nid/nid_registry.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceUsb/sce_usb.hpp"
#include "runtime/cpu_context.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrNotAttached = 0x80243902u, kErrInvalidAddress = 0x80243904u, kErrNoSuchCallback = 0x80243905u;
constexpr uint32_t kErrInvalidParameter = 0x80243907u, kErrNotStarted = 0x80243908u, kErrUnknownCommand = 0x8024390Du;
constexpr uint32_t kErrNoCallback = 0x8024390Fu, kErrCallbackExists = 0x80243910u;
constexpr uint32_t kErrUnknownEventFlag = 0x8002019Au; // SCE_ERROR_KERNEL_UNKNOWN_EVFID
constexpr uint32_t kErrAlreadyDone = 0x80243001u, kErrDriverNotFound = 0x80243005u, kErrBusDriverNotStarted = 0x80243007u;

constexpr const char* kVideoDriver = "USBCamDriver";
constexpr const char* kMicrophoneDriver = "USBCamMicDriver";

bool g_auto_reverse = false;
uint32_t g_lens_callback = 0, g_lens_session = 0;

uint32_t without_camera(const char* driver) {
    return usb_driver_session(driver) != 0u ? kErrNotAttached : kErrNotStarted;
}
void needs_camera(CpuContext* ctx) { ctx->r[2] = without_camera(kVideoDriver); }
void needs_microphone(CpuContext* ctx) { ctx->r[2] = without_camera(kMicrophoneDriver); }

/// Checks a pointer like the PSP: only whether it is one that programs may use. Null passes here.
bool allowed_address(uint32_t address, uint32_t size) { return ((address | (address + size)) & 0x80000000u) == 0u; }

void get_setting(CpuContext* ctx) {
    ctx->r[2] = allowed_address(ctx->r[4], 4u) ? without_camera(kVideoDriver) : kErrInvalidAddress;
}

/// The size of the argument of each command, 0 when there is no such command.
uint32_t command_size(uint32_t command) {
    if (command == 0x8001u) return 144u;
    if (command == 0x40000001u || command == 0x40000002u || command == 0xC0000001u || command == 0xC0000002u) return 8u;
    if (command == 0xC0000003u) return 4u;
    if (command == 9u) return 4u; // the resolution can be set, but not read
    const uint32_t number = command & 0x7FFFFFFFu; // the top bit reads a setting instead of writing it
    if (number == 0xAu) return 12u;
    if (number == 0xBu || number == 0xCu || number == 0x11u) return 8u;
    return (number >= 1u && number <= 7u) || (number >= 0xDu && number <= 0x14u) ? 4u : 0u;
}
void sceUsbCamIoctl(CpuContext* ctx) {
    const uint32_t size = command_size(ctx->r[4]);
    if (ctx->r[5] == 0u) ctx->r[2] = kErrInvalidParameter;
    else if (size == 0u) ctx->r[2] = kErrUnknownCommand;
    else if (!allowed_address(ctx->r[5], size)) ctx->r[2] = kErrInvalidAddress;
    else ctx->r[2] = without_camera(kVideoDriver);
}

void sceUsbCamAutoImageReverseSW(CpuContext* ctx) {
    g_auto_reverse = ctx->r[4] != 0u;
    ctx->r[2] = 0u;
}
void sceUsbCamGetAutoImageReverseState(CpuContext* ctx) { ctx->r[2] = g_auto_reverse ? 1u : 0u; }

/// The event flag that is asked first only exists while the driver runs.
void sceUsbCamGetLensDirection(CpuContext* ctx) {
    ctx->r[2] = usb_driver_session(kVideoDriver) != 0u ? kErrNotAttached : kErrUnknownEventFlag;
}

/// The callback for a turned lens. Starting the driver forgets it.
uint32_t& lens_callback() {
    if (const uint32_t session = usb_driver_session(kVideoDriver); session != 0u && session != g_lens_session) {
        g_lens_session = session;
        g_lens_callback = 0u;
    }
    return g_lens_callback;
}
void sceUsbCamRegisterLensRotationCallback(CpuContext* ctx) {
    uint32_t& callback = lens_callback();
    if (!kernel_callback_exists(ctx->r[4])) {
        ctx->r[2] = kErrNoSuchCallback;
        return;
    }
    // A second one is refused, and the PSP then forgets the first one too.
    ctx->r[2] = callback != 0u ? kErrCallbackExists : 0u;
    callback = callback != 0u ? 0u : ctx->r[4];
}
void sceUsbCamUnregisterLensRotationCallback(CpuContext* ctx) {
    uint32_t& callback = lens_callback();
    ctx->r[2] = callback != 0u ? callback : kErrNoCallback;
    callback = 0u;
}

/// The name is not known. It tells the kind of camera from the size of its pictures.
void camera_kind(CpuContext* ctx) { ctx->r[2] = kErrNotAttached; }

uint32_t accessory_state() { return kErrBusDriverNotStarted; } // what a PSP says as long as nothing is attached
void sceUsbAccGetAuthStat(CpuContext* ctx) { ctx->r[2] = accessory_state(); }
void sceUsbAccGetInfo(CpuContext* ctx) { ctx->r[2] = accessory_state(); }

uint32_t g_accessory_types = 0;
void sceUsbAccRegisterType(CpuContext* ctx) {
    const uint32_t type = ctx->r[4] & 0xFFFFu;
    ctx->r[2] = (g_accessory_types & type) != 0u ? kErrAlreadyDone : 0u;
    g_accessory_types |= ctx->r[2] == 0u ? type : 0u;
}
void sceUsbAccUnregisterType(CpuContext* ctx) {
    const uint32_t type = ctx->r[4] & 0xFFFFu;
    ctx->r[2] = (g_accessory_types & type) != 0u ? 0u : kErrDriverNotFound;
    g_accessory_types &= ~type;
}

} // namespace

void register_sce_usb_cam(nid::NidRegistry& reg) {
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupVideo", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupVideoEx", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStartVideo", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStopVideo", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupStill", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupStillEx", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillInput", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillInputBlocking", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillPollInputEnd", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillWaitInputEnd", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillCancelInput", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStillGetInputLength", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadVideoFrame", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadVideoFrameBlocking", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamPollReadVideoFrameEnd", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamWaitReadVideoFrameEnd", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetReadVideoFrameSize", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetSaturation", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetBrightness", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetContrast", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetSharpness", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetImageEffectMode", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetEvLevel", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetAntiFlicker", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetReverseMode", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetZoom", &needs_camera, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetSaturation", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetBrightness", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetContrast", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetSharpness", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetImageEffectMode", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetEvLevel", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetAntiFlicker", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetReverseMode", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetZoom", &get_setting, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupMic", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetupMicEx", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStartMic", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamStopMic", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadMic", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamReadMicBlocking", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamPollReadMicEnd", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamWaitReadMicEnd", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetMicDataLength", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamSetMicGain", &needs_microphone, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamAutoImageReverseSW", &sceUsbCamAutoImageReverseSW, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetAutoImageReverseState", &sceUsbCamGetAutoImageReverseState, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamGetLensDirection", &sceUsbCamGetLensDirection, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamRegisterLensRotationCallback", &sceUsbCamRegisterLensRotationCallback, true);
    reg.register_by_name("sceUsbCam", "sceUsbCamUnregisterLensRotationCallback", &sceUsbCamUnregisterLensRotationCallback, true);
    reg.register_handler("sceUsbCam", 0x1E958148u, "sceUsbCamIoctl", &sceUsbCamIoctl, true);
    reg.register_handler("sceUsbCam", 0xD865997Bu, "sceUsbCamSetResolution", &needs_camera, true);
    reg.register_handler("sceUsbCam", 0x00631D06u, "sceUsbCam_00631D06", &camera_kind, true);
    reg.register_handler("sceUsbCam_driver", 0x1E958148u, "sceUsbCamIoctl", &sceUsbCamIoctl, true);
    reg.register_handler("sceUsbCam_driver", 0xD865997Bu, "sceUsbCamSetResolution", &needs_camera, true);
    reg.register_handler("sceUsbCam_driver", 0x00631D06u, "sceUsbCam_driver_00631D06", &camera_kind, true);
    reg.register_by_name("sceUsbAcc", "sceUsbAccGetAuthStat", &sceUsbAccGetAuthStat, true);
    reg.register_by_name("sceUsbAcc", "sceUsbAccGetInfo", &sceUsbAccGetInfo, true);
    reg.register_handler("sceUsbAcc_internal", 0x0CD7D4AAu, "sceUsbAccGetInfo", &sceUsbAccGetInfo, true);
    reg.register_handler("sceUsbAcc_internal", 0x18B04C82u, "sceUsbAccUnregisterType", &sceUsbAccUnregisterType, true);
    reg.register_handler("sceUsbAcc_internal", 0x2E251404u, "sceUsbAccRegisterType", &sceUsbAccRegisterType, true);
    reg.register_handler("sceUsbAcc_internal", 0x79A1C743u, "sceUsbAccGetAuthStat", &sceUsbAccGetAuthStat, true);
}

} // namespace anypsp::prx
