#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstring>

namespace anypsp::prx {
namespace {

int32_t g_msg_status = 0; // NONE

void sceUtilityGetSystemParamInt(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    const uint32_t out_addr = ctx->r[5];
    uint32_t val = 0;
    switch (id) {
    case 1: val = 0; break;  // CYCLES / Adhoc channel
    case 2: val = 0; break;  // WLAN power save
    case 3: val = 1; break;  // Date format (YYYY/MM/DD)
    case 4: val = 0; break;  // Time format (24H)
    case 5: val = 0; break;  // Timezone offset
    case 6: val = 0; break;  // Daylight savings
    case 8: val = 1; break;  // Language = English
    case 9: val = 1; break;  // Confirm button = Cross
    default: val = 0; break;
    }
    if (ctx->mem && out_addr != 0) {
        ctx->mem->write_u32(out_addr, val);
    }
    ctx->r[2] = 0;
}

void sceUtilityGetSystemParamString(CpuContext* ctx) {
    const uint32_t out_addr = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (ctx->mem && out_addr != 0 && len > 0) {
        const char nick[] = "AnyPSP";
        const uint32_t copy_len = (len < sizeof(nick)) ? len : static_cast<uint32_t>(sizeof(nick));
        ctx->mem->write_block(out_addr, nick, copy_len);
    }
    ctx->r[2] = 0;
}

void sceUtilityLoadModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityUnloadModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityLoadNetModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityUnloadNetModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityLoadAvModule(CpuContext* ctx) { ctx->r[2] = 0; }

void sceUtilityMsgDialogInitStart(CpuContext* ctx) {
    g_msg_status = 3; // FINISHED immediately in headless mode
    ctx->r[2] = 0;
}
void sceUtilityMsgDialogUpdate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityMsgDialogGetStatus(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_msg_status); }
void sceUtilityMsgDialogShutdownStart(CpuContext* ctx) {
    g_msg_status = 0;
    ctx->r[2] = 0;
}
void sceUtilityMsgDialogAbort(CpuContext* ctx) {
    g_msg_status = 0;
    ctx->r[2] = 0;
}

void sceUtilityOskInitStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityOskUpdate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityOskGetStatus(CpuContext* ctx) { ctx->r[2] = 3; } // FINISHED
void sceUtilityOskShutdownStart(CpuContext* ctx) { ctx->r[2] = 0; }

void sceUtilitySavedataInitStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilitySavedataUpdate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilitySavedataGetStatus(CpuContext* ctx) { ctx->r[2] = 3; } // FINISHED
void sceUtilitySavedataShutdownStart(CpuContext* ctx) { ctx->r[2] = 0; }

void sceUtilityNetconfInitStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityNetconfShutdownStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityNetconfUpdate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityNetconfGetStatus(CpuContext* ctx) { ctx->r[2] = 3; } // FINISHED
void sceUtilityCheckNetParam(CpuContext* ctx) { ctx->r[2] = 0x80110601u; } // not configured (offline)
void sceUtilityGetNetParam(CpuContext* ctx) { ctx->r[2] = 0x80110601u; }
void sceUtilityHtmlViewerInitStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityHtmlViewerUpdate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityHtmlViewerGetStatus(CpuContext* ctx) { ctx->r[2] = 3; } // FINISHED
void sceUtilityHtmlViewerShutdownStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityGameSharingInitStart(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityGameSharingUpdate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityGameSharingGetStatus(CpuContext* ctx) { ctx->r[2] = 3; } // FINISHED
void sceUtilityGameSharingShutdownStart(CpuContext* ctx) { ctx->r[2] = 0; }
void util_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void util_finished(CpuContext* ctx) { ctx->r[2] = 3; }

} // namespace

void register_sce_utility(nid::NidRegistry& reg) {
    reg.register_by_name("sceUtility", "sceUtilityGetSystemParamInt", &sceUtilityGetSystemParamInt, true);
    reg.register_by_name("sceUtility", "sceUtilityGetSystemParamString", &sceUtilityGetSystemParamString, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadModule", &sceUtilityLoadModule, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadModule", &sceUtilityUnloadModule, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadNetModule", &sceUtilityLoadNetModule, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadNetModule", &sceUtilityUnloadNetModule, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadAvModule", &sceUtilityLoadAvModule, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogInitStart", &sceUtilityMsgDialogInitStart, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogUpdate", &sceUtilityMsgDialogUpdate, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogGetStatus", &sceUtilityMsgDialogGetStatus, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogShutdownStart", &sceUtilityMsgDialogShutdownStart, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogAbort", &sceUtilityMsgDialogAbort, true);
    reg.register_by_name("sceUtility", "sceUtilityOskInitStart", &sceUtilityOskInitStart, true);
    reg.register_by_name("sceUtility", "sceUtilityOskUpdate", &sceUtilityOskUpdate, true);
    reg.register_by_name("sceUtility", "sceUtilityOskGetStatus", &sceUtilityOskGetStatus, true);
    reg.register_by_name("sceUtility", "sceUtilityOskShutdownStart", &sceUtilityOskShutdownStart, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataInitStart", &sceUtilitySavedataInitStart, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataUpdate", &sceUtilitySavedataUpdate, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataGetStatus", &sceUtilitySavedataGetStatus, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataShutdownStart", &sceUtilitySavedataShutdownStart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfInitStart", &sceUtilityNetconfInitStart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfShutdownStart", &sceUtilityNetconfShutdownStart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfUpdate", &sceUtilityNetconfUpdate, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfGetStatus", &sceUtilityNetconfGetStatus, true);
    reg.register_by_name("sceUtility", "sceUtilityCheckNetParam", &sceUtilityCheckNetParam, true);
    reg.register_by_name("sceUtility", "sceUtilityGetNetParam", &sceUtilityGetNetParam, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerInitStart", &sceUtilityHtmlViewerInitStart, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerUpdate", &sceUtilityHtmlViewerUpdate, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerGetStatus", &sceUtilityHtmlViewerGetStatus, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerShutdownStart", &sceUtilityHtmlViewerShutdownStart, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingInitStart", &sceUtilityGameSharingInitStart, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingUpdate", &sceUtilityGameSharingUpdate, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingGetStatus", &sceUtilityGameSharingGetStatus, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingShutdownStart", &sceUtilityGameSharingShutdownStart, true);
    // Additional headless utility dialogs & module loaders
    reg.register_by_name("sceUtility", "sceNetplayDialogInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceNetplayDialogUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceNetplayDialogGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceNetplayDialogShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectAbort", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityDNASInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityDNASUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityDNASGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityDNASShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallAbort", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityGetNetParamLatestID", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadUsbModule", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadUsbModule", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadAvModule", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityPsnInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityPsnUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityPsnGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityPsnShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderContStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotContStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotShutdownStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilitySetSystemParamInt", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilitySetSystemParamString", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutInitStart", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutUpdate", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutGetStatus", &util_finished, true);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutShutdownStart", &util_ok, true);
}

} // namespace anypsp::prx
