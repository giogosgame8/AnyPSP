#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <unordered_map>

namespace anypsp::prx {
namespace {

// System parameter overrides; the getters fall back to the built-in defaults
// below when a parameter has not been changed through SetSystemParam*.
std::unordered_map<uint32_t, uint32_t> g_sys_param_int;
std::unordered_map<uint32_t, std::string> g_sys_param_str;

void sceUtilityGetSystemParamInt(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    const uint32_t out_addr = ctx->r[5];
    uint32_t val = 0;
    auto it = g_sys_param_int.find(id);
    if (it != g_sys_param_int.end()) {
        val = it->second;
    } else {
        switch (id) {
        case 1: val = 0; break;  // Adhoc channel
        case 2: val = 0; break;  // WLAN power save
        case 3: val = 1; break;  // Date format (YYYY/MM/DD)
        case 4: val = 0; break;  // Time format (24H)
        case 5: val = 0; break;  // Timezone offset
        case 6: val = 0; break;  // Daylight savings
        case 8: val = 1; break;  // Language = English
        case 9: val = 1; break;  // Confirm button = Cross
        default: val = 0; break;
        }
    }
    if (ctx->mem && out_addr != 0) {
        try {
            ctx->mem->write_u32(out_addr, val);
        } catch (const MemoryAccessError&) {
        }
    }
    ctx->r[2] = 0;
}

void sceUtilityGetSystemParamString(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    const uint32_t out_addr = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (ctx->mem && out_addr != 0 && len > 0) {
        std::string nick = "AnyPSP";
        auto it = g_sys_param_str.find(id);
        if (it != g_sys_param_str.end()) {
            nick = it->second;
        }
        const uint32_t copy_len =
            (len < nick.size() + 1) ? len : static_cast<uint32_t>(nick.size() + 1);
        try {
            ctx->mem->write_block(out_addr, nick.c_str(), copy_len);
        } catch (const MemoryAccessError&) {
        }
    }
    ctx->r[2] = 0;
}

void sceUtilitySetSystemParamInt(CpuContext* ctx) {
    g_sys_param_int[ctx->r[4]] = ctx->r[5];
    ctx->r[2] = 0;
}

void sceUtilitySetSystemParamString(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    std::string value;
    auto it = g_sys_param_str.find(id);
    if (it != g_sys_param_str.end()) {
        value = it->second;
    }
    if (ctx->mem && ctx->r[5] != 0) {
        try {
            value = ctx->mem->read_cstr(ctx->r[5], 255);
        } catch (const MemoryAccessError&) {
        }
    }
    g_sys_param_str[id] = value;
    ctx->r[2] = 0;
}

// Module load bookkeeping: tracks which optional system modules are loaded so
// repeated loads/unloads are observable by guests (idempotent loads).
std::set<uint32_t> g_loaded_modules;
std::set<uint32_t> g_loaded_net_modules;
std::set<uint32_t> g_loaded_av_modules;
std::set<uint32_t> g_loaded_usb_modules;

void module_load(std::set<uint32_t>& set, CpuContext* ctx) {
    set.insert(ctx->r[4]);
    ctx->r[2] = 0;
}
void module_unload(std::set<uint32_t>& set, CpuContext* ctx) {
    set.erase(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceUtilityLoadModule(CpuContext* ctx) { module_load(g_loaded_modules, ctx); }
void sceUtilityUnloadModule(CpuContext* ctx) { module_unload(g_loaded_modules, ctx); }
void sceUtilityLoadNetModule(CpuContext* ctx) { module_load(g_loaded_net_modules, ctx); }
void sceUtilityUnloadNetModule(CpuContext* ctx) { module_unload(g_loaded_net_modules, ctx); }
void sceUtilityLoadAvModule(CpuContext* ctx) { module_load(g_loaded_av_modules, ctx); }
void sceUtilityUnloadAvModule(CpuContext* ctx) { module_unload(g_loaded_av_modules, ctx); }
void sceUtilityLoadUsbModule(CpuContext* ctx) { module_load(g_loaded_usb_modules, ctx); }
void sceUtilityUnloadUsbModule(CpuContext* ctx) { module_unload(g_loaded_usb_modules, ctx); }

// ---------------------------------------------------------------------------
// Headless utility dialogs.
// Per-dialog status follows the public SceUtilityDialogStatus values:
// 0 = NONE, 1 = INIT, 2 = RUNNING, 3 = FINISHED, 4 = SHUTDOWN. InitStart arms
// the dialog as RUNNING; each Update advances the headless dialog one step to
// FINISHED; ShutdownStart returns it to NONE. All guest-visible status structs
// are left untouched (no synthetic UI result data is invented).
// ---------------------------------------------------------------------------
std::unordered_map<std::string, uint32_t> g_dialog_status;

uint32_t& dialog_state(const char* key) { return g_dialog_status[key]; }

void dialog_init(CpuContext* ctx, const char* key) {
    dialog_state(key) = 2; // RUNNING
    ctx->r[2] = 0;
}
void dialog_update(CpuContext* ctx, const char* key) {
    uint32_t& s = dialog_state(key);
    if (s == 2) {
        s = 3; // FINISHED
    }
    ctx->r[2] = 0;
}
void dialog_get_status(CpuContext* ctx, const char* key) {
    ctx->r[2] = dialog_state(key);
}
void dialog_shutdown(CpuContext* ctx, const char* key) {
    uint32_t& s = dialog_state(key);
    if (s != 0) {
        s = 0; // NONE
    }
    ctx->r[2] = 0;
}
void dialog_abort(CpuContext* ctx, const char* key) {
    dialog_state(key) = 0;
    ctx->r[2] = 0;
}

void msg_initstart(CpuContext* ctx) { dialog_init(ctx, "msg"); }
void msg_update(CpuContext* ctx) { dialog_update(ctx, "msg"); }
void msg_getstatus(CpuContext* ctx) { dialog_get_status(ctx, "msg"); }
void msg_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, "msg"); }
void msg_abort(CpuContext* ctx) { dialog_abort(ctx, "msg"); }
void osk_initstart(CpuContext* ctx) { dialog_init(ctx, "osk"); }
void osk_update(CpuContext* ctx) { dialog_update(ctx, "osk"); }
void osk_getstatus(CpuContext* ctx) { dialog_get_status(ctx, "osk"); }
void osk_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, "osk"); }
void savedata_initstart(CpuContext* ctx) { dialog_init(ctx, "savedata"); }
void savedata_update(CpuContext* ctx) { dialog_update(ctx, "savedata"); }
void savedata_getstatus(CpuContext* ctx) { dialog_get_status(ctx, "savedata"); }
void savedata_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, "savedata"); }
void netconf_initstart(CpuContext* ctx) { dialog_init(ctx, "netconf"); }
void netconf_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, "netconf"); }
void netconf_update(CpuContext* ctx) { dialog_update(ctx, "netconf"); }
void netconf_getstatus(CpuContext* ctx) { dialog_get_status(ctx, "netconf"); }
void html_initstart(CpuContext* ctx) { dialog_init(ctx, "html"); }
void html_update(CpuContext* ctx) { dialog_update(ctx, "html"); }
void html_getstatus(CpuContext* ctx) { dialog_get_status(ctx, "html"); }
void html_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, "html"); }
void gamesharing_initstart(CpuContext* ctx) { dialog_init(ctx, "gamesharing"); }
void gamesharing_update(CpuContext* ctx) { dialog_update(ctx, "gamesharing"); }
void gamesharing_getstatus(CpuContext* ctx) { dialog_get_status(ctx, "gamesharing"); }
void gamesharing_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, "gamesharing"); }

// Offline network configuration checks: there is no configured network
// profile in this runtime, so CheckNetParam/GetNetParam report the documented
// "not configured" error for every non-zero profile id.
void sceUtilityCheckNetParam(CpuContext* ctx) {
    ctx->r[2] = (ctx->r[4] == 0) ? 0u : 0x80110601u;
}
void sceUtilityGetNetParam(CpuContext* ctx) {
    ctx->r[2] = (ctx->r[4] == 0) ? 0u : 0x80110601u;
}

// Shared stubs for the remaining niche utility dialogs (Netplay, Auth,
// AutoConnect, DNAS, GamedataInstall, Install, NpSignin, PS3Scan, Psn,
// RssReader/RssSubscriber, SavedataErr, Screenshot, StoreCheckout) and
// GetNetParamLatestID. Verdict: these are documented safe stubs, not real
// implementations - they return OK (Init/Update/Shutdown) or FINISHED
// (GetStatus) without maintaining per-dialog state.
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
    reg.register_by_name("sceUtility", "sceUtilityUnloadAvModule", &sceUtilityUnloadAvModule, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadUsbModule", &sceUtilityLoadUsbModule, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadUsbModule", &sceUtilityUnloadUsbModule, true);
    reg.register_by_name("sceUtility", "sceUtilitySetSystemParamInt", &sceUtilitySetSystemParamInt, true);
    reg.register_by_name("sceUtility", "sceUtilitySetSystemParamString", &sceUtilitySetSystemParamString, true);
    reg.register_by_name("sceUtility", "sceUtilityCheckNetParam", &sceUtilityCheckNetParam, true);
    reg.register_by_name("sceUtility", "sceUtilityGetNetParam", &sceUtilityGetNetParam, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogInitStart", &msg_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogUpdate", &msg_update, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogGetStatus", &msg_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogShutdownStart", &msg_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogAbort", &msg_abort, true);
    reg.register_by_name("sceUtility", "sceUtilityOskInitStart", &osk_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityOskUpdate", &osk_update, true);
    reg.register_by_name("sceUtility", "sceUtilityOskGetStatus", &osk_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityOskShutdownStart", &osk_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataInitStart", &savedata_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataUpdate", &savedata_update, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataGetStatus", &savedata_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataShutdownStart", &savedata_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfInitStart", &netconf_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfShutdownStart", &netconf_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfUpdate", &netconf_update, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfGetStatus", &netconf_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerInitStart", &html_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerUpdate", &html_update, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerGetStatus", &html_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerShutdownStart", &html_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingInitStart", &gamesharing_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingUpdate", &gamesharing_update, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingGetStatus", &gamesharing_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingShutdownStart", &gamesharing_shutdownstart, true);
    // Additional headless utility dialogs (documented safe stubs; see util_ok).
    reg.register_by_name("sceUtility", "sceNetplayDialogInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceNetplayDialogUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceNetplayDialogGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceNetplayDialogShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectAbort", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallAbort", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityGetNetParamLatestID", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityInstallInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityInstallUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityInstallGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityInstallShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderContStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotContStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutShutdownStart", &util_ok, false);
}

} // namespace anypsp::prx
