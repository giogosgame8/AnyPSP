#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/scePeripheral/sce_peripheral.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

void run_driver_export_tests() {
    using namespace anypsp;
    nid::NidRegistry nids;
    prx::register_all_prx_modules(nids);
    GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    constexpr uint32_t buf = 0x08900000;
    auto call = [&](const char* lib, uint32_t id, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
                    uint32_t d = 0) {
        const auto* entry = nids.lookup(lib, id);
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        if (!entry || !entry->handler)
            return 0xffffffffu;
        ctx.r[4] = a;
        ctx.r[5] = b;
        ctx.r[6] = c;
        ctx.r[7] = d;
        ctx.r[2] = 0xdeadbeefu;
        entry->handler(&ctx);
        return ctx.r[2];
    };

    // Exercise different firmware IDs against the same underlying device.
    constexpr auto power = "scePower_driver";
    const auto bus = call(power, 0x5DCA9C95u);
    EXPECT_EQ(call(power, 0xBEA1E507u, 111), 0u);
    EXPECT_EQ(call(power, 0xBF5BA7FCu), 111u);
    call(power, 0xCC998F67u);
    EXPECT_EQ(ctx.f[0], 111.0f);
    call(power, 0xC5371DADu, bus);
    EXPECT_EQ(call(power, 0x12FFFD34u, 0, buf, buf + 4), 0u);
    EXPECT_EQ(mem.read_u32(buf), 0x08400000u);
    EXPECT_EQ(mem.read_u32(buf + 4), 0x00400000u);
    EXPECT_EQ(call(power, 0x37DB9C37u), 0x802B0200u);
    EXPECT_EQ(call(power, 0x189269CEu), 0u);
    call(power, 0x21361196u, 3); // the idle timers up to this one go off
    EXPECT_EQ(call(power, 0x21361196u, 3), 0u);
    EXPECT_EQ(call(power, 0x775EBCF8u, 8), 0x80000102u); // there are eight
    EXPECT_EQ(call(power, 0x25C15BDDu), 0u);
    EXPECT_EQ(call(power, 0x6C4F9920u), 0u);
    EXPECT_EQ(call(power, 0x2638EF48u), 0u);
    EXPECT_EQ(call(power, 0x9377FDEEu), 1u);
    EXPECT_EQ(call(power, 0x5D311801u), 0u);
    EXPECT_EQ(call("scePower", 0x2B51FE2Fu), 0u);

    constexpr auto impose = "sceImpose_driver";
    prx::BatteryState battery;
    battery.remaining_mah = 60;
    battery.online = false;
    battery.milliamps = -200;
    prx::set_battery_state(battery);
    EXPECT_EQ(call(power, 0x2CBFA597u), 5u);
    EXPECT_EQ(call(power, 0x7658EE77u, buf), 0u);
    EXPECT_EQ(mem.read_u32(buf), static_cast<uint32_t>(-200));
    EXPECT_EQ(call(power, 0x279492B3u), 1u);
    EXPECT_EQ(call(power, 0xF36E1F37u), 1u);
    battery.online = battery.charging = true;
    battery.remaining_mah = 600;
    prx::set_battery_state(battery);
    EXPECT_EQ(call(power, 0x27B07A6Bu), 1u);
    EXPECT_EQ(call(power, 0x48CF237Cu), 0u);
    EXPECT_EQ(call(impose, 0x2FA77627u, buf, buf + 4), 0u);
    EXPECT_EQ(mem.read_u32(buf), 1u);
    EXPECT_EQ(mem.read_u32(buf + 4), 2u);
    battery.present = false;
    prx::set_battery_state(battery);
    EXPECT_EQ(call(power, 0x81DCA5A5u), 0u);
    EXPECT_EQ(call(power, 0xE5F8596Eu), 0x802B0100u); // no battery
    prx::set_battery_state({});

    EXPECT_EQ(call(impose, 0x01EF0650u, 7), 0u);
    EXPECT_EQ(call(impose, 0x6886A3B9u), 7u);
    EXPECT_EQ(call(impose, 0x013C56B8u, 1), 0u);
    EXPECT_EQ(call(impose, 0x6C41D4D6u), 1u);
    EXPECT_EQ(call(impose, 0x475FE7CAu, 3, 0), 0u);
    EXPECT_EQ(call(impose, 0x7C972622u, buf, buf + 4), 0u);
    EXPECT_EQ(mem.read_u32(buf), 3u);
    EXPECT_EQ(mem.read_u32(buf + 4), 0u);
    EXPECT_TRUE(call(impose, 0x257ECCE2u) & 0x80u);
    EXPECT_EQ(call(impose, 0x55864BD7u), 0u);

    constexpr auto display = "sceDisplay_driver";
    EXPECT_EQ(call(display, 0x090EA0E9u), 0u);
    EXPECT_EQ(call(display, 0x181BD8B4u), 0u);
    EXPECT_EQ(call(display, 0x117C3E2Cu), 0u);
    EXPECT_EQ(call(display, 0xBE113A99u), 1u);
    EXPECT_EQ(call(display, 0x3EBB7138u, 65), 0u);
    EXPECT_EQ(call(display, 0x1A1A282Fu, buf), 0u);
    EXPECT_EQ(mem.read_u32(buf), 65u);
    EXPECT_EQ(call(display, 0x041D4C9Eu, 0x04000000u, 512, 3), 0u);
    EXPECT_EQ(call(display, 0x64EE9BF2u, buf, buf + 4, buf + 8), 0u);
    EXPECT_EQ(mem.read_u32(buf), 0x04000000u);
    EXPECT_EQ(mem.read_u32(buf + 4), 512u);
    EXPECT_EQ(mem.read_u32(buf + 8), 3u);
    EXPECT_TRUE(call(display, 0x1C6135B2u) < 286u);
    const auto frames = call(display, 0x21F912F4u);
    EXPECT_EQ(call(display, 0x2B4FF881u), 0u);
    EXPECT_EQ(call(display, 0x34E00E94u), frames + 1);
    // "Adjust" sets the count (pspautotests display/hcount), which then goes on by a line
    // every 58 us.
    EXPECT_EQ(call(display, 0x575B0CC5u, 100000), 0u);
    const auto lines = call(display, 0xD9E92E8Bu);
    EXPECT_TRUE(lines >= 100000u && lines < 110000u);
    EXPECT_EQ(call(display, 0x2F4E7DF1u, static_cast<uint32_t>(-7)), 0x800001feu);
    EXPECT_TRUE(call(display, 0x55ABAE06u) >= lines);

    constexpr auto remote = "sceHprm_driver";
    prx::set_remote_sample({true, true, true, 2, 0x10});
    EXPECT_EQ(call(remote, 0xFA4A25A7u), 1u);
    EXPECT_EQ(call(remote, 0xAD158331u), 1u);
    EXPECT_EQ(call(remote, 0xEFCFD0C5u), 1u);
    EXPECT_EQ(call(remote, 0xB2BEADB8u), 2u);
    EXPECT_EQ(call(remote, 0x2F17A548u, 0x10), 0u);
    EXPECT_EQ(call(remote, 0xD3F17366u), 0x10u);
    EXPECT_EQ(call(remote, 0x1F64B227u, buf), 0u);
    EXPECT_EQ(mem.read_u32(buf), 0x10u);
    prx::set_remote_sample({});
    EXPECT_EQ(call(remote, 0xE9B776BEu, 0xffffffffu), 0x80000103u);
    EXPECT_EQ(call(remote, 0x370C1FC7u, buf), 0u);
    EXPECT_EQ(mem.read_u32(buf), 0x10u);
    EXPECT_EQ(mem.read_u32(buf + 4), 0x10u);
    EXPECT_EQ(call(remote, 0x00CFE490u, buf), 0u);
    EXPECT_EQ(mem.read_u32(buf), 0u);
    EXPECT_EQ(mem.read_u32(buf + 4), 0u);
    EXPECT_EQ(call(remote, 0xC00DE13Fu), 0u);
    EXPECT_EQ(call(remote, 0xD3F17366u), 0u);

    prx::set_ctrl_state(prx::PSP_CTRL_CROSS);
    EXPECT_EQ(call("sceCtrl_driver", 0x18654FC0u, buf, 1), 1u);
    EXPECT_EQ(mem.read_u32(buf + 4), prx::PSP_CTRL_CROSS);
    EXPECT_EQ(call("sceCtrl_driver", 0x4DE537E9u, buf, 1), 1u);
    EXPECT_EQ(mem.read_u32(buf + 4), ~prx::PSP_CTRL_CROSS);
    EXPECT_EQ(call("sceCtrl_driver", 0x4870C6AFu, buf, 65), 0x80000104u);
    prx::set_ctrl_state(0);
    const auto user = [&](const char* library, const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        return call(library, anypsp::nid::compute_nid(name), a, b, c);
    };
    EXPECT_EQ(user("sceCtrl", "sceCtrlSetSamplingMode", 2), 0x80000107u);
    EXPECT_EQ(user("sceCtrl", "sceCtrlSetSamplingCycle", 5554), 0x800001feu);
    EXPECT_EQ(user("sceCtrl", "sceCtrlSetIdleCancelThreshold", 128, 0xffffffffu), 0u);
    EXPECT_EQ(user("sceCtrl", "sceCtrlSetIdleCancelThreshold", 0, 129), 0x800001feu);
    EXPECT_EQ(user("sceCtrl", "sceCtrlGetIdleCancelThreshold", buf, buf + 4), 0u);
    EXPECT_EQ(mem.read_u32(buf), 128u);
    EXPECT_EQ(mem.read_u32(buf + 4), 0xffffffffu);
    EXPECT_EQ(user("sceCtrl", "sceCtrlGetIdleCancelThreshold", 0xdeadbeefu), 0x80000023u);

    // Clocks: the CPU runs at a multiple of 1/511 of the PLL, the bus at half of the PLL
    // (pspautotests power/freq).
    EXPECT_EQ(user("scePower", "scePowerSetCpuClockFrequency", 223), 0x800001feu);
    EXPECT_EQ(user("scePower", "scePowerSetCpuClockFrequency", 166), 0u);
    EXPECT_EQ(user("scePower", "scePowerGetCpuClockFrequency"), 165u);
    EXPECT_EQ(user("scePower", "scePowerSetClockFrequency", 18, 18, 9), 0x800001feu);
    EXPECT_EQ(user("scePower", "scePowerSetClockFrequency", 333, 333, 166), 0u);
    EXPECT_EQ(user("scePower", "scePowerGetCpuClockFrequencyInt"), 333u);
    EXPECT_EQ(user("scePower", "scePowerGetBusClockFrequencyInt"), 166u);
    EXPECT_EQ(user("scePower", "scePowerSetClockFrequency", 222, 222, 111), 0u);
    EXPECT_EQ(user("scePower", "scePowerGetPllClockFrequencyInt"), 222u);
    // The same under the names of later SDKs (uOFW clockFrequency.c).
    for (const uint32_t nid : {0xA4E93389u, 0x545A7F3Cu, 0xEBD177D6u, 0x469989ADu}) {
        for (const char* library : {"scePower", "scePower_driver"}) {
            EXPECT_EQ(call(library, nid, 334, 333, 166), 0x800001feu);
            EXPECT_EQ(call(library, nid, 333, 333, 166), 0u);
            EXPECT_EQ(user("scePower", "scePowerGetCpuClockFrequencyInt"), 333u);
            EXPECT_EQ(call(library, nid, 222, 222, 111), 0u);
            EXPECT_EQ(user("scePower", "scePowerGetCpuClockFrequencyInt"), 222u);
        }
    }
    // Limits in mAh, for a battery of 1800 mAh. The temperature is gone since firmware 1.50.
    EXPECT_EQ(user("scePower", "scePowerGetLowBatteryCapacity"), 216u);
    EXPECT_EQ(user("scePower", "scePowerGetForceSuspendCapacity"), 72u);
    EXPECT_EQ(user("scePower", "scePowerGetInnerTemp", buf), 0x802B0010u);

    // scePower and sceSuspend share the lock on the volatile memory.
    EXPECT_EQ(user("sceSuspendForUser", "sceKernelVolatileMemLock", 1, buf, buf + 4), 0x80000107u);
    EXPECT_EQ(user("sceSuspendForUser", "sceKernelVolatileMemTryLock", 0, buf, buf + 4), 0u);
    EXPECT_EQ(mem.read_u32(buf), 0x08400000u);
    EXPECT_EQ(user("scePower", "scePowerVolatileMemTryLock", 0), 0x802b0200u);
    EXPECT_EQ(user("sceSuspendForUser", "sceKernelVolatileMemUnlock", 1), 0x80000107u);
    EXPECT_EQ(user("sceSuspendForUser", "sceKernelVolatileMemUnlock", 0), 0u);
    EXPECT_EQ(user("scePower", "scePowerVolatileMemUnlock", 0), 0x800201aeu);
    EXPECT_EQ(user("sceSuspendForUser", "sceKernelPowerLock", 1), 0x80000107u);
    EXPECT_EQ(user("sceSuspendForUser", "sceKernelPowerUnlock", 0), 0u);
    EXPECT_EQ(user("scePower", "scePowerRegisterCallback", 0, 0), 0x80000100u);
    EXPECT_EQ(user("scePower", "scePowerRegisterCallback", 31, 0), 0x80000023u);
    EXPECT_EQ(user("scePower", "scePowerUnregisterCallback", 32), 0x80000102u);
    EXPECT_EQ(user("scePower", "scePowerUnregisterCallback", 8), 0x80000025u);

    EXPECT_EQ(user("sceDmac", "sceDmacMemcpy", 0, 0, 0), 0x80000104u);
    EXPECT_EQ(user("sceDmac", "sceDmacMemcpy", 0, 0, 4), 0x80000103u);
    mem.write_u32(buf, 0x12345678u);
    EXPECT_EQ(user("sceDmac", "sceDmacTryMemcpy", buf + 8, buf, 4), 0u);
    EXPECT_EQ(mem.read_u32(buf + 8), 0x12345678u);

    EXPECT_EQ(call("sceAudio_driver", 0x250F4101u), 0x80260008u);
    EXPECT_EQ(call("sceAudio", 0x01562BA3u, 1024), 0u);
    EXPECT_EQ(call("sceAudio_driver", 0xF4F443A2u), 0u);
    EXPECT_EQ(call("sceAudio", 0x43196845u), 0u);
    EXPECT_EQ(call("sceRtc_driver", 0xBB63A22Du), 1000000u);
    mem.write_u32(buf, 123);
    mem.write_u32(buf + 4, 0);
    EXPECT_EQ(call("sceRtc_driver", 0x89FA4262u, buf + 8, buf, 2), 0u);
    EXPECT_EQ(mem.read_u32(buf + 8), 2000123u);
    EXPECT_EQ(call("sceRtc_driver", 0xC3143D3Bu, buf + 16, buf + 8), 0u);
    EXPECT_EQ(mem.read_u16(buf + 26), 2u);
    EXPECT_EQ(mem.read_u32(buf + 28), 123u);

    constexpr auto kernel = "SysMemForKernel";
    const auto free = call(kernel, 0x35588461u, 2);
    EXPECT_EQ(call(kernel, 0x4621A9CCu, 2, 0, 0, 0xffffff00u), 0x800200D9u);
    EXPECT_EQ(call(kernel, 0xA25BF7A1u, 2), free);
    const auto uid = call(kernel, 0xE5E18A99u, 2, 0, 0, 17);
    EXPECT_TRUE(uid > 0 && uid < 0x80000000u);
    EXPECT_TRUE(call(kernel, 0x52B54B93u, uid) != 0);
    EXPECT_EQ(call(kernel, 0x7BE9653Eu, 2), free - 0x100u);
    EXPECT_EQ(call(kernel, 0xFE9BC18Bu), 0x06060110u);
}
