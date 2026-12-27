#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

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

// ---------------------------------------------------------------------------
// SysMemForKernel: UID objects, UID types, partition heap, system status.
// ---------------------------------------------------------------------------
struct UidObject {
    std::string name;
    int32_t type = 0;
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
uint32_t g_allow_replace_umd = 0;
bool g_reboot_kernel = false;
uint32_t g_ddr_protection = 0;
uint32_t g_rng_state = 0x13579BDFu;

constexpr uint32_t kErrNotFound = 0x800200D8u;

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
    const uint32_t sz = (ctx->r[7] + 15u) & ~15u;
    if (sz == 0 || g_mem_cursor + sz > 0x09E00000u) {
        ctx->r[2] = 0x800200D9u;
        return;
    }
    const int32_t uid = g_next_block_uid++;
    g_mem_blocks[uid] = MemBlock{g_mem_cursor, sz, ctx->r[4], ctx->r[6]};
    g_mem_cursor += sz;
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
void vh_sysmem_get_allow_replace_umd(CpuContext* ctx) { ctx->r[2] = g_allow_replace_umd; }
void vh_sysmem_set_allow_replace_umd(CpuContext* ctx) { vh_store(ctx, g_allow_replace_umd); }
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
}

} // namespace anypsp::prx
