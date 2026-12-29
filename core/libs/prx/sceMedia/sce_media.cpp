#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceMedia/impose_settings.hpp"
#include "libs/prx/sceAudio/sce_audio.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

inline bool is_valid_guest_ptr(uint32_t addr, uint32_t size = 4u) {
    return addr >= USER_RAM_BASE && size <= USER_RAM_SIZE &&
           (addr - USER_RAM_BASE) <= (USER_RAM_SIZE - size);
}

uint32_t g_backlight_off_time = 0;
uint32_t g_umd_popup = 1;
uint32_t g_impose_changes = 0;
uint32_t g_impose_status = 0;
uint32_t g_special_button_mode = 0;

void sceImposeGetSpecialButtonMode(CpuContext* ctx) {
    ctx->r[2] = g_special_button_mode;
}
void sceImposeSetSpecialButtonMode(CpuContext* ctx) {
    g_special_button_mode = ctx->r[4];
    ctx->r[2] = 0;
}
void sceImposeGetStatus(CpuContext* ctx) {
    ctx->r[2] = g_impose_status;
}
void sceImposeSetStatus(CpuContext* ctx) {
    g_impose_status = ctx->r[4];
    ctx->r[2] = 0;
}

uint32_t g_impose_volume = 30;
bool g_impose_mute = false;
std::unordered_map<uint32_t, uint32_t> g_impose_params;
void sceImposeGetBacklightOffTime(CpuContext* ctx) { ctx->r[2] = g_backlight_off_time; }
void sceImposeSetBacklightOffTime(CpuContext* ctx) {
    g_backlight_off_time = ctx->r[4]; g_impose_changes |= 0x200; ctx->r[2] = 0;
}
void sceImposeGetUMDPopup(CpuContext* ctx) { ctx->r[2] = g_umd_popup; }
void sceImposeSetUMDPopup(CpuContext* ctx) { g_umd_popup = ctx->r[4]; ctx->r[2] = 0; }
void sceImposeHomeButton(CpuContext* ctx) { ctx->r[2] = 0; }

int32_t g_impose_lang = 1; // English
int32_t g_impose_btn = 1;  // Cross confirm
int32_t g_impose_home = 1;
void sceImposeGetHomePopup(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_impose_home); }
void sceImposeSetHomePopup(CpuContext* ctx) { g_impose_home = static_cast<int32_t>(ctx->r[4]); ctx->r[2] = 0; }
void sceImposeGetLanguageMode(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(g_impose_lang));
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(g_impose_btn));
    }
    ctx->r[2] = 0;
}
void sceImposeSetLanguageMode(CpuContext* ctx) {
    g_impose_lang = static_cast<int32_t>(ctx->r[4]);
    g_impose_btn = static_cast<int32_t>(ctx->r[5]);
    g_impose_changes |= 0x80;
    ctx->r[2] = 0;
}
void sceImposeGetBatteryIconStatus(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4])
            ctx->mem->write_u32(ctx->r[4], battery_charging());
        if (ctx->r[5])
            ctx->mem->write_u32(ctx->r[5], std::min(3u, battery_percent() / 25));
    }
    ctx->r[2] = 0;
}
constexpr uint32_t kImposeInvalidMode = 0x80000107u;
constexpr uint32_t kImposeInvalidValue = 0x800001FEu;

bool impose_known_param(uint32_t param) {
    switch (param) {
    case 1: case 2: case 4: case 8: case 0x10: case 0x20: case 0x40:
    case 0x80: case 0x100: case 0x200: case 0x400:
    case 0x20000000: case 0x40000000: case 0x80000001u: case 0x80000002u:
    case 0x80000003u: case 0x80000004u: case 0x80000005u: case 0x80000006u:
    case 0x80000007u: case 0x80000008u: case 0x80000009u: case 0x8000000Au:
    case 0x8000000Bu: return true;
    default: return false;
    }
}

void sceImposeGetParam(CpuContext* ctx) {
    const uint32_t param = ctx->r[4];
    if (!impose_known_param(param)) { ctx->r[2] = kImposeInvalidMode; return; }
    switch (param) {
    case 1: ctx->r[2] = g_impose_volume; break;
    case 2: ctx->r[2] = static_cast<uint32_t>((get_display_brightness() + 12) / 25); break;
    case 8: ctx->r[2] = g_impose_mute ? 1u : 0u; break;
    case 0x80: ctx->r[2] = static_cast<uint32_t>(g_impose_lang); break;
    case 0x200: ctx->r[2] = g_backlight_off_time; break;
    default: {
        const auto it = g_impose_params.find(param);
        ctx->r[2] = it == g_impose_params.end() ? 0u : it->second;
        break;
    }
    }
}

void sceImposeSetParam(CpuContext* ctx) {
    const uint32_t param = ctx->r[4], value = ctx->r[5];
    if (!impose_known_param(param)) { ctx->r[2] = kImposeInvalidMode; return; }
    if ((param == 1 && value > 30) || (param == 2 && value > 4) ||
        ((param == 8 || param == 0x10 || param == 0x100 || param == 0x80000004u || param == 0x80000006u) && value > 1) ||
        (param == 0x80 && value >= 12)) {
        ctx->r[2] = kImposeInvalidValue; return;
    }
    switch (param) {
    case 1: g_impose_volume = value; set_audio_master_volume(value, g_impose_mute); break;
    case 2: set_display_brightness(static_cast<int32_t>(value * 25)); break;
    case 8: g_impose_mute = value != 0; set_audio_master_volume(g_impose_volume, g_impose_mute); break;
    case 0x80: g_impose_lang = static_cast<int32_t>(value); break;
    case 0x200: g_backlight_off_time = value; break;
    default: g_impose_params[param] = value; break;
    }
    // From 0x80000001 on they are numbers, not bits: 0x80000004 has nothing to do with 4, the equalizer.
    constexpr uint32_t kNumbered = 0x80000000u;
    if ((param & kNumbered) == 0) {
        g_impose_changes |= param;
        if (param == 8 || param == 0x10) g_impose_changes |= 1;
    }
    ctx->r[2] = 0;
}

void sceImposeChanges(CpuContext* ctx) {
    ctx->r[2] = g_impose_changes;
    g_impose_changes = 0;
}

} // namespace

void register_sce_impose_state(nid::NidRegistry& reg) {
    for (uint32_t nid : {0x531C9778u, 0xDC3BECFFu, 0x4B02F047u})
        reg.register_handler("sceImpose_driver", nid, "sceImposeGetParam", &sceImposeGetParam, true);
    for (uint32_t nid : {0x810FB7FBu, 0x3C318569u, 0xD1E9019Fu})
        reg.register_handler("sceImpose_driver", nid, "sceImposeSetParam", &sceImposeSetParam, true);
    for (uint32_t nid : {0xB415FC59u, 0x0F067E16u, 0x0BBCA0BFu})
        reg.register_handler("sceImpose_driver", nid, "sceImposeChanges", &sceImposeChanges, true);
    reg.register_by_name("sceImpose", "sceImposeChanges", &sceImposeChanges, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceImpose", 0x7084E72Cu, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose", 0x9DBCE0C4u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x257ECCE2u, "sceImposeChanges", &sceImposeChanges,
                         true);
    reg.register_handler("sceImpose_driver", 0x44F17A7Au, "sceImposeChanges", &sceImposeChanges,
                         true);
    reg.register_handler("sceImpose_driver", 0x55864BD7u, "sceImposeChanges", &sceImposeChanges,
                         true);
    reg.register_handler("sceImpose_driver", 0xB658F454u, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xBB27480Du, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xC54F98F6u, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xE1A76241u, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x2FA77627u, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0x4D849B71u, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0x5557F4E2u, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0xEBC850ACu, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0x67544934u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xD99F01C4u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xE8004C90u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xE9A42056u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0x7C972622u, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0x842309DDu, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xC2D844B3u, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xD33D92AFu, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0x4C4DF719u, "sceImposeGetParam", &sceImposeGetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xC94AC8E2u, "sceImposeGetParam", &sceImposeGetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xFF62F893u, "sceImposeGetParam", &sceImposeGetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0x0D5F811Du, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x6C41D4D6u, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x7084E72Cu, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x90AB6874u, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0xD84F2983u, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x1B6E3400u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x1E4FCC78u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x6886A3B9u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xB3EAE8F0u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xDC6B1382u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x454CB346u, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xCFA708BDu, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xEF4D1BC5u, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xF13EE477u, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0x37F3F1D2u, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x8C6BEAF3u, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x9954A241u, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xB7315A5Du, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x5D93BBE4u, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0x5EF5BAF2u, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xA33B9CB9u, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xC08C41EFu, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0x475FE7CAu, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xB376EF7Fu, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xBF34567Bu, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xEC3F0727u, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0x72524BDBu, "sceImposeSetParam", &sceImposeSetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xBC407F63u, "sceImposeSetParam", &sceImposeSetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xC5EA0BACu, "sceImposeSetParam", &sceImposeSetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0x013C56B8u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x08362264u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x6A35E462u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x9DBCE0C4u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0xBCF1D254u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x01EF0650u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x2462EFE4u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x9C8C6C81u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xBB12F974u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xE1D3FCFAu, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x08492741u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0x6513E3B5u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0x9FF64142u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xD8CCF6D2u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceImpose_driver", "sceImposeChanges", &sceImposeChanges,
                          {0x47A995DDu, 0xCD1291FDu, 0xD4FDA428u});
    reg.register_variants("sceImpose_driver", "sceImposeGetBacklightOffTime",
                          &sceImposeGetBacklightOffTime,
                          {0x2413311Cu, 0x47DA1E30u, 0x91D4021Fu, 0xF221D60Au});
    reg.register_variants("sceImpose_driver", "sceImposeGetBatteryIconStatus",
                          &sceImposeGetBatteryIconStatus,
                          {0x869EB4A8u, 0x9ACEC936u, 0xA516434Bu, 0xFC9B1843u});
    reg.register_variants("sceImpose_driver", "sceImposeGetHomePopup", &sceImposeGetHomePopup,
                          {0x3C395C0Bu, 0x600992E6u, 0x8D100C90u, 0xEC2E241Au});
    reg.register_variants("sceImpose_driver", "sceImposeGetLanguageMode", &sceImposeGetLanguageMode,
                          {0x36707BD5u, 0x70B12C2Du, 0x76AD06A6u, 0x7D660C9Au});
    reg.register_variants("sceImpose_driver", "sceImposeGetParam", &sceImposeGetParam,
                          {0x21D3EA22u, 0x6F502C0Au, 0x86ADB666u});
    reg.register_variants("sceImpose_driver", "sceImposeGetSpecialButtonMode",
                          &sceImposeGetSpecialButtonMode,
                          {0x7EAACCF7u, 0xAE5DA3B8u, 0xD4117742u, 0xE0F9D379u});
    reg.register_variants("sceImpose_driver", "sceImposeGetStatus", &sceImposeGetStatus,
                          {0x04BC5517u, 0x2EC0246Du, 0x5B7331D7u, 0xE5CC539Fu});
    reg.register_variants("sceImpose_driver", "sceImposeGetUMDPopup", &sceImposeGetUMDPopup,
                          {0x02F748C1u, 0x107F906Cu, 0x486967FCu, 0xAB72B49Au});
    reg.register_variants("sceImpose_driver", "sceImposeSetBacklightOffTime",
                          &sceImposeSetBacklightOffTime,
                          {0x0C010C7Cu, 0x12718063u, 0x1C90DB25u, 0x65ADCB7Cu});
    reg.register_variants("sceImpose_driver", "sceImposeSetHomePopup", &sceImposeSetHomePopup,
                          {0x37911EABu, 0x54141452u, 0x5B9B23DDu, 0xDEA0D7C6u});
    reg.register_variants("sceImpose_driver", "sceImposeSetLanguageMode", &sceImposeSetLanguageMode,
                          {0x098A66AEu, 0x0E690543u, 0xCC7E6B67u, 0xF474243Bu});
    reg.register_variants("sceImpose_driver", "sceImposeSetParam", &sceImposeSetParam,
                          {0x035968CEu, 0x3EB90AF4u, 0x9EB8A57Bu});
    reg.register_variants("sceImpose_driver", "sceImposeSetSpecialButtonMode",
                          &sceImposeSetSpecialButtonMode,
                          {0xD17C33FBu, 0xD1F5724Au, 0xDDAD54E1u, 0xFDBE164Fu});
    reg.register_variants("sceImpose_driver", "sceImposeSetStatus", &sceImposeSetStatus,
                          {0x4EFE93B1u, 0x8434B075u, 0xC10C3D39u, 0xC860DB52u});
    reg.register_variants("sceImpose_driver", "sceImposeSetUMDPopup", &sceImposeSetUMDPopup,
                          {0x994E13E1u, 0xDA0B4BB1u, 0xE23A1EE6u, 0xFA2D0AFFu});
    reg.register_variants("sceVshBridge", "vshImposeChanges", &sceImposeChanges, {0x5894C339u});
    reg.register_variants("sceVshBridge", "vshImposeGetParam", &sceImposeGetParam, {0x639C3CB3u});
    reg.register_variants("sceVshBridge", "vshImposeGetSpecialButtonMode",
                          &sceImposeGetSpecialButtonMode,
                          {0x29DC2504u, 0x316CE7AEu, 0x31B2D587u, 0x513CF858u, 0x532C8F6Cu,
                           0x6234B2F2u, 0x68997AF5u, 0x6B66201Au, 0xAF4CEDD7u, 0xE1BC62A4u});
    reg.register_variants("sceVshBridge", "vshImposeGetStatus", &sceImposeGetStatus, {0xCA719C34u});
    reg.register_variants("sceVshBridge", "vshImposeSetParam", &sceImposeSetParam, {0x4A596D2Du});
    reg.register_variants("sceVshBridge", "vshImposeSetSpecialButtonMode",
                          &sceImposeSetSpecialButtonMode,
                          {0x2C402AE9u, 0x72D4B3A8u, 0x75A94195u, 0x842D4983u, 0x96B6AA9Fu,
                           0x9DE0434Cu, 0xB374EF4Cu, 0xC27161C0u, 0xC3BDD761u, 0xFAD7E474u});
    reg.register_variants("sceVshBridge", "vshImposeSetStatus", &sceImposeSetStatus, {0x4E4E4DA3u});
}

void register_sce_media(nid::NidRegistry& reg) {
    // Suspend / Impose
    reg.register_by_name("sceImpose", "sceImposeGetHomePopup", &sceImposeGetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetHomePopup", &sceImposeSetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeGetLanguageMode", &sceImposeGetLanguageMode, true);
    reg.register_by_name("sceImpose", "sceImposeSetLanguageMode", &sceImposeSetLanguageMode, true);
    reg.register_by_name("sceImpose", "sceImposeGetBatteryIconStatus", &sceImposeGetBatteryIconStatus, true);
    reg.register_by_name("sceImpose", "sceImposeGetParam", &sceImposeGetParam, true);
    reg.register_by_name("sceImpose", "sceImposeSetParam", &sceImposeSetParam, true);
    reg.register_by_name("sceImpose", "sceImposeGetBacklightOffTime", &sceImposeGetBacklightOffTime, true);
    reg.register_by_name("sceImpose", "sceImposeSetBacklightOffTime", &sceImposeSetBacklightOffTime, true);
    reg.register_by_name("sceImpose", "sceImposeGetUMDPopup", &sceImposeGetUMDPopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetUMDPopup", &sceImposeSetUMDPopup, true);
    reg.register_by_name("sceImpose", "sceImposeHomeButton", &sceImposeHomeButton, true);

    // Higher-level networking (clean offline HLE; sceHttp/sceSsl live in sce_http.cpp)
}

bool home_question_wanted() { return g_impose_home != 0; }
bool impose_cross_confirms() { return g_impose_btn != 0; }

} // namespace anypsp::prx
