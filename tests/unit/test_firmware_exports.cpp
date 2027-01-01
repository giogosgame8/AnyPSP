#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

namespace {
struct Fixture {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    Fixture() {
        anypsp::prx::register_all_prx_modules(nids);
        ctx.mem = &mem;
    }

    uint32_t call(const char* lib, uint32_t id, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
                  uint32_t d = 0, uint32_t e = 0) {
        auto entry = nids.lookup(lib, id);
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        if (!entry || !entry->handler)
            return 0xffffffffu;
        ctx.r[2] = 0xdeadbeefu;
        ctx.r[4] = a;
        ctx.r[5] = b;
        ctx.r[6] = c;
        ctx.r[7] = d;
        ctx.r[8] = e;
        entry->handler(&ctx);
        return ctx.r[2];
    }
};
constexpr uint32_t p = 0x08900000u;
void registry_tests(Fixture& f) {
    auto& m = f.mem;
    constexpr auto cat = p + 32, name = p + 96, data = p + 128;
    m.write_block(cat, "/CONFIG", 8);
    m.write_block(name, "level", 6);
    EXPECT_EQ(f.call("sceReg_driver", 0xDBA46704u, 0, 1, p), 0u);
    auto h = m.read_u32(p);
    // Opening a folder does not make it, adding an entry of that kind to another one does.
    EXPECT_EQ(f.call("sceReg_driver", 0x4F471457u, h, cat, 2, p + 4), 0u);
    m.write_block(name, "TEST", 5);
    EXPECT_EQ(f.call("sceReg_driver", 0x3B6CA1E6u, m.read_u32(p + 4), name, 1, 0), 0u);
    m.write_block(name, "level", 6);
    m.write_block(cat, "/CONFIG/TEST", 13);
    EXPECT_EQ(f.call("sceReg_driver", 0x4F471457u, h, cat, 2, p + 4), 0u);
    auto c = m.read_u32(p + 4);
    EXPECT_EQ(f.call("sceReg_driver", 0x3B6CA1E6u, c, name, 2, 4), 0u);
    EXPECT_TRUE(f.call("sceReg_driver", 0x3B6CA1E6u, c, name, 2, 4) != 0);
    m.write_u32(data, 42);
    EXPECT_EQ(f.call("sceReg_driver", 0x49C70163u, c, name, data, 4), 0u);
    // A rejected integer write must preserve the previous value.
    m.write_u32(data, 99);
    EXPECT_TRUE(f.call("sceReg_driver", 0x49C70163u, c, name, data, 3) != 0);
    EXPECT_EQ(f.call("sceReg_driver", 0x38415B9Fu, c, name, data, 4), 0u);
    EXPECT_EQ(m.read_u32(data), 42u);
    EXPECT_EQ(f.call("sceReg_driver", 0x9980519Fu, c, name, p + 8, p + 12, p + 16), 0u);
    const auto key = m.read_u32(p + 8);
    EXPECT_EQ(m.read_u32(p + 12), 2u);
    EXPECT_EQ(m.read_u32(p + 16), 4u);
    EXPECT_EQ(f.call("sceReg_driver", 0xD323FC94u, c, p + 20), 0u);
    EXPECT_EQ(m.read_u32(p + 20), 1u);
    m.write_u8(data + 27, 0xfe);
    EXPECT_EQ(f.call("sceReg_driver", 0xBAE3371Au, c, data, 1), 0u);
    EXPECT_EQ(m.read_cstr(data), std::string("level"));
    EXPECT_EQ(m.read_u8(data + 27), 0xfeu);
    EXPECT_TRUE(f.call("sceReg_driver", 0xF4A3E396u, c, key, data, 3) != 0);
    EXPECT_EQ(m.read_u8(data), static_cast<uint8_t>('l'));
    EXPECT_EQ(f.call("sceReg_driver", 0xF4A3E396u, c, key, data, 4), 0u);
    EXPECT_EQ(m.read_u32(data), 42u);
    EXPECT_EQ(f.call("sceReg_driver", 0xFC742751u, c), 0u);
    EXPECT_TRUE(f.call("sceReg_driver", 0xF4A3E396u, c, key, data, 4) != 0);
    EXPECT_EQ(f.call("sceReg_driver", 0x178B7336u, h, cat, 1, p + 4), 0u);
    c = m.read_u32(p + 4);
    m.write_u32(data, 0);
    EXPECT_EQ(f.call("sceReg_driver", 0x38415B9Fu, c, name, data, 4), 0u);
    EXPECT_EQ(m.read_u32(data), 42u);
    {
        anypsp::GuestMemory other;
        f.ctx.mem = &other;
        EXPECT_TRUE(f.call("sceReg_driver", 0xD323FC94u, c, p) != 0);
        f.ctx.mem = &m;
    }
    EXPECT_EQ(f.call("sceReg_driver", 0x405D36C3u, c, name), 0u);
    EXPECT_TRUE(f.call("sceReg_driver", 0x38415B9Fu, c, name, data, 4) != 0);
    EXPECT_EQ(f.call("sceReg_driver", 0x61DB9D06u, h, cat), 0u);
    EXPECT_TRUE(f.call("sceReg_driver", 0xD323FC94u, c, p) != 0);
    EXPECT_EQ(f.call("sceReg_driver", 0x49D77D65u, h), 0u);
    EXPECT_TRUE(f.call("sceReg_driver", 0x4F471457u, h, cat, 2, p + 4) != 0);
}

void library_tests(Fixture& f) {
    auto& m = f.mem;
    auto x = f.call("scePaf", 0xB9DDDCC8u, 32);
    EXPECT_TRUE(x != 0);
    auto block = f.call("scePaf", 0x0C2CD696u, 64, 64);
    EXPECT_TRUE(block && !(block & 63u));
    m.write_u32(x, 0x12345678u);
    EXPECT_EQ(f.call("scePaf", 0x533A9FB5u, 0x80000001u, 2), 0u);
    EXPECT_EQ(f.call("scePaf", 0xA89A24C1u, x, 0xffffffffu), 0u);
    EXPECT_EQ(m.read_u32(x), 0x12345678u);
    auto y = f.call("scePaf", 0x0F5CCA5Fu, x, 256);
    EXPECT_TRUE(y && y != x);
    EXPECT_EQ(m.read_u32(y), 0x12345678u);
    EXPECT_EQ(f.call("scePaf", 0x086626FFu, 4, 8), x);
    EXPECT_EQ(m.read_u32(x), 0u);
    f.call("scePaf", 0x412B2F09u, x);
    f.call("scePaf", 0x1F538758u, y);
    f.call("scePaf", 0x22FB4177u, block);
    m.write_block(p, "abc:XYZ", 8);
    m.write_block(p + 32, ":", 2);
    EXPECT_EQ(f.call("scePaf", 0x4CE9C8D7u, p, p + 32), p + 3);
    EXPECT_EQ(f.call("scePaf", 0x7E600551u, p, p + 32, p + 64), p);
    EXPECT_EQ(m.read_cstr(p), std::string("abc"));
    EXPECT_EQ(f.call("scePaf", 0x33672EF7u, 0, p + 32, p + 64), p + 4);
    EXPECT_EQ(f.call("scePaf", 0x38D7AF98u, 0, p + 32, p + 64), 0u);
    EXPECT_EQ(f.call("scePaf", 0x87D8F003u, p, 'Y', 6), p + 5);
    EXPECT_EQ(f.call("sceNet_lib", 0x8E798A2Fu, p, 'Y', 5), 0u);
    f.call("sceNet_lib", 0x2F305274u, p, p + 1, 3);
    EXPECT_EQ(m.read_u8(p + 3), static_cast<uint8_t>('c'));
    f.call("sceNet_lib", 0x8B615F52u, p + 1, 3);
    EXPECT_EQ(m.read_u32(p), 97u);
    m.write_block(p, "0xff!", 6);
    EXPECT_EQ(f.call("scePaf", 0xA4B8A4E3u, p, p + 32, 0), 255u);
    EXPECT_EQ(m.read_u32(p + 32), p + 4);
    m.write_block(p, "4294967296", 11);
    EXPECT_EQ(f.call("scePaf", 0x0C962B6Eu, p, p + 32, 10), 0xffffffffu);
    m.write_u16(p, 'A');
    m.write_u16(p + 2, 'a');
    m.write_u16(p + 4, 0);
    m.write_u16(p + 32, 'a');
    m.write_u16(p + 34, 0);
    EXPECT_EQ(f.call("scePaf", 0x42FB8B94u, p, p + 32), p + 2);
    EXPECT_EQ(f.call("scePaf", 0xC8C5BFD8u, p, 0), p + 4);
    EXPECT_EQ(f.call("scePaf", 0x672AD179u, p + 2, p + 32), 0u);
    f.ctx.f[12] = 2;
    f.ctx.f[14] = 3;
    f.call("scePaf", 0xC8A758BBu);
    EXPECT_EQ(f.ctx.f[0], 8.0f);
    f.call("sceLibFont_HV", 0x67F17ED7u, p + 64, p); // no functions for memory
    EXPECT_EQ(m.read_u32(p), 0x80460003u);
    EXPECT_EQ(f.call("sceLibFont_ARIB", 0x574B6FBCu, 0), 0x80460002u);
}
void driver_tests(Fixture& f) {
    auto& m = f.mem;
    const auto channel = f.call("sceAudio_driver", 0x10E94C2Eu, 0xffffffffu, 256, 0);
    EXPECT_TRUE(channel < 8);
    EXPECT_EQ(f.call("sceAudio_driver", 0x415C02D3u, channel), 0u);
    EXPECT_EQ(f.call("sceAudio_driver", 0x24AD0624u, channel), 0u);
    EXPECT_EQ(f.call("sceRtc_driver", 0x47E66184u, 2000, 2), 29u);
    EXPECT_EQ(f.call("sceRtc_driver", 0x0C533352u, 1900), 0u);
    EXPECT_EQ(f.call("sceGe_driver", 0x0A9D78C5u), anypsp::VRAM_BASE);
    EXPECT_EQ(f.call("sceGe_driver", 0x04B53579u, p), 0u);
    constexpr uint32_t vaddr = 18 * 4; // the commands follow 17 words of addresses
    const auto cmd = m.read_u32(p + vaddr);
    m.write_u32(p + vaddr, 0x010000aau);
    EXPECT_EQ(f.call("sceGe_driver", 0x4129CE0Eu, p), 0u);
    EXPECT_EQ(f.call("sceGe_driver", 0x2B37561Eu, 1), 0x010000aau);
    EXPECT_TRUE(f.call("sceGe_driver", 0x5289FB40u, 0x09fffff0u) != 0);
    m.write_u32(p + vaddr, cmd);
    EXPECT_EQ(f.call("sceGe_driver", 0x76C850F0u, p), 0u);
    EXPECT_EQ(f.call("sceGe_driver", 0x5D9A4FD0u, 1), cmd);
    f.call("sceVshBridge", 0x9056DE3Au, 1);
    EXPECT_EQ(f.call("sceCtrl_driver", 0x27FDCC55u, p), 0u);
    EXPECT_EQ(m.read_u32(p), 1u);
    f.call("sceVshBridge", 0xB374EF4Cu, 0);
    EXPECT_EQ(f.call("sceImpose_driver", 0x7EAACCF7u), 0u);
    f.call("sceVshBridge", 0x787A8BCDu, 1);
    EXPECT_EQ(f.call("sceDisplay_driver", 0x0B2CB2A3u),
              f.call("sceDisplay_driver", 0x34C316C4u) & 1u);
    f.call("sceDisplay_driver", 0x10B1710Bu, 0);
    EXPECT_EQ(f.call("sceVshBridge", 0x65692F57u), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x534D471Fu, 0), 0u);
    EXPECT_TRUE(f.call("scePower_driver", 0x053D6197u) != 0);
    EXPECT_EQ(f.call("scePower_driver", 0x4274C154u, 0), 0u);
    auto resumes = f.call("scePower_driver", 0x0633D9DCu);
    EXPECT_EQ(f.call("scePower_driver", 0x334539BAu), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x5B459B92u), 1u);
    EXPECT_EQ(f.call("scePower_driver", 0x20EC212Du), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0xE5C40F85u), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x5B8EBCD9u), resumes + 1);
    auto thread = [&](const char* name, uint32_t id = 0) {
        return f.call("ThreadManForUser", anypsp::nid::compute_nid(name), id);
    };
    const auto id = thread("sceKernelCreateCallback", 0x08900000u);
    const auto slot = f.call("scePower_driver", 0x1A41E0EDu, 0xffffffffu, id);
    EXPECT_TRUE(slot < 16);
    EXPECT_EQ(thread("sceKernelGetCallbackCount", id), 1u);
    EXPECT_EQ(thread("sceKernelCancelCallback", id), 0u);
    // The USB port's state goes to a callback at once.
    EXPECT_EQ(f.call("sceUsb", 0x8BFC3DE8u, id), 0u);
    EXPECT_EQ(thread("sceKernelGetCallbackCount", id), 1u);
    EXPECT_EQ(thread("sceKernelCancelCallback", id), 0u);
    EXPECT_EQ(f.call("sceUsb", 0x89DE0DC5u, id), 0u);
    anypsp::prx::BatteryState battery;
    battery.charging = true;
    battery.usb_source = true;
    battery.remaining_mah = 300;
    anypsp::prx::set_battery_state(battery);
    EXPECT_EQ(thread("sceKernelGetCallbackCount", id), 1u);
    EXPECT_EQ(f.call("scePower_driver", 0x8C896E9Cu, slot), 0u);
    EXPECT_EQ(thread("sceKernelDeleteCallback", id), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x63E53896u), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x0AFD8E3Au), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x14F25B1Du), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x0C4922CFu), 1u);
    EXPECT_EQ(f.call("scePower_driver", 0x10CE273Fu), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x0AFD8E3Au), 0u);
    EXPECT_EQ(f.call("scePower_driver", 0x6F81E302u), 0u);
    anypsp::prx::set_battery_state({});
}
} // namespace

void run_firmware_export_tests() {
    Fixture f;
    registry_tests(f);
    library_tests(f);
    driver_tests(f);
}
