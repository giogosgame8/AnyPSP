// sceHeap, checks of sceCcc, and other small libraries, called as a program calls them.
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "libs/prx/sceUmd/sce_umd.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/disc_fixture.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <system_error>
#include <vector>

namespace {

struct Program {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;

    Program() {
        ctx.mem = &mem;
        ctx.r[29] = 0x09F00000; // callbacks need a stack
    }

    uint32_t call(const char* library, const std::string& name, std::initializer_list<uint32_t> arguments) {
        return call(library, anypsp::nid::compute_nid(name), arguments);
    }

    uint32_t call(const char* library, uint32_t nid, std::initializer_list<uint32_t> arguments) {
        std::copy(arguments.begin(), arguments.end(), ctx.r.begin() + 4);
        const auto* entry = nids.lookup(library, nid);
        EXPECT_TRUE(entry != nullptr);
        if (!entry) return 0xDEADBEEFu;
        entry->handler(&ctx);
        return ctx.r[2];
    }
};

void heap_tests() {
    constexpr uint32_t kName = 0x08900000, kOptions = 0x08900020, kInfo = 0x08900040;
    Program program;
    anypsp::prx::register_sce_heap(program.nids);
    anypsp::prx::sysmem::reset(0x08910000);
    const auto call = [&](const char* name, std::initializer_list<uint32_t> arguments) {
        return program.call("sceHeap", name, arguments);
    };
    program.mem.write_block(kName, "heap", 5);
    const uint32_t before = anypsp::prx::sysmem::total_free(2);
    const uint32_t heap = call("sceHeapCreateHeap", {kName, 0x1000, 0, 0});
    EXPECT_TRUE(heap != 0);
    EXPECT_EQ(before - anypsp::prx::sysmem::total_free(2), 0x1000u);
    const uint32_t empty = call("sceHeapGetTotalFreeSize", {heap});

    const uint32_t first = call("sceHeapAllocHeapMemory", {heap, 100});
    const uint32_t second = call("sceHeapAllocHeapMemory", {heap, 100});
    EXPECT_TRUE(first > heap && second >= first + 100 && second + 100 <= heap + 0x1000);
    EXPECT_EQ(call("sceHeapIsAllocatedHeapMemory", {heap, second}), 1u);
    EXPECT_EQ(call("sceHeapIsAllocatedHeapMemory", {heap, second + 8}), 0u);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 0x1000}), 0u);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 0xFFFFFFFFu}), 0u);

    program.mem.write_u32(kOptions, 8);
    program.mem.write_u32(kOptions + 4, 256);
    const uint32_t aligned = call("sceHeapAllocHeapMemoryWithOption", {heap, 16, kOptions});
    EXPECT_TRUE(aligned != 0 && aligned % 256 == 0);

    // The contents move along, and the old place is free for the next block.
    program.mem.write_u32(first + 96, 0x12345678);
    const uint32_t moved = call("sceHeapReallocHeapMemory", {heap, first, 200});
    EXPECT_TRUE(moved != 0 && moved != first);
    EXPECT_EQ(program.mem.read_u32(moved + 96), 0x12345678u);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 100}), first);
    EXPECT_EQ(call("sceHeapReallocHeapMemory", {heap, first + 4, 200}), 0u);

    EXPECT_EQ(call("sceHeapGetMallinfo", {heap, kInfo}), 0u);
    EXPECT_EQ(program.mem.read_u32(kInfo + 28) + program.mem.read_u32(kInfo + 32), program.mem.read_u32(kInfo));
    for (const uint32_t block : {first, second, aligned, moved}) EXPECT_EQ(call("sceHeapFreeHeapMemory", {heap, block}), 0u);
    EXPECT_TRUE(call("sceHeapFreeHeapMemory", {heap, moved}) >= 0x80000000u);
    EXPECT_EQ(call("sceHeapGetTotalFreeSize", {heap}), empty);
    EXPECT_EQ(call("sceHeapDeleteHeap", {heap}), 0u);
    EXPECT_EQ(anypsp::prx::sysmem::total_free(2), before);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 8}), 0u);

    // A heap that may grow takes more memory from the system and gives it all back.
    const uint32_t growing = call("sceHeapCreateHeap", {kName, 0x1000, 0x4000, 0});
    EXPECT_TRUE(call("sceHeapAllocHeapMemory", {growing, 0x8000}) != 0);
    EXPECT_EQ(call("sceHeapDeleteHeap", {growing}), 0u);
    EXPECT_EQ(anypsp::prx::sysmem::total_free(2), before);
}

void character_tests() {
    Program program;
    anypsp::prx::register_all_prx_modules(program.nids);
    const auto valid = [&](const char* name, uint32_t c) { return program.call("sceCcc", name, {c}); };
    EXPECT_EQ(valid("sceCccIsValidSJIS", 0x82A0), 1u); // hiragana A
    EXPECT_EQ(valid("sceCccIsValidSJIS", 0xB1), 1u);   // half-width katakana A
    EXPECT_EQ(valid("sceCccIsValidSJIS", 0x827F), 0u);
    EXPECT_EQ(valid("sceCccIsValidJIS", 0x2422), 1u);
    EXPECT_EQ(valid("sceCccIsValidJIS", 0x2480), 0u);
    EXPECT_EQ(valid("sceCccIsValidUCS2", 0x3042), 1u);
    EXPECT_EQ(valid("sceCccIsValidUCS2", 0x1F600), 0u);
    EXPECT_EQ(valid("sceCccIsValidUCS4", 0x1F600), 1u);
    EXPECT_EQ(valid("sceCccIsValidUnicode", 0xD800), 0u);

    // Later catalogs of simple answers must not replace the working functions.
    constexpr uint32_t kCharging = 0x08900000, kStatus = 0x08900004;
    program.mem.write_u32(kStatus, 0xFFFFFFFF);
    program.call("sceImpose", "sceImposeGetBatteryIconStatus", {kCharging, kStatus});
    EXPECT_TRUE(program.mem.read_u32(kStatus) != 0xFFFFFFFFu);
}

void surround_tests() {
    constexpr uint32_t kList = 0x08900000, kLeft = 0x08900100, kRight = 0x08900200, kOut = 0x08900300;
    Program program;
    anypsp::prx::register_all_prx_modules(program.nids);
    const int16_t first[] = {1000, -1001, 32767, -32768}, second[] = {500, 1, 32767, -32768};
    program.mem.write_block(kLeft, first, sizeof first);
    program.mem.write_block(kRight, second, sizeof second);
    for (uint32_t i = 0; i < 4u; ++i) program.mem.write_u32(kList + i * 4u, i < 2u ? kLeft + i * 0x100u : 0u);
    const auto mixed = [&](uint32_t sounds, uint32_t samples) {
        program.ctx.r[8] = kOut;
        EXPECT_EQ(program.call("sceP3da", "sceP3daBridgeCore", {0u, sounds, samples, kList}), 0u);
        std::vector<int16_t> out(samples * 2u);
        program.mem.read_block(kOut, out.data(), out.size() * 2u);
        return out;
    };
    EXPECT_TRUE(mixed(2u, 4u) == (std::vector<int16_t>{750, 750, -501, -501, 32766, 32766, -32768, -32768}));
    EXPECT_TRUE(mixed(4u, 2u) == (std::vector<int16_t>{375, 375, -251, -251})); // a place in the list may be empty
}

void works(anypsp::CpuContext*) {}
void says_fine(anypsp::CpuContext* ctx) { ctx->r[2] = 0; }

/// A function that works for programs or under another number has to work everywhere under its name.
void finish_by_name_tests() {
    anypsp::nid::NidRegistry nids;
    nids.stands_for_missing(&says_fine);
    nids.register_handler("sceThing", 1u, "sceThingRead", &works, true);
    nids.register_handler("sceThing_driver", 2u, "sceThingRead", &says_fine, true);
    nids.register_handler("sceThing_driver", 3u, "sceThingRead", &says_fine, false);
    nids.register_handler("sceThing_driver", 4u, "sceThingWrite", &says_fine, true);
    nids.register_handler("sceOther", 5u, "sceThingRead", &says_fine, true);
    EXPECT_EQ(nids.finish_by_name(), 2u);
    EXPECT_TRUE(nids.lookup("sceThing_driver", 2u)->handler == &works && nids.lookup("sceThing_driver", 3u)->handler == &works);
    EXPECT_TRUE(nids.lookup("sceThing_driver", 3u)->implemented);
    EXPECT_TRUE(nids.lookup("sceThing_driver", 4u)->handler == &says_fine && nids.lookup("sceOther", 5u)->handler == &says_fine);

    // Working functions that a list of simple answers used to hide.
    anypsp::nid::NidRegistry all;
    anypsp::prx::register_all_prx_modules(all);
    for (const auto& [library, nid] : {std::pair{"sceDisplay", 0x31C4BAA8u}, {"scePower", 0x3951AF53u}, {"scePower_driver", 0x3951AF53u},
                                       {"sceNetAdhocctl_lib", 0xF8BABD85u}, {"sceNetAdhocctl_lib", 0x1C679240u}}) {
        const auto* entry = all.lookup(library, nid);
        EXPECT_TRUE(entry && entry->implemented && !all.is_stand_in(entry->handler));
    }
}

/// A game on two discs: the drive is empty for 200 ms, and files of the first disc are gone with it.
void disc_change_tests() {
    namespace prx = anypsp::prx;
    constexpr uint32_t kName = 0x08900000, kFile = 0x08900020, kBuffer = 0x08900100, kStatus = 0x08900200;
    constexpr uint32_t kNotPresent = 1, kPresentReady = 0x12, kActive = 0x32, kChanged = 0x26;
    Program program;
    prx::register_all_prx_modules(program.nids);
    const auto umd = [&](const char* name, std::initializer_list<uint32_t> arguments) {
        return program.call("sceUmdUser", name, arguments);
    };
    const auto folder = std::filesystem::temp_directory_path() / "anypsp_disc_change_test";
    std::filesystem::create_directories(folder);
    const auto make = [&](const char* name, const std::string& text) {
        std::ofstream(folder / name, std::ios::binary) << disc_fixture::make_disc({{"DISC.TXT", text}}, {});
        return (folder / name).string();
    };
    const std::string first = make("first.iso", "one"), second = make("second.iso", "two");
    const std::string file = "disc0:/PSP_GAME/DISC.TXT";
    program.mem.write_block(kName, "disc0:", 7);
    program.mem.write_block(kFile, file.c_str(), static_cast<uint32_t>(file.size() + 1u));
    prx::set_disc_in_drive(true);
    prx::set_vfs_root(folder.string());
    prx::set_disc_image(first);
    const auto read = [&](uint32_t fd) {
        program.call("IoFileMgrForUser", "sceIoLseek32", {fd, 0, 0});
        const uint32_t count = program.call("IoFileMgrForUser", "sceIoRead", {fd, kBuffer, 3});
        return count == 3u ? program.mem.read_cstr(kBuffer, 3) : std::to_string(count);
    };
    const auto open = [&] { return program.call("IoFileMgrForUser", "sceIoOpen", {kFile, 1, 0}); };

    // The game's own memory stays as it is, and the drive keeps its disc when the new one is no disc.
    program.mem.write_block(0x08FF0000, std::string(256, '\xA5').data(), 256);
    umd("sceUmdReplacePermit", {});
    umd("sceUmdReplaceProhibit", {});
    for (uint32_t at = 0; at < 256; at += 4) EXPECT_EQ(program.mem.read_u32(0x08FF0000 + at), 0xA5A5A5A5u);
    bool refused = false;
    try { prx::set_disc_image((folder / "missing.iso").string()); }
    catch (const std::exception&) { refused = true; }
    EXPECT_TRUE(refused && prx::vfs_disc_image() == first);

    const uint32_t callback = program.call("ThreadManForUser", "sceKernelCreateCallback", {kName, 0x08804000, 0});
    EXPECT_EQ(umd("sceUmdRegisterUMDCallBack", {callback}), 0u);
    EXPECT_EQ(program.call("sceUmd", 0xA55109DDu, {}), callback); // drivers see the same one
    EXPECT_EQ(umd("sceUmdActivate", {1, kName}), 0u);
    const uint32_t old_file = open();
    EXPECT_TRUE(read(old_file) == "one");
    const auto notified = [&] {
        program.mem.write_u32(kStatus, 56);
        EXPECT_EQ(program.call("ThreadManForUser", "sceKernelReferCallbackStatus", {callback, kStatus}), 0u);
        return program.mem.read_u32(kStatus + 52);
    };

    std::string error;
    EXPECT_TRUE(!prx::disc_change_permitted() && !prx::change_disc(second, error) && !error.empty());
    EXPECT_EQ(umd("sceUmdReplacePermit", {}), 0u);
    EXPECT_TRUE(prx::disc_change_permitted());
    EXPECT_EQ(program.call("SysMemForKernel", 0x4972F9D1u, {}), 1u);
    EXPECT_TRUE(!prx::change_disc((folder / "missing.iso").string(), error));
    EXPECT_TRUE(prx::change_disc(second, error));
    EXPECT_EQ(umd("sceUmdGetDriveStat", {}), kActive); // not before the program's own time goes on

    prx::service_disc_change(&program.ctx, 1'000'000);
    EXPECT_EQ(umd("sceUmdGetDriveStat", {}), kNotPresent);
    EXPECT_EQ(umd("sceUmdCheckMedium", {}), 0u);
    EXPECT_EQ(umd("sceUmdWaitDriveStatWithTimer", {kNotPresent, 1000}), 0u);
    EXPECT_EQ(notified(), kChanged);
    prx::service_disc_change(&program.ctx, 1'199'999);
    EXPECT_EQ(umd("sceUmdCheckMedium", {}), 0u);
    prx::service_disc_change(&program.ctx, 1'200'000);
    EXPECT_EQ(umd("sceUmdCheckMedium", {}), 1u);
    EXPECT_EQ(umd("sceUmdGetDriveStat", {}), kActive);
    EXPECT_TRUE(read(old_file) == std::to_string(0x80010005u));
    const uint32_t new_file = open();
    EXPECT_TRUE(read(new_file) == "two");

    EXPECT_EQ(umd("sceUmdUnuseUMDInMsUsbWlan", {}), 0u);
    EXPECT_TRUE(!prx::disc_change_permitted());

    // Drivers share the state, and set and clear single bits of it.
    EXPECT_EQ(umd("sceUmdDeactivate", {1, kName}), 0u);
    EXPECT_EQ(program.call("sceUmd", 0xB7BF4C31u, {}), kPresentReady);
    EXPECT_EQ(program.call("sceUmd", 0x982272FEu, {0x20}), 0u);
    EXPECT_EQ(umd("sceUmdGetDriveStat", {}), kActive);
    program.call("sceUmd", 0x6EDF57F1u, {0x20});
    EXPECT_EQ(umd("sceUmdGetDriveStat", {}), kPresentReady);
    EXPECT_EQ(program.call("sceUmd", 0x07E98AF8u, {0x80010087}), 0u);
    program.call("SysMemUserForUser", "sceKernelSetCompiledSdkVersion", {0x06060010});
    EXPECT_EQ(umd("sceUmdGetErrorStat", {}), 0x80010087u);
    program.call("SysMemUserForUser", "sceKernelSetCompiledSdkVersion", {0});
    EXPECT_EQ(umd("sceUmdGetErrorStat", {}), 0x8001007Bu); // the number of firmware 1.50
    EXPECT_EQ(umd("sceUmdActivate", {1, kName}), 0u);
    EXPECT_EQ(umd("sceUmdGetErrorStat", {}), 0u);

    for (const uint32_t fd : {old_file, new_file}) program.call("IoFileMgrForUser", "sceIoClose", {fd});
    EXPECT_EQ(umd("sceUmdUnRegisterUMDCallBack", {callback}), callback); // without an SDK version
    program.call("ThreadManForUser", "sceKernelDeleteCallback", {callback});
    prx::set_disc_in_drive(true);
    prx::set_vfs_root({});
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
}

void power_tests() {
    constexpr uint32_t kName = 0x08900000, kOut = 0x08900100;
    constexpr uint32_t kBadIndex = 0x80000102, kNotFound = 0x80000025, kNoBattery = 0x802B0100;
    Program program;
    anypsp::prx::register_all_prx_modules(program.nids);
    const auto power = [&](const char* name, std::initializer_list<uint32_t> arguments) {
        return program.call("scePower", name, arguments);
    };
    // Every callback has a mode of its own.
    program.mem.write_block(kName, "power", 6);
    const uint32_t callback = program.call("ThreadManForUser", "sceKernelCreateCallback", {kName, 0x08804000, 0});
    EXPECT_EQ(power("scePowerSetCallbackMode", {5, 1}), kNotFound);
    EXPECT_EQ(power("scePowerRegisterCallback", {5, callback}), 0u);
    program.mem.write_u32(kOut, 7);
    EXPECT_EQ(power("scePowerGetCallbackMode", {5, kOut}), 0u);
    EXPECT_EQ(program.mem.read_u32(kOut), 0u);
    EXPECT_EQ(power("scePowerSetCallbackMode", {5, 1}), 0u);
    EXPECT_EQ(power("scePowerGetCallbackMode", {5, kOut}), 0u);
    EXPECT_EQ(program.mem.read_u32(kOut), 1u);
    EXPECT_EQ(power("scePowerGetCallbackMode", {6, kOut}), kNotFound);
    EXPECT_EQ(power("scePowerGetCallbackMode", {32, kOut}), kBadIndex);
    EXPECT_EQ(power("scePowerUnregisterCallback", {5}), 0u);
    program.call("ThreadManForUser", "sceKernelDeleteCallback", {callback});

    // The eight idle timers, of which a tick can start single ones again.
    EXPECT_EQ(power("scePowerGetIdleTimer", {8, 0, 0}), kBadIndex);
    EXPECT_EQ(power("scePowerIdleTimerEnable", {8}), kBadIndex);
    EXPECT_EQ(power("scePowerIdleTimerDisable", {1}), 1u);
    EXPECT_EQ(power("scePowerIdleTimerDisable", {0}), 0u); // went off with the one after it
    EXPECT_EQ(power("scePowerIdleTimerEnable", {1}), 0u);
    EXPECT_EQ(power("scePowerIdleTimerEnable", {1}), 1u);
    EXPECT_EQ(power("scePowerIdleTimerEnable", {0}), 0u);
    const auto started = [&](uint32_t slot) {
        power("scePowerGetIdleTimer", {slot, kOut, kOut + 8});
        const auto wide = [&](uint32_t at) { return program.mem.read_u32(at) | uint64_t{program.mem.read_u32(at + 4)} << 32; };
        return wide(kOut + 8) - wide(kOut);
    };
    power("scePowerTick", {0});
    const uint64_t sleep_timer = started(0), screen_timer = started(1);
    while (started(0) == sleep_timer) power("scePowerTick", {1}); // until the clock has gone on
    EXPECT_EQ(started(1), screen_timer);

    EXPECT_EQ(power("scePowerSetPowerSwMode", {6}), 0u);
    EXPECT_EQ(power("scePowerGetPowerSwMode", {}), 2u);
    EXPECT_EQ(power("scePowerRequestColdReset", {1}), 0x80000107u);

    anypsp::prx::BatteryState battery;
    battery.online = false;
    battery.milliamps = -300;
    anypsp::prx::set_battery_state(battery);
    EXPECT_EQ(power("scePowerGetBatteryElec", {kOut}), 0u);
    EXPECT_EQ(program.mem.read_u32(kOut), static_cast<uint32_t>(-300));
    EXPECT_EQ(power("scePowerGetBatteryLifeTime", {}), battery.minutes);
    battery.present = false;
    anypsp::prx::set_battery_state(battery);
    for (const char* name : {"scePowerGetBatteryLifePercent", "scePowerGetBatteryLifeTime", "scePowerGetBatteryRemainCapacity",
                             "scePowerGetBatteryFullCapacity", "scePowerGetBatteryTemp", "scePowerGetBatteryVolt",
                             "scePowerGetBatteryChargeCycle", "scePowerGetBatteryElec"}) {
        EXPECT_EQ(power(name, {kOut}), kNoBattery);
    }
    anypsp::prx::set_battery_state({});
    EXPECT_EQ(power("scePowerGetBatteryLifeTime", {}), 0u); // on the power supply
}

void custom_firmware_tests() {
    constexpr uint32_t kOut = 0x08900000, kCode = 0x08900200, kSpare = 0x08900300, kOriginal = 0x08900400;
    constexpr uint32_t kMagic = 0xB00B1E55, kFailed = 0xFFFFFFFF;
    Program program;
    anypsp::prx::register_all_prx_modules(program.nids);
    anypsp::prx::sysmem::reset(0x08910000);
    program.ctx.nids = &program.nids;
    program.ctx.r[29] = 0x09F00000;
    const char* kernel = "SystemCtrlForKernel";

    // The settings stay in one place, which the getters name.
    const uint32_t ark = program.call("ArkCtrl", 0xB00B1E55u, {0});
    EXPECT_TRUE(ark != 0u);
    EXPECT_EQ(program.call("SystemCtrlForUser", 0xB00B1E55u, {kOut}), ark);
    EXPECT_EQ(program.mem.read_u32(kOut), kMagic);
    EXPECT_TRUE(program.mem.read_cstr(kOut + 4) == "ms0:/PSP/SAVEDATA/ARK_01234/");
    program.mem.write_block(kOut + 4, "ms0:/ARK/", 10);
    EXPECT_EQ(program.call("ArkCtrl", 0x6EAFC03Du, {kOut}), 0u);
    EXPECT_TRUE(program.mem.read_cstr(program.call("ArkCtrl", 0xB00B1E55u, {0}) + 4) == "ms0:/ARK/");
    EXPECT_EQ(program.call("ArkCtrl", 0x6EAFC03Du, {0}), kFailed);
    const uint32_t options = program.call(kernel, 0xD67E7551u, {});
    EXPECT_EQ(program.mem.read_u32(options), kMagic);
    EXPECT_EQ(program.call(kernel, 0x16C3B7EEu, {kOut}), options);
    program.mem.write_u32(kOut + 8, 0x01020304);
    EXPECT_EQ(program.call("SystemCtrlForUser", 0x1DDDAD0Cu, {kOut}), 0u);
    EXPECT_EQ(program.mem.read_u32(options + 8), 0x01020304u);

    // A function of the program goes to another one, and its start moves to the trampoline.
    program.mem.write_u32(kCode, 0x24020001);
    program.mem.write_u32(kCode + 4, 0x24030002);
    EXPECT_EQ(program.call(kernel, 0xDB39A3ECu, {kSpare, kCode, 0x08804000, kOriginal}), 0u);
    EXPECT_EQ(program.mem.read_u32(kCode), 0x08000000u | (0x08804000u >> 2));
    EXPECT_EQ(program.mem.read_u32(kCode + 4), 0u);
    EXPECT_EQ(program.mem.read_u32(kSpare), 0x24020001u);
    EXPECT_EQ(program.mem.read_u32(kSpare + 4), 0x24030002u);
    EXPECT_EQ(program.mem.read_u32(kSpare + 12), 0x08000000u | ((kCode + 8) >> 2));
    EXPECT_EQ(program.mem.read_u32(kOriginal), kSpare);
    EXPECT_EQ(program.call(kernel, 0xDB39A3ECu, {kSpare + 2, kCode, 0x08804000, kOriginal}), kFailed);

    // The memory and the version of the chip that looks after the power.
    const char* syscon = "sceSyscon_driver";
    program.mem.write_u32(kOut, 0xCAFEF00D);
    EXPECT_EQ(program.call(syscon, 0x65EB6096u, {28, kOut, 4}), 0u);
    EXPECT_EQ(program.call(syscon, 0xEB277C88u, {30, kOut + 4, 2}), 0u);
    EXPECT_EQ(program.mem.read_u32(kOut + 4) & 0xFFFFu, 0xCAFEu);
    EXPECT_EQ(program.call(syscon, 0xEB277C88u, {0, kOut, 3}), 0x80000104u);
    EXPECT_EQ(program.call(syscon, 0xEB277C88u, {2, kOut, 4}), 0x80000102u);
    EXPECT_EQ(program.call(syscon, 0xEB277C88u, {32, kOut, 4}), 0x80000102u);
    EXPECT_EQ(program.call(syscon, 0x7EC5A957u, {kOut}), 0u);
    EXPECT_EQ(program.mem.read_u32(kOut), 0x0022B200u);
    EXPECT_EQ(program.call("sceSysreg_driver", 0xE2A5D1EEu, {}), 0x00500000u);

    // The USB port is activated with and without charging.
    constexpr uint32_t kActivated = 0x200;
    program.mem.write_block(kOut, "USBBusDriver", 13);
    EXPECT_EQ(program.call("sceUsb", "sceUsbStart", {kOut, 0, 0}), 0u);
    EXPECT_EQ(program.call("sceUsb", "sceUsbGetState", {}) & kActivated, 0u);
    EXPECT_EQ(program.call("sceUsb", 0xE20B23A6u, {0x1C8, 1}), 0u);
    EXPECT_EQ(program.call("sceUsb", "sceUsbGetState", {}) & kActivated, kActivated);
    program.call("sceUsb", "sceUsbDeactivate", {0x1C8});
    program.call("sceUsb", "sceUsbStop", {kOut, 0, 0});
}

} // namespace

void run_small_library_tests() {
    custom_firmware_tests();
    power_tests();
    disc_change_tests();
    surround_tests();
    finish_by_name_tests();
    heap_tests();
    character_tests();
}
