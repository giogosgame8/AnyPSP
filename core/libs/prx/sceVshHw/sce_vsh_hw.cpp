#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

// ===========================================================================
// Stateful VSH hardware / kernel driver layer.
//
// The trace-driven catalog aliases hardware NIDs onto the SHA-1-keyed handlers
// registered by the earlier kernel driver waves. Most of those were safe
// `*_ok` stubs. This module replaces the trace-relevant subset with a small,
// clean-room state model so VSH battery / power / switch queries and the
// SysMemForKernel UID + heap allocations used during boot return coherent
// values instead of zero.
//
// Defaults are synthetic (fixture values), not dumps from hardware.
// ===========================================================================

struct SysconHwState {
    bool ac_supplied = true;
    bool hold_switch = false;
    bool wlan_switch = false;
    bool wlan_power = false;
    uint32_t wlan_power_ctrl = 0;
    bool bt_power = false;
    uint32_t bt_power_ctrl = 0;
    bool hr_power = false;
    uint32_t hr_power_ctrl = 0;
    bool hp_connect = false;
    uint32_t ms_power_ctrl = 1;
    uint32_t lepton_power_ctrl = 0;
    bool charge_enabled = true;
    bool suspended = false;
    uint32_t polling_mode = 0;
    uint32_t usb_power_type = 0;
    uint32_t usb_status = 0;
    uint32_t wakeup_req = 0;
    uint32_t affirmative_retry = 0;
    uint32_t baryon_version = 0x00050003u; // synthetic syscon firmware version
    uint32_t voltage_ctrl = 0;
    uint32_t tachyon_voltage = 0;
    uint32_t tachyon_avc_power = 0;
    uint32_t battery_percent = 90;         // matches the trace snapshot bat=90%
    uint32_t battery_full_cap = 1800;      // mAh
    uint32_t battery_cycle = 12;
    uint32_t battery_temp = 28;            // degrees C
    uint32_t battery_limit_time = 180;     // minutes
    uint32_t battery_volt = 4020;          // mV
    bool bt_switch = false;
    bool power_switch = false;
    uint32_t hdd_power_ctrl = 0;
    uint32_t dve_power_ctrl = 0;
    uint32_t lcd_power_ctrl = 1;
    uint32_t tachyon_vme_power_ctrl = 0;
    uint32_t tachyon_aw_power_ctrl = 0;
    uint32_t usb_power_ctrl = 0;
    uint32_t wlan_led_ctrl = 0;
    uint32_t power_ctrl = 0;
    uint32_t video_cable = 0;
    uint32_t power_error = 0;
    uint32_t wakeup_factor = 0;
    bool hr_wakeup = false;
    uint32_t charge_time = 0;
    bool falling = false;
    uint32_t falling_detect_time = 0;
    uint32_t tachyon_wdt_status = 0;
    uint32_t analog_xy_polling = 0;
    uint32_t baryon_timestamp = 0x00012345u; // synthetic syscon timestamp
    uint32_t battery_serial = 1;
    uint32_t battery_status = 1;              // synthetic "present" status
    uint32_t battery_volt_ad = 3290;
    uint32_t battery_elec_ad = 3240;
    uint32_t battery_temp_ad = 308;
    uint32_t battery_ifc = 0;
    uint32_t battery_total_elec = 1620;
    bool gsensor_enabled = false;
    uint32_t gsensor_version = 0x00010000u;
    uint32_t gsensor_carib = 0;
    uint32_t gsensor_reg = 0;
    std::unordered_map<uint32_t, uint32_t> callbacks;
};

SysconHwState g_syscon;

enum SysconCallback : uint32_t {
    kCbHoldSwitch = 1,
    kCbAlarm = 2,
    kCbLowBattery = 3,
    kCbAcSupply = 4,
    kCbHpConnect = 5,
    kCbPowerSwitch = 6,
    kCbWlanSwitch = 7,
    kCbHrPower = 8,
    kCbHrWakeup = 9,
    kCbGSensor = 10,
    kCbBtPower = 11,
    kCbBtSwitch = 12,
    kCbWlanPower = 13,
    kCbUmdSwitch = 14,
};

void vh_store(CpuContext* ctx, uint32_t& slot) {
    slot = ctx->r[4];
    ctx->r[2] = 0;
}

void vh_bool(CpuContext* ctx, bool value) {
    ctx->r[2] = value ? 1u : 0u;
}

void vh_syscon_set_cb(CpuContext* ctx, uint32_t id) {
    g_syscon.callbacks[id] = ctx->r[4];
    ctx->r[2] = 0;
}

void vh_syscon_get_hold(CpuContext* ctx) { vh_bool(ctx, g_syscon.hold_switch); }
void vh_syscon_set_polling(CpuContext* ctx) { vh_store(ctx, g_syscon.polling_mode); }
void vh_syscon_ctrl_ms_power(CpuContext* ctx) { vh_store(ctx, g_syscon.ms_power_ctrl); }
void vh_syscon_power_standby(CpuContext* ctx) { g_syscon.suspended = true; ctx->r[2] = 0; }
void vh_syscon_power_suspend(CpuContext* ctx) { g_syscon.suspended = true; ctx->r[2] = 0; }
void vh_syscon_cb_hr(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbHrPower); }
void vh_syscon_power_supply_status(CpuContext* ctx) {
    // 0x80 = AC online, matching the existing sceSysconGetPowerStatus default.
    ctx->r[2] = g_syscon.ac_supplied ? 0x80u : 0x00u;
}
void vh_syscon_forbid_charge(CpuContext* ctx) { g_syscon.charge_enabled = false; ctx->r[2] = 0; }
void vh_syscon_get_usb_power_type(CpuContext* ctx) { ctx->r[2] = g_syscon.usb_power_type; }
void vh_syscon_cb_alarm(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbAlarm); }
void vh_syscon_set_usb_status(CpuContext* ctx) { vh_store(ctx, g_syscon.usb_status); }
void vh_syscon_get_wlan_switch(CpuContext* ctx) { vh_bool(ctx, g_syscon.wlan_switch); }
void vh_syscon_cb_hold(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbHoldSwitch); }
void vh_syscon_battery_elec(CpuContext* ctx) {
    ctx->r[2] = g_syscon.battery_full_cap * g_syscon.battery_percent / 100u;
}
void vh_syscon_ctrl_wlan_power(CpuContext* ctx) {
    g_syscon.wlan_power_ctrl = ctx->r[4];
    g_syscon.wlan_power = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}
void vh_syscon_battery_full_cap(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_full_cap; }
void vh_syscon_battery_limit_time(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_limit_time; }
void vh_syscon_cb_wlan(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbWlanSwitch); }
void vh_syscon_get_lepton_power(CpuContext* ctx) { ctx->r[2] = g_syscon.lepton_power_ctrl; }
void vh_syscon_cb_low_battery(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbLowBattery); }
void vh_syscon_permit_charge(CpuContext* ctx) { g_syscon.charge_enabled = true; ctx->r[2] = 0; }
void vh_syscon_cb_ac(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbAcSupply); }
void vh_syscon_cb_hp(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbHpConnect); }
void vh_syscon_get_bt_status(CpuContext* ctx) { vh_bool(ctx, g_syscon.bt_power); }
void vh_syscon_battery_cycle(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_cycle; }
void vh_syscon_get_wlan_status(CpuContext* ctx) { vh_bool(ctx, g_syscon.wlan_power); }
void vh_syscon_get_ms_power(CpuContext* ctx) { ctx->r[2] = g_syscon.ms_power_ctrl; }
void vh_syscon_ctrl_tachyon_voltage(CpuContext* ctx) { vh_store(ctx, g_syscon.tachyon_voltage); }
void vh_syscon_battery_status_cap(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_percent; }
void vh_syscon_ctrl_tachyon_avc(CpuContext* ctx) { vh_store(ctx, g_syscon.tachyon_avc_power); }
void vh_syscon_get_wakeup_req(CpuContext* ctx) { ctx->r[2] = g_syscon.wakeup_req; }
void vh_syscon_is_ac_supplied(CpuContext* ctx) { vh_bool(ctx, g_syscon.ac_supplied); }
void vh_syscon_battery_volt(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_volt; }
void vh_syscon_get_wlan_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.wlan_power_ctrl; }
void vh_syscon_set_affirmative_retry(CpuContext* ctx) { vh_store(ctx, g_syscon.affirmative_retry); }
void vh_syscon_ctrl_hr_power(CpuContext* ctx) {
    g_syscon.hr_power_ctrl = ctx->r[4];
    g_syscon.hr_power = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}
void vh_syscon_is_alarmed(CpuContext* ctx) { vh_bool(ctx, g_syscon.callbacks.count(kCbAlarm) != 0); }
void vh_syscon_battery_temp(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_temp; }
void vh_syscon_cb_power_switch(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbPowerSwitch); }
void vh_syscon_get_hr_status(CpuContext* ctx) { vh_bool(ctx, g_syscon.hr_power); }
void vh_syscon_ctrl_voltage(CpuContext* ctx) { vh_store(ctx, g_syscon.voltage_ctrl); }
void vh_syscon_get_baryon_version(CpuContext* ctx) { ctx->r[2] = g_syscon.baryon_version; }

// Second syscon wave: power rails, switches, battery AD channels and callbacks
// are scalar getters/setters. Pointer-out register APIs stay safe stubs.
void vh_syscon_get_hp_connect(CpuContext* ctx) { vh_bool(ctx, g_syscon.hp_connect); }
void vh_syscon_get_bt_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.bt_power_ctrl; }
void vh_syscon_ctrl_bt_power(CpuContext* ctx) {
    g_syscon.bt_power_ctrl = ctx->r[4];
    g_syscon.bt_power = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}
void vh_syscon_get_bt_switch(CpuContext* ctx) { vh_bool(ctx, g_syscon.bt_switch); }
void vh_syscon_get_power_switch(CpuContext* ctx) { vh_bool(ctx, g_syscon.power_switch); }
void vh_syscon_get_hdd_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.hdd_power_ctrl; }
void vh_syscon_ctrl_hdd_power(CpuContext* ctx) { vh_store(ctx, g_syscon.hdd_power_ctrl); }
void vh_syscon_get_dve_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.dve_power_ctrl; }
void vh_syscon_ctrl_dve_power(CpuContext* ctx) { vh_store(ctx, g_syscon.dve_power_ctrl); }
void vh_syscon_get_lcd_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.lcd_power_ctrl; }
void vh_syscon_ctrl_lcd_power(CpuContext* ctx) { vh_store(ctx, g_syscon.lcd_power_ctrl); }
void vh_syscon_get_tachyon_avc_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.tachyon_avc_power; }
void vh_syscon_get_tachyon_vme_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.tachyon_vme_power_ctrl; }
void vh_syscon_ctrl_tachyon_vme_power(CpuContext* ctx) { vh_store(ctx, g_syscon.tachyon_vme_power_ctrl); }
void vh_syscon_get_tachyon_aw_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.tachyon_aw_power_ctrl; }
void vh_syscon_ctrl_tachyon_aw_power(CpuContext* ctx) { vh_store(ctx, g_syscon.tachyon_aw_power_ctrl); }
void vh_syscon_get_usb_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.usb_power_ctrl; }
void vh_syscon_ctrl_usb_power(CpuContext* ctx) { vh_store(ctx, g_syscon.usb_power_ctrl); }
void vh_syscon_get_wlan_led_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.wlan_led_ctrl; }
void vh_syscon_ctrl_power(CpuContext* ctx) { vh_store(ctx, g_syscon.power_ctrl); }
void vh_syscon_get_video_cable(CpuContext* ctx) { ctx->r[2] = g_syscon.video_cable; }
void vh_syscon_get_power_error(CpuContext* ctx) { ctx->r[2] = g_syscon.power_error; }
void vh_syscon_get_g_value(CpuContext* ctx) { ctx->r[2] = g_syscon.gsensor_carib; }
void vh_syscon_get_wakeup_factor(CpuContext* ctx) { ctx->r[2] = g_syscon.wakeup_factor; }
void vh_syscon_get_hr_power_ctrl(CpuContext* ctx) { ctx->r[2] = g_syscon.hr_power_ctrl; }
void vh_syscon_get_hr_wakeup_status(CpuContext* ctx) { vh_bool(ctx, g_syscon.hr_wakeup); }
void vh_syscon_cb_hr_wakeup(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbHrWakeup); }
void vh_syscon_set_hr_wakeup(CpuContext* ctx) { g_syscon.hr_wakeup = (ctx->r[4] != 0); ctx->r[2] = 0; }
void vh_syscon_battery_cap(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_percent; }
void vh_syscon_battery_status(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_status; }
void vh_syscon_battery_volt_ad(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_volt_ad; }
void vh_syscon_battery_elec_ad(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_elec_ad; }
void vh_syscon_battery_temp_ad(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_temp_ad; }
void vh_syscon_battery_serial(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_serial; }
void vh_syscon_battery_ifc(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_ifc; }
void vh_syscon_battery_rcap(CpuContext* ctx) {
    ctx->r[2] = g_syscon.battery_full_cap * g_syscon.battery_percent / 100u;
}
void vh_syscon_battery_charge_time(CpuContext* ctx) { ctx->r[2] = g_syscon.charge_time; }
void vh_syscon_battery_total_elec(CpuContext* ctx) { ctx->r[2] = g_syscon.battery_total_elec; }
void vh_syscon_battery_nop(CpuContext* ctx) { ctx->r[2] = 0; }
void vh_syscon_ctrl_charge(CpuContext* ctx) {
    g_syscon.charge_enabled = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}
void vh_syscon_is_falling(CpuContext* ctx) { vh_bool(ctx, g_syscon.falling); }
void vh_syscon_get_falling_time(CpuContext* ctx) { ctx->r[2] = g_syscon.falling_detect_time; }
void vh_syscon_get_tachyon_wdt(CpuContext* ctx) { ctx->r[2] = g_syscon.tachyon_wdt_status; }
void vh_syscon_ctrl_analog_xy(CpuContext* ctx) { vh_store(ctx, g_syscon.analog_xy_polling); }
void vh_syscon_get_baryon_timestamp(CpuContext* ctx) { ctx->r[2] = g_syscon.baryon_timestamp; }
void vh_syscon_get_gsensor_version(CpuContext* ctx) { ctx->r[2] = g_syscon.gsensor_version; }
void vh_syscon_get_gsensor_carib(CpuContext* ctx) { ctx->r[2] = g_syscon.gsensor_carib; }
void vh_syscon_ctrl_gsensor(CpuContext* ctx) {
    g_syscon.gsensor_enabled = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}
void vh_syscon_read_gsensor_reg(CpuContext* ctx) { ctx->r[2] = g_syscon.gsensor_reg; }
void vh_syscon_write_gsensor_reg(CpuContext* ctx) { g_syscon.gsensor_reg = ctx->r[4]; ctx->r[2] = 0; }
void vh_syscon_cb_gsensor(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbGSensor); }
void vh_syscon_cb_bt_power(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbBtPower); }
void vh_syscon_cb_bt_switch(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbBtSwitch); }
void vh_syscon_cb_wlan_power(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbWlanPower); }
void vh_syscon_cb_umd_switch(CpuContext* ctx) { vh_syscon_set_cb(ctx, kCbUmdSwitch); }

// ---------------------------------------------------------------------------
// SysMemForKernel: UID objects, UID types, partition heap, system status.
// ---------------------------------------------------------------------------
struct UidObject {
    std::string name;
    int32_t type = 0;
    uint32_t hold_count = 1;
};

struct MemBlock {
    uint32_t addr = 0;
    uint32_t size = 0;
    uint32_t partition = 0;
    uint32_t type = 0;
};

std::unordered_map<int32_t, UidObject> g_uid_objects;
std::unordered_map<int32_t, int32_t> g_uid_type_parent;
std::unordered_map<int32_t, std::string> g_uid_type_names;
int32_t g_next_uid = 100;
int32_t g_next_uid_type = 1;
std::unordered_map<int32_t, MemBlock> g_mem_blocks;
int32_t g_next_block_uid = 0x1000;
uint32_t g_mem_cursor = 0x09100000u;
uint32_t g_sys_status = 0x00020001u;
bool g_reboot_kernel = false;
uint32_t g_ddr_protection = 0;
uint32_t g_rng_state = 0x13579BDFu;

constexpr uint32_t kErrNotFound = 0x800200D8u;
constexpr uint32_t kErrBusy = 0x800200D4u;
constexpr uint32_t kErrInvalidSize = 0x800200D9u;
constexpr uint32_t kErrInvalidArgument = 0x800200D9u;
constexpr uint32_t kErrBadFd = 0x80020323u;
constexpr uint32_t kErrInvalidIntr = 0x80020065u; // SCE_ERROR_KERNEL_INVALID_INTERRUPT (uofw errors.h)
constexpr uint32_t kHeapBase = 0x09100000u;
constexpr uint32_t kHeapLimit = 0x09E00000u;

// Global game information exposed by sceKernelGetGameInfo()/CopyGameInfo() and
// shared by the QTGP / DNAS / compiler-version / replace-UMD accessors.
// Layout follows the public SceGameInfo interface (220 bytes).
struct GameInfoState {
    uint32_t size = 220;
    uint32_t flags = 0;
    uint8_t umd_data_string[16]{};
    uint8_t expect_umd_data[16]{};
    uint8_t qtgp2[8]{};
    uint8_t qtgp3[16]{};
    uint32_t allow_replace_umd = 0;
    char title_id[16] = "ULUS00001";
    uint32_t parental_level = 0;
    char vsh_version[8] = "6.60";
    uint32_t umd_cache_on = 0;
    uint32_t compiled_sdk_version = 0x06060110u; // synthetic 6.61 SDK marker
    uint32_t compiler_version = 0x00010000u;
    uint32_t dnas = 0;
    uint32_t utility_location = 0;
    char vsh_bootfilename[64] = "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";
    char gamedata_id[16] = "ANYPSP0001";
    char app_ver[8] = "01.00";
    uint8_t subscription_validity[8]{};
    uint32_t bootable = 1;
    uint32_t opnssmp_ver = 0;
};
static_assert(sizeof(GameInfoState) == 220, "SceGameInfo layout must stay 220 bytes");
GameInfoState g_game_info;
constexpr uint32_t kGameInfoAddress = 0x08FF0000u;

void sync_game_info(const CpuContext* ctx) {
    if (ctx != nullptr && ctx->mem != nullptr) {
        ctx->mem->write_block(kGameInfoAddress, &g_game_info, sizeof(g_game_info));
    }
}

// Synthetic UID control blocks handed out by sceKernelGetUIDcontrolBlock*.
// Each slot is 64 bytes of SceSysmemUidCB header plus 64 bytes for the name.
std::unordered_map<int32_t, uint32_t> g_uid_cb_addrs;
std::unordered_map<int32_t, uint32_t> g_uid_type_cb_addrs;

std::string read_guest_string(const CpuContext* ctx, uint32_t addr, size_t max_len = 64) {
    if (ctx->mem == nullptr || addr == 0) return {};
    return ctx->mem->read_cstr(addr, max_len);
}

void write_guest_string(const CpuContext* ctx, uint32_t addr, const std::string& text, uint32_t max_len) {
    if (ctx->mem == nullptr || addr == 0 || max_len == 0) return;
    const size_t n = (text.size() < max_len) ? text.size() : static_cast<size_t>(max_len - 1);
    if (n > 0) ctx->mem->write_block(addr, text.data(), static_cast<uint32_t>(n));
    ctx->mem->write_u8(addr + static_cast<uint32_t>(n), 0);
}

void vh_sysmem_alloc_part(CpuContext* ctx) {
    const uint64_t sz = (uint64_t{ctx->r[7]} + 15u) & ~15ull;
    if (sz == 0 || sz > kHeapLimit - g_mem_cursor) {
        ctx->r[2] = 0x800200D9u;
        return;
    }
    const int32_t uid = g_next_block_uid++;
    g_mem_blocks[uid] = MemBlock{g_mem_cursor, static_cast<uint32_t>(sz), ctx->r[4], ctx->r[6]};
    g_mem_cursor += static_cast<uint32_t>(sz);
    ctx->r[2] = static_cast<uint32_t>(uid);
}

void vh_sysmem_max_free(CpuContext* ctx) { ctx->r[2] = 0x09E00000u - g_mem_cursor; }
void vh_sysmem_real_memory_size(CpuContext* ctx) { ctx->r[2] = 0x02000000u; }

void vh_sysmem_create_uid(CpuContext* ctx) {
    const int32_t uid = g_next_uid++;
    g_uid_objects[uid] = UidObject{read_guest_string(ctx, ctx->r[5]), static_cast<int32_t>(ctx->r[4])};
    ctx->r[2] = static_cast<uint32_t>(uid);
}

void vh_sysmem_create_uid_type(CpuContext* ctx) {
    const int32_t id = g_next_uid_type++;
    g_uid_type_names[id] = read_guest_string(ctx, ctx->r[4]);
    if ((ctx->r[5] & 0x80000000u) == 0) g_uid_type_parent[id] = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void vh_sysmem_create_uid_type_inherit(CpuContext* ctx) {
    const int32_t id = g_next_uid_type++;
    g_uid_type_names[id] = read_guest_string(ctx, ctx->r[4]);
    g_uid_type_parent[id] = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void vh_sysmem_delete_uid(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    const bool erased = (g_uid_objects.erase(uid) != 0) || (g_uid_type_names.erase(uid) != 0);
    g_uid_type_parent.erase(uid);
    g_uid_cb_addrs.erase(uid);
    g_uid_type_cb_addrs.erase(uid);
    ctx->r[2] = erased ? 0u : kErrNotFound;
}

void vh_sysmem_get_uid_name(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    std::string name;
    if (auto it = g_uid_objects.find(uid); it != g_uid_objects.end()) {
        name = it->second.name;
    } else if (auto tit = g_uid_type_names.find(uid); tit != g_uid_type_names.end()) {
        name = tit->second;
    } else {
        ctx->r[2] = kErrNotFound;
        return;
    }
    write_guest_string(ctx, ctx->r[5], name, ctx->r[6] != 0 ? ctx->r[6] : 32u);
    ctx->r[2] = 0;
}

void vh_sysmem_rename_uid(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    const std::string name = read_guest_string(ctx, ctx->r[5]);
    if (auto it = g_uid_objects.find(uid); it != g_uid_objects.end()) {
        it->second.name = name;
        ctx->r[2] = 0;
    } else if (auto tit = g_uid_type_names.find(uid); tit != g_uid_type_names.end()) {
        tit->second = name;
        ctx->r[2] = 0;
    } else {
        ctx->r[2] = kErrNotFound;
    }
}

void vh_sysmem_is_kind_of(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    const int32_t wanted = static_cast<int32_t>(ctx->r[5]);
    int32_t starts[2] = {uid, 0};
    if (auto it = g_uid_objects.find(uid); it != g_uid_objects.end()) starts[1] = it->second.type;
    for (int32_t start : starts) {
        int32_t cur = start;
        for (int depth = 0; depth < 16 && cur != 0; ++depth) {
            if (cur == wanted) {
                ctx->r[2] = 1;
                return;
            }
            auto pit = g_uid_type_parent.find(cur);
            if (pit == g_uid_type_parent.end()) break;
            cur = pit->second;
        }
    }
    ctx->r[2] = 0;
}

void vh_sysmem_set_system_status(CpuContext* ctx) { vh_store(ctx, g_sys_status); }
void vh_sysmem_get_system_status(CpuContext* ctx) { ctx->r[2] = g_sys_status; }
void vh_sysmem_get_allow_replace_umd(CpuContext* ctx) { ctx->r[2] = g_game_info.allow_replace_umd; }
void vh_sysmem_set_allow_replace_umd(CpuContext* ctx) {
    g_game_info.allow_replace_umd = ctx->r[4];
    sync_game_info(ctx);
    ctx->r[2] = 0;
}
void vh_sysmem_set_reboot_kernel(CpuContext* ctx) { g_reboot_kernel = true; ctx->r[2] = 0; }
void vh_sysmem_set_ddr_protection(CpuContext* ctx) { vh_store(ctx, g_ddr_protection); }

void vh_sysmem_get_initial_random(CpuContext* ctx) {
    uint32_t x = g_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng_state = x;
    ctx->r[2] = x;
}

void vh_sysmem_zero(CpuContext* ctx) { ctx->r[2] = 0; }

// Second SysMemForKernel wave: UID type lookup/removal, hold reference
// counting, lookup by name, compiler version and free-size totals. All of the
// names below appear in the trace as module exports rather than imports.
void vh_sysmem_get_uid_type(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    if (auto it = g_uid_objects.find(uid); it != g_uid_objects.end()) {
        ctx->r[2] = static_cast<uint32_t>(it->second.type);
    } else if (g_uid_type_names.count(uid) != 0) {
        ctx->r[2] = static_cast<uint32_t>(uid);
    } else {
        ctx->r[2] = kErrNotFound;
    }
}

void vh_sysmem_delete_uid_type(CpuContext* ctx) {
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    const bool erased = g_uid_type_names.erase(id) != 0;
    g_uid_type_parent.erase(id);
    g_uid_type_cb_addrs.erase(id);
    for (auto& entry : g_uid_type_parent) {
        if (entry.second == id) entry.second = 0;
    }
    ctx->r[2] = erased ? 0u : kErrNotFound;
}

void vh_sysmem_hold_uid(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_uid_objects.find(uid);
    if (it == g_uid_objects.end()) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    ++it->second.hold_count;
    ctx->r[2] = it->second.hold_count;
}

void vh_sysmem_release_uid(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_uid_objects.find(uid);
    if (it == g_uid_objects.end()) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    if (it->second.hold_count <= 1) {
        ctx->r[2] = kErrBusy; // last reference belongs to the owner
        return;
    }
    --it->second.hold_count;
    ctx->r[2] = it->second.hold_count;
}

void vh_sysmem_is_hold(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_uid_objects.find(uid);
    ctx->r[2] = (it != g_uid_objects.end() && it->second.hold_count > 1) ? 1u : 0u;
}

void vh_sysmem_search_uid_by_name(CpuContext* ctx) {
    const std::string wanted = read_guest_string(ctx, ctx->r[4]);
    if (wanted.empty()) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    for (const auto& entry : g_uid_objects) {
        if (entry.second.name == wanted) {
            ctx->r[2] = static_cast<uint32_t>(entry.first);
            return;
        }
    }
    for (const auto& entry : g_uid_type_names) {
        if (entry.second == wanted) {
            ctx->r[2] = static_cast<uint32_t>(entry.first);
            return;
        }
    }
    ctx->r[2] = kErrNotFound;
}

void vh_sysmem_total_free(CpuContext* ctx) { ctx->r[2] = 0x09E00000u - g_mem_cursor; }
void vh_sysmem_get_compiler_version(CpuContext* ctx) { ctx->r[2] = g_game_info.compiler_version; }
void vh_sysmem_set_compiler_version(CpuContext* ctx) {
    g_game_info.compiler_version = ctx->r[4];
    sync_game_info(ctx);
    ctx->r[2] = 0;
}
void vh_sysmem_get_awe_dram_size(CpuContext* ctx) { ctx->r[2] = 0; }
void vh_sysmem_reboot_kernel(CpuContext* ctx) { g_reboot_kernel = true; ctx->r[2] = 0; }

// ---------------------------------------------------------------------------
// InterruptManagerForKernel: interrupt nesting level, logging flags and the
// user-mode handler/stack knobs observed in the trace.
// ---------------------------------------------------------------------------
uint32_t g_intr_level = 0;
bool g_intr_logging = false;
bool g_usermode_intr_acceptable = true;
uint32_t g_syscall_table = 0;
constexpr uint32_t kSyntheticUserIntrStack = 0x08F00000u;

void vh_intr_set_level(CpuContext* ctx) {
    g_intr_level = ctx->r[4];
    ctx->r[2] = 0;
}
void vh_intr_set_usermode_acceptable(CpuContext* ctx) {
    g_usermode_intr_acceptable = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}
void vh_intr_get_user_stack(CpuContext* ctx) { ctx->r[2] = kSyntheticUserIntrStack; }
void vh_intr_register_syscall_table(CpuContext* ctx) { vh_store(ctx, g_syscall_table); }
void vh_intr_set_logging(CpuContext* ctx) {
    g_intr_logging = (ctx->r[4] != 0);
    ctx->r[2] = 0;
}
void vh_intr_clear_logging(CpuContext* ctx) { g_intr_logging = false; ctx->r[2] = 0; }
void vh_intr_is_occurred(CpuContext* ctx) { ctx->r[2] = 0; }

// sceKernelIsSubInterruptOccured (kernel NID 0x4351DD4E; user-mode counterpart
// 0xFC4374B8, already served by the InterruptManager alias). Public uofw
// semantics (src/kd/interruptman/interruptman.c): reject intrNum >= 68 with
// SCE_ERROR_KERNEL_INVALID_INTERRUPT, reject out-of-range subIntrNum, require
// a registered handler with a cbIsOccured callback (otherwise
// SCE_ERROR_KERNEL_HANDLER_NOTFOUND) and return the controller-reported
// occurrence state. The emulator does not simulate interrupts (consistent with
// sceKernelIsInterruptOccurred above, which always reports 0) and
// sceKernelRegisterSubIntrHandler is a stateless success stub, so the
// subIntrNum upper bound and the handler-not-found path cannot be modeled;
// arguments that pass validation return 0 ("not occurred"). Negative
// intrNum/subIntrNum are rejected here: uofw only checks the upper bound, but
// a negative index would be an out-of-bounds table read on real firmware, so
// treating it as an invalid interrupt is the safe emulator behavior (this
// deviation is documented, not hardware-verified).
void vh_intr_is_sub_occurred(CpuContext* ctx) {
    const int32_t intr_num = static_cast<int32_t>(ctx->r[4]);
    const int32_t sub_intr_num = static_cast<int32_t>(ctx->r[5]);
    if (intr_num < 0 || intr_num >= 68 || sub_intr_num < 0) {
        ctx->r[2] = kErrInvalidIntr;
        return;
    }
    ctx->r[2] = 0;
}

// ---------------------------------------------------------------------------
// sceDdr_driver, sceI2c_driver, sceMeMemory_driver / sceMeCore_driver, sceUmd.
// ---------------------------------------------------------------------------
uint32_t g_ddr_power_down_counter = 0;
uint32_t g_ddr_pll_clock = 0;

void vh_ddr_get_power_down_counter(CpuContext* ctx) { ctx->r[2] = g_ddr_power_down_counter; }
void vh_ddr_set_power_down_counter(CpuContext* ctx) { vh_store(ctx, g_ddr_power_down_counter); }
void vh_ddr_change_pll_clock(CpuContext* ctx) { vh_store(ctx, g_ddr_pll_clock); }

uint32_t g_i2c_clock = 0;
uint32_t g_i2c_polling_mode = 0;
uint32_t g_i2c_debug_handler = 0;
uint32_t g_i2c_last_tx_len = 0;

void vh_i2c_set_clock(CpuContext* ctx) { vh_store(ctx, g_i2c_clock); }
void vh_i2c_master_transmit(CpuContext* ctx) {
    g_i2c_last_tx_len = ctx->r[5];
    ctx->r[2] = 0;
}
void vh_i2c_master_transmit_receive(CpuContext* ctx) {
    g_i2c_last_tx_len = ctx->r[5];
    ctx->r[2] = 0;
}
void vh_i2c_master_receive(CpuContext* ctx) { ctx->r[2] = 0; }
void vh_i2c_set_polling_mode(CpuContext* ctx) { vh_store(ctx, g_i2c_polling_mode); }
void vh_i2c_reset(CpuContext* ctx) {
    g_i2c_clock = 0;
    g_i2c_last_tx_len = 0;
    ctx->r[2] = 0;
}
void vh_i2c_set_debug_handlers(CpuContext* ctx) { vh_store(ctx, g_i2c_debug_handler); }

uint32_t g_me_heap_cursor = 0x09F00000u; // upper 1 MiB of user RAM, reserved for synthetic ME allocations
constexpr uint32_t kMeHeapLimit = 0x0A000000u;
bool g_me_booted = false;

void vh_me_malloc(CpuContext* ctx) {
    const uint32_t size = (ctx->r[4] + 15u) & ~15u;
    if (size == 0 || g_me_heap_cursor + size > kMeHeapLimit) {
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = g_me_heap_cursor;
    g_me_heap_cursor += size;
}

void vh_me_calloc(CpuContext* ctx) {
    const uint32_t count = ctx->r[4];
    const uint32_t elem = ctx->r[5];
    if (count != 0 && elem > 0xFFFFFFFFu / count) {
        ctx->r[2] = 0;
        return;
    }
    const uint32_t size = (count * elem + 15u) & ~15u;
    if (size == 0 || g_me_heap_cursor + size > kMeHeapLimit) {
        ctx->r[2] = 0;
        return;
    }
    if (ctx->mem != nullptr) {
        ctx->mem->write_block(g_me_heap_cursor, std::string(size, '\0').data(), size);
    }
    ctx->r[2] = g_me_heap_cursor;
    g_me_heap_cursor += size;
}

void vh_me_free(CpuContext* ctx) { ctx->r[2] = 0; }
void vh_me_boot_start(CpuContext* ctx) { g_me_booted = true; ctx->r[2] = 0; }

uint32_t g_umd_drive_status = 0;
constexpr uint32_t kUmdDetectCallbackId = 0x00000100u;
uint32_t g_umd_detect_cb_id = kUmdDetectCallbackId;

void vh_umd_clear_drive_status(CpuContext* ctx) { g_umd_drive_status = 0; ctx->r[2] = 0; }
void vh_umd_get_detect_cb_id(CpuContext* ctx) { ctx->r[2] = g_umd_detect_cb_id; }
void vh_umd_set_detect_cb_id(CpuContext* ctx) { vh_store(ctx, g_umd_detect_cb_id); }
void vh_umd_get_event_flag_id(CpuContext* ctx) { ctx->r[2] = 0x00000200u; }

// Third SysMemForKernel wave: memory-block management on the synthetic
// partition heap. Query structs use a documented synthetic layout:
//   block info:     u32 addr, u32 size, u32 partition, u32 type
//   partition info: u32 total, u32 free, u32 used
//   heap info:      u32 free, u32 total
//   system info:    u32 total_ram, u32 free_heap, u32 used_heap
uint32_t g_gprof_fn = 0;
uint32_t g_gcov_fn = 0;
uint32_t g_get_id_fn = 0;

void vh_sysmem_query_block_info(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_mem_blocks.find(uid);
    if (it == g_mem_blocks.end()) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    if (ctx->mem != nullptr && ctx->r[5] != 0) {
        const uint32_t out = ctx->r[5];
        ctx->mem->write_u32(out + 0, it->second.addr);
        ctx->mem->write_u32(out + 4, it->second.size);
        ctx->mem->write_u32(out + 8, it->second.partition);
        ctx->mem->write_u32(out + 12, it->second.type);
    }
    ctx->r[2] = 0;
}

void vh_sysmem_query_partition_info(CpuContext* ctx) {
    if (ctx->mem != nullptr && ctx->r[5] != 0) {
        const uint32_t out = ctx->r[5];
        const uint32_t used = g_mem_cursor - kHeapBase;
        ctx->mem->write_u32(out + 0, kHeapLimit - kHeapBase);
        ctx->mem->write_u32(out + 4, kHeapLimit - g_mem_cursor);
        ctx->mem->write_u32(out + 8, used);
    }
    ctx->r[2] = 0;
}

void vh_sysmem_resize_block(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_mem_blocks.find(uid);
    if (it == g_mem_blocks.end()) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    const uint32_t new_size = (ctx->r[5] + 15u) & ~15u;
    if (new_size == 0) {
        ctx->r[2] = kErrInvalidSize;
        return;
    }
    MemBlock& blk = it->second;
    if (new_size <= blk.size) {
        blk.size = new_size;
        ctx->r[2] = 0;
        return;
    }
    const uint32_t delta = new_size - blk.size;
    if (blk.addr + blk.size != g_mem_cursor || g_mem_cursor + delta > kHeapLimit) {
        ctx->r[2] = kErrBusy; // only the top block can grow in the synthetic heap
        return;
    }
    blk.size = new_size;
    g_mem_cursor += delta;
    ctx->r[2] = 0;
}

void vh_sysmem_separate_block(CpuContext* ctx) {
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_mem_blocks.find(uid);
    if (it == g_mem_blocks.end()) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    const uint32_t first = (ctx->r[5] + 15u) & ~15u;
    if (first == 0 || first >= it->second.size) {
        ctx->r[2] = kErrInvalidSize;
        return;
    }
    const int32_t new_uid = g_next_block_uid++;
    MemBlock tail = it->second;
    tail.addr += first;
    tail.size -= first;
    it->second.size = first;
    g_mem_blocks[new_uid] = tail;
    ctx->r[2] = static_cast<uint32_t>(new_uid);
}

void vh_sysmem_joint_block(CpuContext* ctx) {
    const int32_t uid1 = static_cast<int32_t>(ctx->r[4]);
    const int32_t uid2 = static_cast<int32_t>(ctx->r[5]);
    auto it1 = g_mem_blocks.find(uid1);
    auto it2 = g_mem_blocks.find(uid2);
    if (it1 == g_mem_blocks.end() || it2 == g_mem_blocks.end() || uid1 == uid2) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    auto first = it1;
    auto second = it2;
    if (first->second.addr > second->second.addr) std::swap(first, second);
    if (first->second.addr + first->second.size != second->second.addr) {
        ctx->r[2] = kErrInvalidSize; // blocks are not adjacent
        return;
    }
    const int32_t merged_uid = first->first;
    first->second.size += second->second.size;
    g_mem_blocks.erase(second);
    ctx->r[2] = static_cast<uint32_t>(merged_uid);
}

void vh_sysmem_get_sysmem_id_list(CpuContext* ctx) {
    std::vector<int32_t> ids;
    ids.reserve(g_mem_blocks.size());
    for (const auto& entry : g_mem_blocks) ids.push_back(entry.first);
    std::sort(ids.begin(), ids.end());
    const uint32_t max_count = ctx->r[5];
    uint32_t written = 0;
    if (ctx->mem != nullptr && ctx->r[4] != 0) {
        for (int32_t id : ids) {
            if (written >= max_count) break;
            ctx->mem->write_u32(ctx->r[4] + written * 4u, static_cast<uint32_t>(id));
            ++written;
        }
    }
    ctx->r[2] = written;
}

void vh_sysmem_get_sys_memory_info(CpuContext* ctx) {
    if (ctx->mem != nullptr && ctx->r[4] != 0) {
        const uint32_t out = ctx->r[4];
        ctx->mem->write_u32(out + 0, 0x02000000u);
        ctx->mem->write_u32(out + 4, kHeapLimit - g_mem_cursor);
        ctx->mem->write_u32(out + 8, g_mem_cursor - kHeapBase);
    }
    ctx->r[2] = 0;
}

void vh_sysmem_query_heap_info(CpuContext* ctx) {
    if (ctx->mem != nullptr && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4] + 0, kHeapLimit - g_mem_cursor);
        ctx->mem->write_u32(ctx->r[4] + 4, kHeapLimit - kHeapBase);
    }
    ctx->r[2] = 0;
}

void vh_sysmem_set_dnas(CpuContext* ctx) {
    g_game_info.dnas = ctx->r[4];
    sync_game_info(ctx);
    ctx->r[2] = 0;
}
void vh_sysmem_get_dnas(CpuContext* ctx) { ctx->r[2] = g_game_info.dnas; }
void vh_sysmem_set_gprof_fn(CpuContext* ctx) { vh_store(ctx, g_gprof_fn); }
void vh_sysmem_set_gcov_fn(CpuContext* ctx) { vh_store(ctx, g_gcov_fn); }
void vh_sysmem_register_get_id_fn(CpuContext* ctx) { vh_store(ctx, g_get_id_fn); }
void vh_sysmem_noop_ok(CpuContext* ctx) { ctx->r[2] = 0; }

// Third wave for IoFileMgrForKernel: validate/terminate descriptors against
// the real VFS handle table so kernel-side callers see the same state as
// user-side sceIo calls.
std::vector<uint32_t> g_io_hooks;

void vh_io_add_hook(CpuContext* ctx) {
    g_io_hooks.push_back(ctx->r[4]);
    ctx->r[2] = 0;
}

void vh_io_validate_fd(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = vfs_is_valid_fd(fd) ? 0u : kErrBadFd;
}

void vh_io_terminate_fd(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (fd >= 0 && fd <= 2) {
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = vfs_close_fd(fd) ? 0u : kErrBadFd;
}

void vh_io_get_uid(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    // The VFS descriptor is already the SceUID handed to guest code by sceIoOpen.
    ctx->r[2] = vfs_is_valid_fd(fd) ? static_cast<uint32_t>(fd) : kErrBadFd;
}

// ---------------------------------------------------------------------------
// Fourth wave: SceGameInfo / QTGP / get-ID callback / memory helpers, UID
// control-block views, interrupt monitor registration, ME wrapper + power/GE
// aliases and UMD replace/medium state.
// ---------------------------------------------------------------------------
void vh_sysmem_get_game_info(CpuContext* ctx) {
    sync_game_info(ctx);
    ctx->r[2] = kGameInfoAddress;
}

void vh_sysmem_copy_game_info(CpuContext* ctx) {
    if (ctx->mem == nullptr || ctx->r[4] == 0) {
        ctx->r[2] = kErrInvalidArgument;
        return;
    }
    const uint32_t requested = ctx->mem->read_u32(ctx->r[4]);
    const size_t count = (requested == 0 || requested > sizeof(GameInfoState))
                             ? sizeof(GameInfoState)
                             : requested;
    ctx->mem->write_block(ctx->r[4], &g_game_info, count);
    if (count >= sizeof(uint32_t)) ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(sizeof(GameInfoState)));
    ctx->r[2] = 0;
}

bool copy_qtgp_array(CpuContext* ctx, uint8_t* field, uint32_t count, bool from_guest) {
    if (ctx->mem == nullptr || ctx->r[4] == 0) {
        ctx->r[2] = kErrInvalidArgument;
        return false;
    }
    if (from_guest) {
        ctx->mem->read_block(ctx->r[4], field, count);
        sync_game_info(ctx);
    } else {
        ctx->mem->write_block(ctx->r[4], field, count);
    }
    ctx->r[2] = 0;
    return true;
}

void vh_sysmem_get_qtgp2(CpuContext* ctx) {
    copy_qtgp_array(ctx, g_game_info.qtgp2, sizeof(g_game_info.qtgp2), false);
}
void vh_sysmem_set_qtgp2(CpuContext* ctx) {
    copy_qtgp_array(ctx, g_game_info.qtgp2, sizeof(g_game_info.qtgp2), true);
}
void vh_sysmem_get_qtgp3(CpuContext* ctx) {
    copy_qtgp_array(ctx, g_game_info.qtgp3, sizeof(g_game_info.qtgp3), false);
}
void vh_sysmem_set_qtgp3(CpuContext* ctx) {
    copy_qtgp_array(ctx, g_game_info.qtgp3, sizeof(g_game_info.qtgp3), true);
}

void vh_sysmem_get_compiled_sdk_version(CpuContext* ctx) {
    ctx->r[2] = g_game_info.compiled_sdk_version;
}

void vh_sysmem_get_id(CpuContext* ctx) {
    const uint32_t fn = g_get_id_fn;
    g_get_id_fn = 0; // documented: the callback is unregistered once consumed
    if (fn == 0 || ctx->dispatch_table == nullptr) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    const auto saved_r = ctx->r;
    const uint32_t saved_pc = ctx->pc;
    ctx->r[4] = saved_r[4]; // path
    ctx->r[5] = saved_r[5]; // id output buffer
    ctx->r[31] = 0;
    anypsp::dispatch(ctx, fn);
    const uint32_t result = ctx->r[2];
    ctx->r = saved_r;
    ctx->pc = saved_pc;
    ctx->r[2] = result;
}

void vh_sysmem_get_block_head_addr(CpuContext* ctx) {
    auto it = g_mem_blocks.find(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = (it != g_mem_blocks.end()) ? it->second.addr : 0u;
}

void vh_sysmem_partition_max_free(CpuContext* ctx) {
    ctx->r[2] = kHeapLimit - g_mem_cursor;
}

void vh_sysmem_memset(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t size = ctx->r[6];
    if (ctx->mem != nullptr && dst != 0 && size > 0) {
        const uint8_t value = static_cast<uint8_t>(ctx->r[5] & 0xFFu);
        std::vector<uint8_t> chunk(std::min<uint32_t>(size, 4096u), value);
        uint32_t remaining = size;
        uint32_t addr = dst;
        while (remaining > 0) {
            const uint32_t n = std::min<uint32_t>(remaining, static_cast<uint32_t>(chunk.size()));
            ctx->mem->write_block(addr, chunk.data(), n);
            addr += n;
            remaining -= n;
        }
    }
    ctx->r[2] = dst;
}

uint32_t g_uid_cb_cursor = 0x08F80000u;
constexpr uint32_t kUidCbRegionEnd = 0x08FF0000u;

uint32_t alloc_uid_cb_slot() {
    if (g_uid_cb_cursor + 128u > kUidCbRegionEnd) return 0;
    const uint32_t addr = g_uid_cb_cursor;
    g_uid_cb_cursor += 128u;
    return addr;
}

void write_uid_cb(CpuContext* ctx, uint32_t addr, uint32_t meta, int32_t uid, const std::string& name) {
    std::vector<uint8_t> zero(128, 0);
    ctx->mem->write_block(addr, zero.data(), static_cast<uint32_t>(zero.size()));
    const uint32_t name_addr = addr + 64u;
    write_guest_string(ctx, name_addr, name, 64u);
    ctx->mem->write_u32(addr + 0u, 0u);  // PARENT0
    ctx->mem->write_u32(addr + 4u, 0u);  // nextChild
    ctx->mem->write_u32(addr + 8u, meta);
    ctx->mem->write_u32(addr + 12u, static_cast<uint32_t>(uid));
    ctx->mem->write_u32(addr + 16u, name_addr);
    ctx->mem->write_u8(addr + 20u, 0u);  // childSize
    ctx->mem->write_u8(addr + 21u, 9u);  // header size in words (36 bytes)
    ctx->mem->write_u16(addr + 22u, 0u); // attr
    ctx->mem->write_u32(addr + 24u, 0u); // next / numChild
    ctx->mem->write_u32(addr + 28u, 0u); // PARENT1
    ctx->mem->write_u32(addr + 32u, 0u); // funcTable
}

uint32_t ensure_uid_type_cb(CpuContext* ctx, int32_t type_id) {
    if (ctx->mem == nullptr || g_uid_type_names.count(type_id) == 0) return 0;
    auto it = g_uid_type_cb_addrs.find(type_id);
    uint32_t addr = 0;
    if (it != g_uid_type_cb_addrs.end()) {
        addr = it->second;
    } else {
        addr = alloc_uid_cb_slot();
        if (addr == 0) return 0;
        g_uid_type_cb_addrs[type_id] = addr;
    }
    write_uid_cb(ctx, addr, 0u, type_id, g_uid_type_names[type_id]);
    return addr;
}

uint32_t ensure_uid_cb(CpuContext* ctx, int32_t uid) {
    if (ctx->mem == nullptr) return 0;
    auto it = g_uid_objects.find(uid);
    if (it == g_uid_objects.end()) return 0;
    auto cit = g_uid_cb_addrs.find(uid);
    uint32_t addr = 0;
    if (cit != g_uid_cb_addrs.end()) {
        addr = cit->second;
    } else {
        addr = alloc_uid_cb_slot();
        if (addr == 0) return 0;
        g_uid_cb_addrs[uid] = addr;
    }
    const uint32_t meta = ensure_uid_type_cb(ctx, it->second.type);
    write_uid_cb(ctx, addr, meta, uid, it->second.name);
    return addr;
}

void vh_sysmem_get_uid_control_block(CpuContext* ctx) {
    if (ctx->mem == nullptr || ctx->r[5] == 0) {
        ctx->r[2] = kErrInvalidArgument;
        return;
    }
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    uint32_t cb = 0;
    if (g_uid_objects.count(id) != 0) {
        cb = ensure_uid_cb(ctx, id);
    } else if (g_uid_type_names.count(id) != 0) {
        cb = ensure_uid_type_cb(ctx, id);
    }
    if (cb == 0) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    ctx->mem->write_u32(ctx->r[5], cb);
    ctx->r[2] = 0;
}

void vh_sysmem_get_uid_control_block_with_type(CpuContext* ctx) {
    if (ctx->mem == nullptr || ctx->r[5] == 0 || ctx->r[6] == 0) {
        ctx->r[2] = kErrInvalidArgument;
        return;
    }
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    auto it = g_uid_objects.find(id);
    if (it == g_uid_objects.end()) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    const uint32_t type_uid = ctx->mem->read_u32(ctx->r[5] + 12u);
    if (type_uid != static_cast<uint32_t>(it->second.type)) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    const uint32_t cb = ensure_uid_cb(ctx, id);
    if (cb == 0) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    ctx->mem->write_u32(ctx->r[6], cb);
    ctx->r[2] = 0;
}

uint32_t g_intr_monitor_before = 0;
uint32_t g_intr_monitor_after = 0;

void vh_intr_register_monitor(CpuContext* ctx) {
    g_intr_monitor_before = ctx->r[4];
    g_intr_monitor_after = ctx->r[5];
    ctx->r[2] = 0;
}

void vh_intr_release_monitor(CpuContext* ctx) {
    g_intr_monitor_before = 0;
    g_intr_monitor_after = 0;
    ctx->r[2] = 0;
}

bool g_me_wrapper_inited = false;
uint32_t g_me_avc_clock = 0;

void vh_me_wrapper_init(CpuContext* ctx) {
    g_me_wrapper_inited = true;
    ctx->r[2] = 0;
}

void vh_me_wrapper_end(CpuContext* ctx) {
    g_me_wrapper_inited = false;
    ctx->r[2] = 0;
}

void vh_me_power_select_avc_clock(CpuContext* ctx) {
    g_me_avc_clock = ctx->r[4];
    ctx->r[2] = 0;
}

void vh_me_power_ctrl_avc_power(CpuContext* ctx) {
    g_syscon.tachyon_avc_power = ctx->r[4];
    ctx->r[2] = 0;
}


void vh_ge_edram_get_addr(CpuContext* ctx) { ctx->r[2] = VRAM_BASE; }

bool g_umd_medium_present = true;

void vh_umd_check_medium(CpuContext* ctx) {
    ctx->r[2] = g_umd_medium_present ? 1u : 0u;
}

void vh_umd_get_disc_info(CpuContext* ctx) {
    if (ctx->mem == nullptr || ctx->r[4] == 0) {
        ctx->r[2] = kErrInvalidArgument;
        return;
    }
    if (!g_umd_medium_present) {
        ctx->r[2] = kErrNotFound;
        return;
    }
    ctx->mem->write_u32(ctx->r[4] + 4u, 0x10u); // PSP_UMD_TYPE_GAME
    ctx->r[2] = 0;
}

void vh_umd_replace_permit(CpuContext* ctx) {
    g_game_info.allow_replace_umd = 1;
    sync_game_info(ctx);
    ctx->r[2] = 0;
}

void vh_umd_replace_prohibit(CpuContext* ctx) {
    g_game_info.allow_replace_umd = 0;
    sync_game_info(ctx);
    ctx->r[2] = 0;
}

} // namespace

void register_sce_vsh_hw(nid::NidRegistry& reg) {
    // Registered at the real hardware NIDs observed in the VSH trace (not the
    // SHA-1(api_name) keys the earlier driver wave used for safe stubs). The
    // trace catalog detects these keys and leaves them untouched.
    // sceSyscon_driver (42 stateful handlers)
    reg.register_handler("sceSyscon_driver", 0x01792223u, "sceSysconGetHoldSwitch", &vh_syscon_get_hold, true);
    reg.register_handler("sceSyscon_driver", 0x0E4FC766u, "sceSysconSetPollingMode", &vh_syscon_set_polling, true);
    reg.register_handler("sceSyscon_driver", 0x1088ABA8u, "sceSysconCtrlMsPower", &vh_syscon_ctrl_ms_power, true);
    reg.register_handler("sceSyscon_driver", 0x12518439u, "sceSysconPowerStandby", &vh_syscon_power_standby, true);
    reg.register_handler("sceSyscon_driver", 0x17E7753Du, "sceSysconPowerSuspend", &vh_syscon_power_suspend, true);
    reg.register_handler("sceSyscon_driver", 0x21AC8621u, "sceSysconSetHRPowerCallback", &vh_syscon_cb_hr, true);
    reg.register_handler("sceSyscon_driver", 0x22240B41u, "sceSysconGetPowerSupplyStatus", &vh_syscon_power_supply_status, true);
    reg.register_handler("sceSyscon_driver", 0x27F94EE6u, "sceSysconForbidChargeBattery", &vh_syscon_forbid_charge, true);
    reg.register_handler("sceSyscon_driver", 0x28F7032Eu, "_sceSysconGetUsbPowerType", &vh_syscon_get_usb_power_type, true);
    reg.register_handler("sceSyscon_driver", 0x2B7A0D32u, "sceSysconSetAlarmCallback", &vh_syscon_cb_alarm, true);
    reg.register_handler("sceSyscon_driver", 0x2BE8EBC2u, "sceSysconSetUSBStatus", &vh_syscon_set_usb_status, true);
    reg.register_handler("sceSyscon_driver", 0x2D510164u, "sceSysconGetWlanSwitch", &vh_syscon_get_wlan_switch, true);
    reg.register_handler("sceSyscon_driver", 0x399708EBu, "sceSysconSetHoldSwitchCallback", &vh_syscon_cb_hold, true);
    reg.register_handler("sceSyscon_driver", 0x483088B0u, "sceSysconBatteryGetElec", &vh_syscon_battery_elec, true);
    reg.register_handler("sceSyscon_driver", 0x48448373u, "sceSysconCtrlWlanPower", &vh_syscon_ctrl_wlan_power, true);
    reg.register_handler("sceSyscon_driver", 0x4C871BEAu, "sceSysconBatteryGetFullCap", &vh_syscon_battery_full_cap, true);
    reg.register_handler("sceSyscon_driver", 0x4D5A19BBu, "sceSysconBatteryGetLimitTime", &vh_syscon_battery_limit_time, true);
    reg.register_handler("sceSyscon_driver", 0x50446BE5u, "sceSysconSetWlanSwitchCallback", &vh_syscon_cb_wlan, true);
    reg.register_handler("sceSyscon_driver", 0x577C5771u, "sceSysconGetLeptonPowerCtrl", &vh_syscon_get_lepton_power, true);
    reg.register_handler("sceSyscon_driver", 0x599EB8A0u, "sceSysconSetLowBatteryCallback", &vh_syscon_cb_low_battery, true);
    reg.register_handler("sceSyscon_driver", 0x5EDEDED6u, "sceSysconPermitChargeBattery", &vh_syscon_permit_charge, true);
    reg.register_handler("sceSyscon_driver", 0x657DCEF7u, "sceSysconSetAcSupplyCallback", &vh_syscon_cb_ac, true);
    reg.register_handler("sceSyscon_driver", 0x672B79E8u, "sceSysconSetHPConnectCallback", &vh_syscon_cb_hp, true);
    reg.register_handler("sceSyscon_driver", 0x67B66898u, "sceSysconGetBtPowerStatus", &vh_syscon_get_bt_status, true);
    reg.register_handler("sceSyscon_driver", 0x68AF19F1u, "sceSysconBatteryGetCycle", &vh_syscon_battery_cycle, true);
    reg.register_handler("sceSyscon_driver", 0x7216917Fu, "sceSysconGetWlanPowerStatus", &vh_syscon_get_wlan_status, true);
    reg.register_handler("sceSyscon_driver", 0x7672103Bu, "sceSysconGetMsPowerCtrl", &vh_syscon_get_ms_power, true);
    reg.register_handler("sceSyscon_driver", 0x82D9F1BBu, "sceSysconCtrlTachyonVoltage", &vh_syscon_ctrl_tachyon_voltage, true);
    reg.register_handler("sceSyscon_driver", 0x85F5F601u, "sceSysconBatteryGetStatusCap", &vh_syscon_battery_status_cap, true);
    reg.register_handler("sceSyscon_driver", 0x9BC5E33Bu, "sceSysconCtrlTachyonAvcPower", &vh_syscon_ctrl_tachyon_avc, true);
    reg.register_handler("sceSyscon_driver", 0x9D88A8DEu, "sceSysconGetWakeUpReq", &vh_syscon_get_wakeup_req, true);
    reg.register_handler("sceSyscon_driver", 0xA3406117u, "sceSysconIsAcSupplied", &vh_syscon_is_ac_supplied, true);
    reg.register_handler("sceSyscon_driver", 0xA7DB34BBu, "sceSysconBatteryGetVolt", &vh_syscon_battery_volt, true);
    reg.register_handler("sceSyscon_driver", 0xB5B06B81u, "sceSysconGetWlanPowerCtrl", &vh_syscon_get_wlan_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0xB72DDFD2u, "sceSysconSetAffirmativeRertyMode", &vh_syscon_set_affirmative_retry, true);
    reg.register_handler("sceSyscon_driver", 0xBB7260C8u, "sceSysconCtrlHRPower", &vh_syscon_ctrl_hr_power, true);
    reg.register_handler("sceSyscon_driver", 0xC8DB7B74u, "sceSysconIsAlarmed", &vh_syscon_is_alarmed, true);
    reg.register_handler("sceSyscon_driver", 0xCE8B6633u, "sceSysconBatteryGetTemp", &vh_syscon_battery_temp, true);
    reg.register_handler("sceSyscon_driver", 0xD76A105Eu, "sceSysconSetPowerSwitchCallback", &vh_syscon_cb_power_switch, true);
    reg.register_handler("sceSyscon_driver", 0xE58B9388u, "sceSysconGetHRPowerStatus", &vh_syscon_get_hr_status, true);
    reg.register_handler("sceSyscon_driver", 0xF7BCD2A6u, "sceSysconCtrlVoltage", &vh_syscon_ctrl_voltage, true);
    reg.register_handler("sceSyscon_driver", 0xFD5C58CBu, "_sceSysconGetBaryonVersion", &vh_syscon_get_baryon_version, true);

    // SysMemForKernel (22 stateful handlers)
    reg.register_handler("SysMemForKernel", 0x7158CE7Eu, "sceKernelAllocPartitionMemory", &vh_sysmem_alloc_part, true);
    reg.register_handler("SysMemForKernel", 0x0A34C078u, "sceKernelCreateUID", &vh_sysmem_create_uid, true);
    reg.register_handler("SysMemForKernel", 0x034129FBu, "sceKernelCreateUIDtype", &vh_sysmem_create_uid_type, true);
    reg.register_handler("SysMemForKernel", 0xD222DAA7u, "sceKernelCreateUIDtypeInherit", &vh_sysmem_create_uid_type_inherit, true);
    reg.register_handler("SysMemForKernel", 0x361F0F88u, "sceKernelDeleteUID", &vh_sysmem_delete_uid, true);
    reg.register_handler("SysMemForKernel", 0x1C221A08u, "sceKernelGetUIDname", &vh_sysmem_get_uid_name, true);
    reg.register_handler("SysMemForKernel", 0xA7622297u, "sceKernelRenameUID", &vh_sysmem_rename_uid, true);
    reg.register_handler("SysMemForKernel", 0xFFC63884u, "sceKernelIsKindOf", &vh_sysmem_is_kind_of, true);
    reg.register_handler("SysMemForKernel", 0x521AC5A4u, "sceKernelSetSystemStatus", &vh_sysmem_set_system_status, true);
    reg.register_handler("SysMemForKernel", 0x36C503A9u, "sceKernelGetSystemStatus", &vh_sysmem_get_system_status, true);
    reg.register_handler("SysMemForKernel", 0x4972F9D1u, "sceKernelGetAllowReplaceUmd", &vh_sysmem_get_allow_replace_umd, true);
    reg.register_handler("SysMemForKernel", 0xF19BA38Du, "sceKernelSetAllowReplaceUmd", &vh_sysmem_set_allow_replace_umd, true);
    reg.register_handler("SysMemForKernel", 0x96A3CE2Cu, "sceKernelSetRebootKernel", &vh_sysmem_set_reboot_kernel, true);
    reg.register_handler("SysMemForKernel", 0x83B5226Du, "sceKernelSetDdrMemoryProtection", &vh_sysmem_set_ddr_protection, true);
    reg.register_handler("SysMemForKernel", 0x4A325AA0u, "sceKernelGetInitialRandomValue", &vh_sysmem_get_initial_random, true);
    reg.register_handler("SysMemForKernel", 0x6D9E2DD6u, "sceKernelSysMemRealMemorySize", &vh_sysmem_real_memory_size, true);
    reg.register_handler("SysMemForKernel", 0x01810023u, "sceKernelHeapTotalFreeSize", &vh_sysmem_max_free, true);
    reg.register_handler("SysMemForKernel", 0xA291F107u, "sceKernelMaxFreeMemSize", &vh_sysmem_max_free, true);
    reg.register_handler("SysMemForKernel", 0x03072750u, "sceKernelSysMemMaxFreeMemSize", &vh_sysmem_max_free, true);
    reg.register_handler("SysMemForKernel", 0xD3CA555Cu, "sceKernelGetMEeDramSaveSize", &vh_sysmem_zero, true);
    reg.register_handler("SysMemForKernel", 0xFDC97D28u, "sceKernelGetMEeDramSaveAddr", &vh_sysmem_zero, true);
    reg.register_handler("SysMemForKernel", 0xE0EB8CBEu, "sceKernelGetAWeDramSaveAddr", &vh_sysmem_zero, true);

    // sceSyscon_driver - wave 2 (53 stateful handlers)
    reg.register_handler("sceSyscon_driver", 0x2D6F2728u, "sceSysconGetHPConnect", &vh_syscon_get_hp_connect, true);
    reg.register_handler("sceSyscon_driver", 0x3032943Au, "sceSysconGetBtPowerCtrl", &vh_syscon_get_bt_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0x011AC062u, "sceSysconBatteryGetElecAD", &vh_syscon_battery_elec_ad, true);
    reg.register_handler("sceSyscon_driver", 0x031CCDD7u, "sceSysconBatteryGetSerial", &vh_syscon_battery_serial, true);
    reg.register_handler("sceSyscon_driver", 0x05734D21u, "sceSysconIsFalling", &vh_syscon_is_falling, true);
    reg.register_handler("sceSyscon_driver", 0x0E5FA7EAu, "sceSysconGetFallingDetectTime", &vh_syscon_get_falling_time, true);
    reg.register_handler("sceSyscon_driver", 0x1083C71Du, "sceSysconGetWlanLedCtrl", &vh_syscon_get_wlan_led_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0x1C5D4229u, "sceSysconCtrlTachyonVmePower", &vh_syscon_ctrl_tachyon_vme_power, true);
    reg.register_handler("sceSyscon_driver", 0x294A7ED9u, "sceSysconGetGSensorCarib", &vh_syscon_get_gsensor_carib, true);
    reg.register_handler("sceSyscon_driver", 0x2B6BA4ABu, "sceSysconBatteryGetVoltAD", &vh_syscon_battery_volt_ad, true);
    reg.register_handler("sceSyscon_driver", 0x327A82F2u, "sceSysconCtrlAnalogXYPolling", &vh_syscon_ctrl_analog_xy, true);
    reg.register_handler("sceSyscon_driver", 0x38CBE06Eu, "sceSysconGetTachyonWDTStatus", &vh_syscon_get_tachyon_wdt, true);
    reg.register_handler("sceSyscon_driver", 0x3932315Du, "sceSysconGetTachyonAvcPowerCtrl", &vh_syscon_get_tachyon_avc_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0x39456DE1u, "sceSysconSetHRWakeupCallback", &vh_syscon_cb_hr_wakeup, true);
    reg.register_handler("sceSyscon_driver", 0x3E0C521Bu, "sceSysconSetGSensorCallback", &vh_syscon_cb_gsensor, true);
    reg.register_handler("sceSyscon_driver", 0x3E16A759u, "sceSysconBatteryGetCap", &vh_syscon_battery_cap, true);
    reg.register_handler("sceSyscon_driver", 0x3FA9F842u, "sceSysconBatteryGetStatus", &vh_syscon_battery_status, true);
    reg.register_handler("sceSyscon_driver", 0x457D8D7Cu, "sceSysconCtrlLcdPower", &vh_syscon_ctrl_lcd_power, true);
    reg.register_handler("sceSyscon_driver", 0x47C04A04u, "sceSysconGetPowerSwitch", &vh_syscon_get_power_switch, true);
    reg.register_handler("sceSyscon_driver", 0x579A30EAu, "sceSysconGetBtSwitch", &vh_syscon_get_bt_switch, true);
    reg.register_handler("sceSyscon_driver", 0x5C4C1130u, "sceSysconSetBtPowerCallback", &vh_syscon_cb_bt_power, true);
    reg.register_handler("sceSyscon_driver", 0x64257B5Cu, "sceSysconGetHddPowerCtrl", &vh_syscon_get_hdd_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0x7E3A82AFu, "sceSysconCtrlBtPower", &vh_syscon_ctrl_bt_power, true);
    reg.register_handler("sceSyscon_driver", 0x833017E5u, "sceSysconGetDvePowerCtrl", &vh_syscon_get_dve_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0x862A93DEu, "_sceSysconGetBaryonTimeStamp", &vh_syscon_get_baryon_timestamp, true);
    reg.register_handler("sceSyscon_driver", 0x88EAAB07u, "sceSysconCtrlDvePower", &vh_syscon_ctrl_dve_power, true);
    reg.register_handler("sceSyscon_driver", 0x89A2024Du, "sceSysconCtrlCharge", &vh_syscon_ctrl_charge, true);
    reg.register_handler("sceSyscon_driver", 0x8DD190A1u, "sceSysconBatteryGetIFC", &vh_syscon_battery_ifc, true);
    reg.register_handler("sceSyscon_driver", 0x8E54A128u, "sceSysconBatteryGetRCap", &vh_syscon_battery_rcap, true);
    reg.register_handler("sceSyscon_driver", 0x8F4AD2CAu, "sceSysconBatteryNop", &vh_syscon_battery_nop, true);
    reg.register_handler("sceSyscon_driver", 0x9497E906u, "sceSysconGetLcdPowerCtrl", &vh_syscon_get_lcd_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0x9E82A08Cu, "sceSysconGetTachyonVmePowerCtrl", &vh_syscon_get_tachyon_vme_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0x9F39BDC8u, "sceSysconCtrlTachyonAwPower", &vh_syscon_ctrl_tachyon_aw_power, true);
    reg.register_handler("sceSyscon_driver", 0x9FB6B045u, "sceSysconGetVideoCable", &vh_syscon_get_video_cable, true);
    reg.register_handler("sceSyscon_driver", 0xA0FA8CF7u, "sceSysconCtrlHddPower", &vh_syscon_ctrl_hdd_power, true);
    reg.register_handler("sceSyscon_driver", 0xA2DAACB4u, "sceSysconWriteGSensorReg", &vh_syscon_write_gsensor_reg, true);
    reg.register_handler("sceSyscon_driver", 0xB5FA7580u, "sceSysconGetGSensorVersion", &vh_syscon_get_gsensor_version, true);
    reg.register_handler("sceSyscon_driver", 0xC56D0B5Au, "sceSysconCtrlGSensor", &vh_syscon_ctrl_gsensor, true);
    reg.register_handler("sceSyscon_driver", 0xD06FA2C6u, "sceSysconBatteryGetTempAD", &vh_syscon_battery_temp_ad, true);
    reg.register_handler("sceSyscon_driver", 0xD1216838u, "sceSysconReadGSensorReg", &vh_syscon_read_gsensor_reg, true);
    reg.register_handler("sceSyscon_driver", 0xD2C053E7u, "sceSysconSetWlanPowerCallback", &vh_syscon_cb_wlan_power, true);
    reg.register_handler("sceSyscon_driver", 0xD38A3708u, "sceSysconGetHRPowerCtrl", &vh_syscon_get_hr_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0xD6C2FD5Fu, "sceSysconSetUmdSwitchCallback", &vh_syscon_cb_umd_switch, true);
    reg.register_handler("sceSyscon_driver", 0xDEB91FF2u, "sceSysconGetTachyonAwPowerCtrl", &vh_syscon_get_tachyon_aw_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0xE19BC2DFu, "sceSysconSetBtSwitchCallback", &vh_syscon_cb_bt_switch, true);
    reg.register_handler("sceSyscon_driver", 0xE8C20DB5u, "sceSysconGetGValue", &vh_syscon_get_g_value, true);
    reg.register_handler("sceSyscon_driver", 0xEB11E9DEu, "sceSysconGetUsbPowerCtrl", &vh_syscon_get_usb_power_ctrl, true);
    reg.register_handler("sceSyscon_driver", 0xEDD3AB8Bu, "sceSysconCtrlPower", &vh_syscon_ctrl_power, true);
    reg.register_handler("sceSyscon_driver", 0xEF31EF4Eu, "sceSysconGetHRWakeupStatus", &vh_syscon_get_hr_wakeup_status, true);
    reg.register_handler("sceSyscon_driver", 0xF0D1443Fu, "sceSysconGetPowerError", &vh_syscon_get_power_error, true);
    reg.register_handler("sceSyscon_driver", 0xF33E1B14u, "sceSysconGetWakeUpFactor", &vh_syscon_get_wakeup_factor, true);
    reg.register_handler("sceSyscon_driver", 0xF87A1D11u, "sceSysconBatteryGetChargeTime", &vh_syscon_battery_charge_time, true);
    reg.register_handler("sceSyscon_driver", 0xF8F6E1F4u, "sceSysconBatteryGetTotalElec", &vh_syscon_battery_total_elec, true);

    // SysMemForKernel - wave 2 (11 stateful handlers)
    reg.register_handler("SysMemForKernel", 0x1ECAB5C4u, "sceKernelDeleteUIDtype", &vh_sysmem_delete_uid_type, true);
    reg.register_handler("SysMemForKernel", 0x9F205D3Eu, "sceKernelGetUIDtype", &vh_sysmem_get_uid_type, true);
    reg.register_handler("SysMemForKernel", 0x7DDA0E01u, "sceKernelHoldUID", &vh_sysmem_hold_uid, true);
    reg.register_handler("SysMemForKernel", 0xB0CA8A4Eu, "sceKernelReleaseUID", &vh_sysmem_release_uid, true);
    reg.register_handler("SysMemForKernel", 0xE13DDC87u, "sceKernelIsHold", &vh_sysmem_is_hold, true);
    reg.register_handler("SysMemForKernel", 0xE3F9C38Eu, "sceKernelSearchUIDbyName", &vh_sysmem_search_uid_by_name, true);
    reg.register_handler("SysMemForKernel", 0x45332D44u, "sceKernelSysMemTotalFreeMemSize", &vh_sysmem_total_free, true);
    reg.register_handler("SysMemForKernel", 0x6E4F9F62u, "sceKernelGetCompilerVersion", &vh_sysmem_get_compiler_version, true);
    reg.register_handler("SysMemForKernel", 0x476F687Au, "sceKernelSetCompilerVersion", &vh_sysmem_set_compiler_version, true);
    reg.register_handler("SysMemForKernel", 0xC4D3A378u, "sceKernelGetAWeDramSaveSize", &vh_sysmem_get_awe_dram_size, true);
    reg.register_handler("SysMemForKernel", 0xE73FBC0Bu, "sceKernelRebootKernel", &vh_sysmem_reboot_kernel, true);

    // InterruptManagerForKernel - wave 2 (7 stateful handlers)
    reg.register_handler("InterruptManagerForKernel", 0xB941600Eu, "sceKernelSetIntrLevel", &vh_intr_set_level, true);
    reg.register_handler("InterruptManagerForKernel", 0xCD36EB65u, "sceKernelGetUserIntrStack", &vh_intr_get_user_stack, true);
    reg.register_handler("InterruptManagerForKernel", 0x14D4C61Au, "sceKernelRegisterSystemCallTable", &vh_intr_register_syscall_table, true);
    reg.register_handler("InterruptManagerForKernel", 0xA1B88367u, "sceKernelSetUserModeIntrHanlerAcceptable", &vh_intr_set_usermode_acceptable, true);
    reg.register_handler("InterruptManagerForKernel", 0xAB1FC793u, "sceKernelSetIntrLogging", &vh_intr_set_logging, true);
    reg.register_handler("InterruptManagerForKernel", 0xA4C1C627u, "sceKernelClearIntrLogging", &vh_intr_clear_logging, true);
    reg.register_handler("InterruptManagerForKernel", 0xF2F1E983u, "sceKernelIsInterruptOccurred", &vh_intr_is_occurred, true);
    // Promoted from the trace-catalog pending block (named import, uofw-verified
    // semantics): sceKernelIsSubInterruptOccured, kernel NID 0x4351DD4E.
    reg.register_handler("InterruptManagerForKernel", 0x4351DD4Eu, "sceKernelIsSubInterruptOccured", &vh_intr_is_sub_occurred, true);

    // sceDdr_driver - wave 2 (3 stateful handlers)
    reg.register_handler("sceDdr_driver", 0x00E36648u, "sceDdrGetPowerDownCounter", &vh_ddr_get_power_down_counter, true);
    reg.register_handler("sceDdr_driver", 0xE0A39D3Eu, "sceDdrSetPowerDownCounter", &vh_ddr_set_power_down_counter, true);
    reg.register_handler("sceDdr_driver", 0xCF07B9E2u, "sceDdrChangePllClock", &vh_ddr_change_pll_clock, true);

    // sceI2c_driver - wave 2 (7 stateful handlers)
    reg.register_handler("sceI2c_driver", 0x62C7E1E4u, "sceI2cSetClock", &vh_i2c_set_clock, true);
    reg.register_handler("sceI2c_driver", 0x8CBD8CCFu, "sceI2cMasterTransmit", &vh_i2c_master_transmit, true);
    reg.register_handler("sceI2c_driver", 0x47BDEAAAu, "sceI2cMasterTransmitReceive", &vh_i2c_master_transmit_receive, true);
    reg.register_handler("sceI2c_driver", 0x4020DC7Eu, "sceI2cSetPollingMode", &vh_i2c_set_polling_mode, true);
    reg.register_handler("sceI2c_driver", 0x49B159DEu, "sceI2cMasterReceive", &vh_i2c_master_receive, true);
    reg.register_handler("sceI2c_driver", 0xD35FC17Du, "sceI2cReset", &vh_i2c_reset, true);
    reg.register_handler("sceI2c_driver", 0xDBE12CEDu, "sceI2cSetDebugHandlers", &vh_i2c_set_debug_handlers, true);

    // sceMeMemory_driver - wave 2 (3 stateful handlers)
    reg.register_handler("sceMeMemory_driver", 0x92D3BAA1u, "sceMeMalloc", &vh_me_malloc, true);
    reg.register_handler("sceMeMemory_driver", 0xC4EDA9F4u, "sceMeCalloc", &vh_me_calloc, true);
    reg.register_handler("sceMeMemory_driver", 0x6ED69327u, "sceMeFree", &vh_me_free, true);

    // sceMeCore_driver - wave 2 (1 stateful handlers)
    reg.register_handler("sceMeCore_driver", 0x5DFF5C50u, "sceMeBootStart", &vh_me_boot_start, true);

    // sceUmd - wave 2 (2 stateful handlers)
    reg.register_handler("sceUmd", 0x6EDF57F1u, "sceUmdClearDriveStatus", &vh_umd_clear_drive_status, true);
    reg.register_handler("sceUmd", 0xA55109DDu, "sceUmdGetDetectUMDCallBackId", &vh_umd_get_detect_cb_id, true);

    // SysMemForKernel - wave 3 (19 stateful handlers)
    reg.register_handler("SysMemForKernel", 0xE860BE8Fu, "sceKernelQueryMemoryBlockInfo", &vh_sysmem_query_block_info, true);
    reg.register_handler("SysMemForKernel", 0xFAF29F34u, "sceKernelQueryMemoryInfo", &vh_sysmem_query_block_info, true);
    reg.register_handler("SysMemForKernel", 0xC4EEAF20u, "sceKernelQueryMemoryPartitionInfo", &vh_sysmem_query_partition_info, true);
    reg.register_handler("SysMemForKernel", 0xFB5BEB66u, "sceKernelResizeMemoryBlock", &vh_sysmem_resize_block, true);
    reg.register_handler("SysMemForKernel", 0xF7E78B33u, "sceKernelSeparateMemoryBlock", &vh_sysmem_separate_block, true);
    reg.register_handler("SysMemForKernel", 0x1AB50974u, "sceKernelJointMemoryBlock", &vh_sysmem_joint_block, true);
    reg.register_handler("SysMemForKernel", 0x57FA5AF4u, "sceKernelGetSysMemoryInfo", &vh_sysmem_get_sys_memory_info, true);
    reg.register_handler("SysMemForKernel", 0x79BD1975u, "sceKernelQueryHeapInfo", &vh_sysmem_query_heap_info, true);
    reg.register_handler("SysMemForKernel", 0x476B244Fu, "sceKernelQueryLowheapInfo", &vh_sysmem_query_heap_info, true);
    reg.register_handler("SysMemForKernel", 0xF5228C40u, "sceKernelGetSysmemIdList", &vh_sysmem_get_sysmem_id_list, true);
    reg.register_handler("SysMemForKernel", 0x982A4779u, "sceKernelSetDNAS", &vh_sysmem_set_dnas, true);
    reg.register_handler("SysMemForKernel", 0xBFD53FB7u, "sceKernelGetDNAS", &vh_sysmem_get_dnas, true);
    reg.register_handler("SysMemForKernel", 0x3E384043u, "sceKernelPrintUidListAll", &vh_sysmem_noop_ok, true);
    reg.register_handler("SysMemForKernel", 0xEA1CABF1u, "sceKernelFillFreeBlock", &vh_sysmem_noop_ok, true);
    reg.register_handler("SysMemForKernel", 0x1A726C89u, "sceKernelSetGprofFunction", &vh_sysmem_set_gprof_fn, true);
    reg.register_handler("SysMemForKernel", 0xE7A3F4D5u, "sceKernelCallGprofFunction", &vh_sysmem_noop_ok, true);
    reg.register_handler("SysMemForKernel", 0xFD15D334u, "sceKernelSetGcovFunction", &vh_sysmem_set_gcov_fn, true);
    reg.register_handler("SysMemForKernel", 0x5FE712E9u, "sceKernelCallGcovFunction", &vh_sysmem_noop_ok, true);
    reg.register_handler("SysMemForKernel", 0x310802A9u, "sceKernelRegisterGetIdFunc", &vh_sysmem_register_get_id_fn, true);

    // IoFileMgrForKernel - wave 3 (3 stateful handlers)
    reg.register_handler("IoFileMgrForKernel", 0x22F15793u, "sceIoAddHook", &vh_io_add_hook, true);
    reg.register_handler("IoFileMgrForKernel", 0x2B6A9B21u, "sceIoValidateFd", &vh_io_validate_fd, true);
    reg.register_handler("IoFileMgrForKernel", 0x76DA16E3u, "sceIoTerminateFd", &vh_io_terminate_fd, true);

    // sceUmd - wave 3 (2 stateful handlers)
    reg.register_handler("sceUmd", 0x060E934Du, "sceUmdSetDetectUMDCallBackId", &vh_umd_set_detect_cb_id, true);
    reg.register_handler("sceUmd", 0xD2214D75u, "sceUmdGetUserEventFlagId", &vh_umd_get_event_flag_id, true);

    // SysMemForKernel - wave 4 (13 stateful handlers)
    reg.register_handler("SysMemForKernel", 0xEF29061Cu, "sceKernelGetGameInfo", &vh_sysmem_get_game_info, true);
    reg.register_handler("SysMemForKernel", 0xB9B7281Au, "sceKernelCopyGameInfo", &vh_sysmem_copy_game_info, true);
    reg.register_handler("SysMemForKernel", 0x43E0A861u, "sceKernelGetQTGP3", &vh_sysmem_get_qtgp3, true);
    reg.register_handler("SysMemForKernel", 0x474CA24Fu, "sceKernelGetQTGP2", &vh_sysmem_get_qtgp2, true);
    reg.register_handler("SysMemForKernel", 0x9E5B1ACBu, "sceKernelSetQTGP2", &vh_sysmem_set_qtgp2, true);
    reg.register_handler("SysMemForKernel", 0xFC639A2Bu, "sceKernelSetQTGP3", &vh_sysmem_set_qtgp3, true);
    reg.register_handler("SysMemForKernel", 0xB4F00CB5u, "sceKernelGetCompiledSdkVersion", &vh_sysmem_get_compiled_sdk_version, true);
    reg.register_handler("SysMemForKernel", 0xD0C1460Du, "sceKernelGetId", &vh_sysmem_get_id, true);
    reg.register_handler("SysMemForKernel", 0xF12A62F7u, "sceKernelGetBlockHeadAddr", &vh_sysmem_get_block_head_addr, true);
    reg.register_handler("SysMemForKernel", 0x13F4A0DEu, "sceKernelPartitionMaxFreeMemSize", &vh_sysmem_partition_max_free, true);
    reg.register_handler("SysMemForKernel", 0x8AE776AFu, "sceKernelMemset", &vh_sysmem_memset, true);
    reg.register_handler("SysMemForKernel", 0xC90B0992u, "sceKernelGetUIDcontrolBlock", &vh_sysmem_get_uid_control_block, true);
    reg.register_handler("SysMemForKernel", 0x44BDF332u, "sceKernelGetUIDcontrolBlockWithType", &vh_sysmem_get_uid_control_block_with_type, true);

    // InterruptManagerForKernel - wave 4 (2 stateful handlers)
    reg.register_handler("InterruptManagerForKernel", 0xDBD52A5Du, "RegisterSubIntrruptMonitor", &vh_intr_register_monitor, true);
    reg.register_handler("InterruptManagerForKernel", 0x19596CD3u, "ReleaseSubIntrruptMonitor", &vh_intr_release_monitor, true);

    // sceMePower_driver / sceMeWrapper_driver - wave 4 (9 stateful handlers)
    reg.register_handler("sceMePower_driver", 0x0DEFA6A5u, "sceMePowerSelectAvcClock", &vh_me_power_select_avc_clock, true);
    reg.register_handler("sceMePower_driver", 0xB37562AAu, "sceMePowerControlAvcPower", &vh_me_power_ctrl_avc_power, true);
    reg.register_handler("sceMeWrapper_driver", 0x0DEFA6A5u, "sceMePowerSelectAvcClock", &vh_me_power_select_avc_clock, true);
    reg.register_handler("sceMeWrapper_driver", 0xB37562AAu, "sceMePowerControlAvcPower", &vh_me_power_ctrl_avc_power, true);
    reg.register_handler("sceMeWrapper_driver", 0x24317CD0u, "sceMeWrapperInit", &vh_me_wrapper_init, true);
    reg.register_handler("sceMeWrapper_driver", 0x5F6BF6DFu, "sceMeWrapperEnd", &vh_me_wrapper_end, true);
    reg.register_handler("sceMeWrapper_driver", 0x92D3BAA1u, "sceMeMalloc", &vh_me_malloc, true);
    reg.register_handler("sceMeWrapper_driver", 0xC4EDA9F4u, "sceMeCalloc", &vh_me_calloc, true);
    reg.register_handler("sceMeWrapper_driver", 0x6ED69327u, "sceMeFree", &vh_me_free, true);

    // scePower_driver / sceGe_driver / IoFileMgrForKernel - wave 4
    reg.register_handler("sceGe_driver", 0x7D662DF2u, "sceGeEdramGetAddr", &vh_ge_edram_get_addr, true);
    reg.register_handler("IoFileMgrForKernel", 0xDCCD6185u, "sceIoGetUID", &vh_io_get_uid, true);

    // sceUmd - wave 4 (4 stateful handlers)
    reg.register_handler("sceUmd", 0xA9B5B972u, "sceUmdCheckMedium", &vh_umd_check_medium, true);
    reg.register_handler("sceUmd", 0xBA3D2A5Fu, "sceUmdGetDiscInfo", &vh_umd_get_disc_info, true);
    reg.register_handler("sceUmd", 0x0B14CE61u, "sceUmdReplacePermit", &vh_umd_replace_permit, true);
    reg.register_handler("sceUmd", 0x4F017CDEu, "sceUmdReplaceProhibit", &vh_umd_replace_prohibit, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("SysMemForKernel", 0x4621A9CCu, "sceKernelAllocPartitionMemory",
                         &vh_sysmem_alloc_part, true);
    reg.register_handler("SysMemForKernel", 0xE5E18A99u, "sceKernelAllocPartitionMemory",
                         &vh_sysmem_alloc_part, true);
    reg.register_handler("SysMemForKernel", 0x52B54B93u, "sceKernelGetBlockHeadAddr",
                         &vh_sysmem_get_block_head_addr, true);
    reg.register_handler("SysMemForKernel", 0xFEB5C72Bu, "sceKernelGetBlockHeadAddr",
                         &vh_sysmem_get_block_head_addr, true);
    reg.register_handler("SysMemForKernel", 0xA25BF7A1u, "sceKernelPartitionMaxFreeMemSize",
                         &vh_sysmem_partition_max_free, true);
    reg.register_handler("SysMemForKernel", 0xE10F21CFu, "sceKernelPartitionMaxFreeMemSize",
                         &vh_sysmem_partition_max_free, true);
    reg.register_handler("SysMemForKernel", 0x35588461u, "sceKernelPartitionTotalFreeMemSize",
                         &vh_sysmem_total_free, true);
    reg.register_handler("SysMemForKernel", 0x7BE9653Eu, "sceKernelPartitionTotalFreeMemSize",
                         &vh_sysmem_total_free, true);
}

} // namespace anypsp::prx
