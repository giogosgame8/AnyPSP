// What the PSP's own menu needs, with made-up files: none of the firmware is in here.
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/load_exec.hpp"
#include "libs/prx/sceUmd/sce_umd.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"
#include "loader/elf_loader.hpp"
#include "loader/start_list.hpp"
#include "loader/system_settings.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_settings.hpp"
#include "runtime/host_sleep.hpp"
#include "unit/disc_fixture.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

void put_u32(std::vector<uint8_t>& out, size_t at, uint32_t value) {
    if (out.size() < at + 4) out.resize(at + 4);
    for (size_t i = 0; i < 4; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put_text(std::vector<uint8_t>& out, size_t at, const std::string& text) {
    if (out.size() < at + text.size() + 1) out.resize(at + text.size() + 1);
    std::copy(text.begin(), text.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
}

void start_list_tests() {
    using anypsp::loader::read_start_list;
    constexpr uint32_t kGameMode = 2, kProgram = 0x00040000;
    const struct {
        std::string name;
        uint32_t flags;
    } modules[] = {{"/kd/first.prx", 3}, {"/kd/game.prx", kGameMode}, {"/kd/last.prx", 1}, {"/menu.prx", 1 | kProgram}};
    std::vector<uint8_t> file;
    constexpr uint32_t kModules = 0x40, kNames = 0xC0;
    put_u32(file, 0, 0x0F803001);
    put_u32(file, 0x20, kModules);
    put_u32(file, 0x24, 4);
    put_u32(file, 0x30, kNames);
    uint32_t name_at = 0, entry = kModules;
    for (const auto& module : modules) {
        put_u32(file, entry, name_at);
        put_u32(file, entry + 8, module.flags);
        put_text(file, kNames + name_at, module.name);
        name_at += static_cast<uint32_t>(module.name.size()) + 1;
        entry += 0x20;
    }
    EXPECT_TRUE(read_start_list(file, anypsp::loader::kMenuMode) == std::vector<std::string>({"/kd/first.prx", "/kd/last.prx"}));
    EXPECT_TRUE(read_start_list(file, kGameMode) == std::vector<std::string>({"/kd/first.prx", "/kd/game.prx"}));
    for (size_t size = 0; size < file.size(); ++size) read_start_list({file.data(), size}, 1); // reads nothing outside
    file[0] ^= 1;
    EXPECT_TRUE(read_start_list(file, 1).empty());
}

/// A module with code and data in two segments. It offers a function and a variable, and uses another variable.
std::vector<uint8_t> made_up_module() {
    constexpr uint32_t kText = 0x100, kTextSize = 0x200, kDataStart = 0x1000, kDataSize = 0x20, kRelocations = 0x320;
    std::vector<uint8_t> file;
    put_u32(file, 0, 0x464C457F);
    put_u32(file, 4, 0x00010101);
    put_u32(file, 16, 0x0008FFA0); // a PRX, MIPS
    put_u32(file, 28, 52);         // program headers
    put_u32(file, 40, 32 << 16 | 52);
    put_u32(file, 44, 3);
    const auto segment = [&](size_t index, std::initializer_list<uint32_t> words) {
        size_t at = 52 + index * 32;
        for (const uint32_t word : words) {
            put_u32(file, at, word);
            at += 4;
        }
    };
    segment(0, {1, kText, 0, kText + 0x20, kTextSize, kTextSize, 5, 16}); // its physical address: the module info
    segment(1, {1, kText + kTextSize, kDataStart, 0, kDataSize, kDataSize, 6, 16});
    segment(2, {0x700000A0, kRelocations, 0, 0, 16, 0, 0, 16});
    const auto put = [&](uint32_t address, uint32_t value) { put_u32(file, kText + address, value); };
    put_text(file, kText + 0x24, "made_up");
    put(0x44, 0x60); // offered: from, to
    put(0x48, 0x70);
    put(0x4C, 0x70); // used: from, to
    put(0x50, 0x88);
    put(0x60, 0xA0); // library, version, one variable and one function, table
    put(0x68, 0x00010104);
    put(0x6C, 0xC0);
    put(0x70, 0xB0); // library, version, one variable, no functions
    put(0x78, 0x00000106);
    put(0x84, 0xE0);
    put_text(file, kText + 0xA0, "libOffered");
    put_text(file, kText + 0xB0, "libUsed");
    put(0xC0, 0x11111111); // numbers, then addresses
    put(0xC4, 0x22222222);
    put(0xC8, 0x10);
    put(0xCC, 0x14); // counts from the start of the second segment, as its relocation says
    put(0xE0, 0xF0); // the places that use a variable, and its number
    put(0xE4, 0x33333333);
    put(0xF0, 5u << 26 | 0x120 >> 2); // an upper half, two lower ones, a whole address
    put(0xF4, 6u << 26 | 0x124 >> 2);
    put(0xF8, 6u << 26 | 0x128 >> 2);
    put(0xFC, 2u << 26 | 0x12C >> 2);
    put(0x120, 0x3C160000);
    put(0x124, 0x8EC20000);
    put(0x128, 0x8EC30004);
    put_u32(file, kRelocations, 0xC8);
    put_u32(file, kRelocations + 4, 2);
    put_u32(file, kRelocations + 8, 0xCC);
    put_u32(file, kRelocations + 12, 1 << 16 | 2);
    return file;
}

void variable_tests() {
    auto elf = anypsp::loader::load_elf_from_memory(made_up_module());
    EXPECT_TRUE(elf.find_variable("libOffered", 0x22222222) == 0x1014u);
    EXPECT_TRUE(!elf.find_variable("libOffered", 0x11111111)); // a function
    elf.rebase(0x08804000);
    EXPECT_TRUE(elf.find_variable("libOffered", 0x22222222) == 0x08805014u);
    EXPECT_EQ(elf.imports.size(), size_t{1});
    if (elf.imports.size() != 1) return;
    auto& used = elf.imports[0];
    EXPECT_TRUE(used.is_variable && used.library == "libUsed" && used.nid == 0x33333333 && used.uses.size() == 4);
    const auto word = [&](uint32_t address) {
        uint32_t value = 0;
        EXPECT_TRUE(elf.read_u32(address, value));
        return value;
    };
    for (const uint32_t address : {0x0891FFFCu, 0x08901234u, 0x0890F000u}) { // also moves on from the last one
        elf.link_variable(used, address);
        const auto low = [&](uint32_t at) { return static_cast<uint32_t>(int32_t{static_cast<int16_t>(word(at))}); };
        EXPECT_EQ((word(0x08804120) << 16) + low(0x08804124), address);
        EXPECT_EQ(word(0x08804120) >> 16, 0x3C16u);
        EXPECT_EQ(word(0x0880412C), address);
    }
}

struct Program {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;

    Program() {
        ctx.mem = &mem;
        anypsp::prx::register_all_prx_modules(nids);
    }
    uint32_t call(const char* library, const std::string& name, std::initializer_list<uint32_t> arguments) {
        return call(library, anypsp::nid::compute_nid(name), arguments);
    }
    uint32_t call(const char* library, uint32_t nid, std::initializer_list<uint32_t> arguments) {
        std::copy(arguments.begin(), arguments.end(), ctx.r.begin() + 4);
        const auto* entry = nids.lookup(library, nid);
        EXPECT_TRUE(entry != nullptr);
        if (!entry) return 0xDEADBEEF;
        entry->handler(&ctx);
        return ctx.r[2];
    }
};

void network_helper_tests(Program& program) {
    constexpr uint32_t kText = 0x08900000, kOther = 0x08900100, kResult = 0x08900200;
    auto& mem = program.mem;
    const auto lib = [&](const char* name, std::initializer_list<uint32_t> arguments) { return program.call("sceNet_lib", name, arguments); };
    mem.write_block(kText, "Hello", 6);
    mem.write_block(kOther, "hellO", 6);
    EXPECT_EQ(lib("sceNetStrlen", {kText}), 5u);
    EXPECT_TRUE(lib("sceNetStrcmp", {kText, kOther}) != 0u);
    EXPECT_EQ(lib("sceNetStrcasecmp", {kText, kOther}), 0u);
    EXPECT_EQ(lib("sceNetStrchr", {kText, 'l'}), kText + 2u);
    EXPECT_EQ(lib("sceNetStrcpy", {kResult, kText}), kResult);
    EXPECT_EQ(lib("sceNetMemcmp", {kResult, kText, 6}), 0u);
    EXPECT_EQ(lib("sceNetMemmove", {kResult + 1u, kResult, 6}), kResult + 1u);
    EXPECT_EQ(mem.read_cstr(kResult), std::string("HHello"));
    mem.write_block(kText, "%d of %s", 9);
    EXPECT_EQ(lib("sceNetSprintf", {kResult, kText, 7u, kOther}), 10u);
    EXPECT_EQ(mem.read_cstr(kResult), std::string("7 of hellO"));
    mem.write_u32(kResult + 0x80u, 12u);
    mem.write_u32(kResult + 0x84u, kOther);
    EXPECT_EQ(lib("sceNetVsprintf", {kResult, kText, kResult + 0x80u}), 11u);
    EXPECT_EQ(mem.read_cstr(kResult), std::string("12 of hellO"));
    mem.write_block(kText, "4294967298x", 12);
    EXPECT_EQ(lib("sceNetStrtoull", {kText, kResult, 10}), 2u);
    EXPECT_EQ(program.ctx.r[3], 1u);
    EXPECT_EQ(mem.read_u32(kResult), kText + 10u);
    EXPECT_EQ(lib("sceNetLook_ctype_table", {'A'}), 0x41u);
    EXPECT_EQ(lib("sceNetLook_ctype_table", {' '}), 0x18u);
    EXPECT_EQ(lib("sceNetLook_ctype_table", {'7'}), 0x04u);
    EXPECT_EQ(lib("sceNetLook_ctype_table", {'\n'}), 0x08u);
    EXPECT_EQ(lib("sceNetLook_ctype_table", {'g'}), 0x02u);
    const uint32_t first = lib("sceNetRand", {}), second = lib("sceNetRand", {}), third = lib("sceNetRand", {});
    EXPECT_TRUE(first != second || second != third);

    const uint32_t block = program.call("sceNetIfhandle_lib", "sceNetMallocInternal", {0x200u});
    EXPECT_TRUE(block != 0u);
    EXPECT_TRUE(program.call("sceNetIfhandle_driver", 0x15CFE3C0u, {0x200u}) != block);
    EXPECT_EQ(program.call("sceNetIfhandle_lib", "sceNetFreeInternal", {block}), 0u);
    EXPECT_EQ(program.call("sceNetIfhandle_lib", "sceNetMallocInternal", {0x200u}), block); // free again
    EXPECT_EQ(program.call("sceNetIfhandle", "sceNetSetDropRate", {30u, 5u}), 0u);
    EXPECT_EQ(program.call("sceWlanDrv_driver", 0xB6A9700Du, {kResult, kResult + 4u}), 0u);
    EXPECT_EQ(mem.read_u32(kResult), 30u);
    EXPECT_EQ(mem.read_u32(kResult + 4u), 5u);

    EXPECT_EQ(program.call("sceUtility", 0xECE1D3E5u, {kOther}), 0u);
    mem.write_block(kText, "secret", 7);
    EXPECT_EQ(program.call("sceUtility", 0x70267ADFu, {kText}), 0u);
    EXPECT_EQ(program.call("sceUtility", 0x28D35634u, {kResult}), 0u);
    EXPECT_EQ(mem.read_cstr(kResult), std::string("hellO"));
    EXPECT_EQ(program.call("sceUtility", 0xEF3582B2u, {kResult}), 0u);
    EXPECT_EQ(mem.read_cstr(kResult), std::string("secret"));

    EXPECT_EQ(program.call("sceSsl", "sceSslEnd", {}), 0x80435001u);
    EXPECT_EQ(program.call("sceSsl", "sceSslInit", {0u}), 0x804351FEu);
    EXPECT_EQ(program.call("sceSsl", "sceSslInit", {0x28000u}), 0u);
    EXPECT_EQ(program.call("sceSsl", "sceSslInit", {0x28000u}), 0x80435020u);
    EXPECT_EQ(program.call("sceSsl", "sceSslEnd", {}), 0u);

    const auto rounded = [&](float value) {
        program.ctx.f[12] = value;
        return static_cast<int32_t>(program.call("sceFpu", 0x3AF6984Au, {}));
    };
    EXPECT_EQ(rounded(2.5f), 3);
    EXPECT_EQ(rounded(-2.5f), -2);
    EXPECT_EQ(rounded(1.0e20f), INT32_MAX);
    const uint32_t before = program.call("sceFpu", 0x6CF7A73Fu, {});
    EXPECT_EQ(program.call("sceFpu", 0xB9EEFCEAu, {before | 1u}), before);
    EXPECT_EQ(program.call("sceFpu", 0xB9EEFCEAu, {before}), before | 1u);
}

void file_tests(Program& program, const fs::path& root) {
    constexpr uint32_t kPath = 0x08900000, kBuffer = 0x08901000, kInvalid = 0x80010016, kNoFile = 0x80010002;
    const auto io = [&](const char* name, std::initializer_list<uint32_t> arguments) {
        return program.call("IoFileMgrForUser", name, arguments);
    };
    const auto put_path = [&](const std::string& path) { program.mem.write_block(kPath, path.c_str(), path.size() + 1); };
    fs::create_directories(root / "flash0" / "vsh" / "etc");
    fs::create_directories(root / "flash1");
    fs::create_directories(root / "ms0");

    put_path("flash1:/made");
    const uint32_t file = io("sceIoOpen", {kPath, 0x0602, 0x1FF});
    EXPECT_TRUE(file < 0x80000000u);
    EXPECT_EQ(io("sceIoWrite", {file, 0, 0}), 0u); // nothing, from nowhere
    program.mem.write_block(kBuffer, "text", 4);
    EXPECT_EQ(io("sceIoWrite", {file, kBuffer, 4}), 4u);
    EXPECT_EQ(io("sceIoIoctl", {file, 0x5001, 0, 0, 0, 0}), 0u); // writes it out
    EXPECT_EQ(fs::file_size(root / "flash1" / "made"), 4u);
    EXPECT_EQ(io("sceIoClose", {file}), 0u);
    put_path("ms0:/made");
    const uint32_t on_stick = io("sceIoOpen", {kPath, 0x0602, 0x1FF});
    EXPECT_EQ(io("sceIoWrite", {on_stick, 0, 0}), kInvalid); // as a PSP does, from pspautotests
    EXPECT_EQ(io("sceIoClose", {on_stick}), 0u);
    put_path("flash1:");
    EXPECT_EQ(io("sceIoDevctl", {kPath, 0x5802, 0, 0, 0, 0}), 0u);

    put_path("ms0:/\xFF\xFE name"); // not text
    EXPECT_EQ(io("sceIoGetstat", {kPath, kBuffer}), kNoFile);

    put_path("umd0:");
    EXPECT_EQ(io("sceIoDevctl", {kPath, 0x01E18030, kBuffer, 16, 0, 0}), 1u);
    EXPECT_EQ(io("sceIoDevctl", {kPath, 0x01E18030, kBuffer, 4, 0, 0}), kInvalid);
    put_path("fatms0:");
    EXPECT_EQ(io("sceIoDevctl", {kPath, 0x02425856, kBuffer, 4, 0, 0}), 0u);
    EXPECT_EQ(io("sceIoDevctl", {kPath, 0x02425856, 0, 0, 0, 0}), kInvalid);

    // The stick's drivers remember what they are told (PPSSPP).
    constexpr uint32_t kOut = kBuffer + 0x40, kBadArgument = 0x80220081, kNoSuchCommand = 0x80020325;
    const auto control = [&](const char* device, uint32_t command, uint32_t in, uint32_t size, uint32_t out, uint32_t room) {
        put_path(device);
        return io("sceIoDevctl", {kPath, command, in, size, out, room});
    };
    const auto word = [&](uint32_t address) { return program.mem.read_u32(address); };
    const auto put_words = [&](std::initializer_list<uint32_t> words) {
        uint32_t at = kBuffer;
        for (const uint32_t value : words) program.mem.write_u32(at, value), at += 4;
    };
    put_path("callback");
    const uint32_t callback = program.call("ThreadManForUser", "sceKernelCreateCallback", {kPath, 0x08804000, 0});
    const struct {
        const char* device;
        uint32_t add, remove, error;
    } drivers[] = {{"mscmhc0:", 0x02015804, 0x02015805, kBadArgument}, {"fatms0:", 0x02415821, 0x02415822, kInvalid}};
    for (const auto& driver : drivers) {
        put_words({callback});
        EXPECT_EQ(control(driver.device, driver.add, 0, 0, 0, 0), driver.error);
        EXPECT_EQ(control(driver.device, driver.remove, kBuffer, 4, 0, 0), kInvalid); // not there yet
        EXPECT_EQ(control(driver.device, driver.add, kBuffer, 4, 0, 0), 0u);
        EXPECT_EQ(control(driver.device, driver.remove, kBuffer, 4, 0, 0), 0u);
        EXPECT_EQ(control(driver.device, driver.remove, kBuffer, 4, 0, 0), kInvalid);
        put_words({0x7FFFFFF0});
        EXPECT_EQ(control(driver.device, driver.add, kBuffer, 4, 0, 0), kInvalid); // no such callback
    }
    put_words({11, 12, 13, 14, 0b0101});
    EXPECT_EQ(control("mscmhc0:", 0x0201580B, kBuffer, 20, 0, 0), 0u);
    EXPECT_EQ(control("mscmhc0:", 0x0202580A, 0, 0, kOut, 12), kBadArgument);
    EXPECT_EQ(control("fatms0:", 0x0202580A, 0, 0, kOut, 16), kNoSuchCommand);
    EXPECT_EQ(control("mscmhc0:", 0x0202580A, 0, 0, kOut, 16), 0u);
    EXPECT_EQ(word(kOut), 11u);
    EXPECT_EQ(word(kOut + 4), 0u);
    EXPECT_EQ(word(kOut + 8), 13u);
    EXPECT_EQ(control("fatms0:", 0x02425823, 0, 0, kOut, 0), 0u); // whatever the size
    EXPECT_EQ(word(kOut), 1u);
    EXPECT_EQ(control("fatms0:", 0x02425823, 0, 0, 0x7FFFFFFC, 8), 0x800200D3u);
    put_words({0});
    EXPECT_EQ(control("fatms0:", 0x02415823, kBuffer, 4, 0, 0), 0u);
    EXPECT_EQ(control("fatms0:", 0x02425823, 0, 0, kOut, 4), 0u);
    EXPECT_EQ(word(kOut), 0u);
    program.mem.write_u32(kOut, 7);
    EXPECT_EQ(control("fatms0:", 0x02425824, 0, 0, kOut, 4), 0u); // not protected
    EXPECT_EQ(word(kOut), 0u);
    put_words({932});
    EXPECT_EQ(control("fatmsOem0:", 0x02405852, kBuffer, 4, 0, 0), 0u);
    put_words({0});
    EXPECT_EQ(control("fatmsOem0:", 0x02405853, kBuffer, 4, 0, 0), 0u);
    EXPECT_EQ(word(kBuffer), 932u);
    EXPECT_EQ(control("umd0:", 0x01F100A4, 0, 0, 0, 0), kInvalid);
    EXPECT_EQ(control("umd0:", 0x01F300A5, kBuffer, 16, kOut, 4), 0u);
    EXPECT_EQ(word(kOut), 1u);

    // The menu asks which firmware this is and gets the readable version of the file, never a decrypted one.
    constexpr uint32_t kIndex = 0x9DC14891, kSize = 0x08902000;
    program.mem.write_block(kBuffer, "~PSP", 4);
    EXPECT_EQ(program.call("sceResmgr", kIndex, {kBuffer, 0x100, kSize}), 0xFFFFFFFFu);
    std::ofstream(root / "flash0" / "vsh" / "etc" / "version.txt", std::ios::binary) << "release:1.00:\n";
    EXPECT_EQ(program.call("sceResmgr", kIndex, {kBuffer, 8, kSize}), 0xFFFFFFFFu); // no room
    EXPECT_EQ(program.call("sceResmgr", kIndex, {kBuffer, 0x100, kSize}), 0u);
    EXPECT_EQ(program.mem.read_u32(kSize), 14u);
    EXPECT_TRUE(program.mem.read_cstr(kBuffer, 13) == "release:1.00:");

    EXPECT_TRUE(!anypsp::prx::vfs_has_disc());
    const auto program_folder = root / "ms0" / "PSP" / "GAME" / "HOMEBREW";
    fs::create_directories(program_folder);
    std::ofstream(program_folder / "EBOOT.PBP") << "x";
    anypsp::prx::vfs_drop_empty_program_folder();
    EXPECT_TRUE(fs::exists(program_folder / "EBOOT.PBP"));
    fs::remove(program_folder / "EBOOT.PBP");
    anypsp::prx::vfs_drop_empty_program_folder();
    EXPECT_TRUE(!fs::exists(program_folder) && fs::exists(program_folder.parent_path()));
    fs::create_directories(root / "disc0");
    std::ofstream(root / "disc0" / "UMD_DATA.BIN", std::ios::binary) << "TEST-00000|";
    EXPECT_TRUE(anypsp::prx::vfs_has_disc());
}

/// A module uses a variable of another one that is loaded later.
void late_module_tests(Program& program, const fs::path& root) {
    constexpr uint32_t kPath = 0x08900000, kInfo = 0x08900100, kText = 0x100, kVariable = 0x1014, kWholeAddress = 0x12C;
    auto offers = made_up_module();
    put_text(offers, kText + 0xA0, std::string("libUsed") + char{0}); // over a longer name
    put_text(offers, kText + 0xB0, "libNowhere");
    put_u32(offers, kText + 0xC4, 0x33333333);
    const auto load = [&](const std::string& name, const std::vector<uint8_t>& file) {
        std::ofstream(root / "ms0" / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        const std::string path = "ms0:/" + name;
        program.mem.write_block(kPath, path.c_str(), path.size() + 1);
        const uint32_t id = program.call("ModuleMgrForUser", "sceKernelLoadModule", {kPath, 0, 0});
        EXPECT_TRUE(id < 0x80000000u);
        program.mem.write_u32(kInfo, 96);
        EXPECT_EQ(program.call("ModuleMgrForUser", "sceKernelQueryModuleInfo", {id, kInfo}), 0u);
        return program.mem.read_u32(kInfo + 8); // where its first segment is
    };
    const uint32_t first = load("uses.prx", made_up_module());
    EXPECT_EQ(program.mem.read_u32(first + kWholeAddress), 0u);
    const uint32_t second = load("offers.prx", offers);
    EXPECT_TRUE(first != second);
    EXPECT_EQ(program.mem.read_u32(first + kWholeAddress), second + kVariable);
}

void console_tests(Program& program) {
    constexpr uint32_t kOut = 0x08900000, kEurope = 2, kNorthAmerica = 1, kFilm = 0x20;
    EXPECT_EQ(program.call("SysMemForKernel", "sceKernelGetModel", {}), 1u);
    EXPECT_EQ(program.call("sceChkreg_driver", "sceChkregGetPsCode", {kOut}), 0u);
    EXPECT_EQ(program.mem.read_u32(kOut), 0x00050001u);
    EXPECT_EQ(program.mem.read_u32(kOut + 4), 3u);
    EXPECT_EQ(program.call("sceChkreg_driver", "sceChkregCheckRegion", {0, kNorthAmerica}), 1u); // games run everywhere
    EXPECT_EQ(program.call("sceChkreg_driver", "sceChkregCheckRegion", {kFilm, kEurope}), 1u);
    EXPECT_EQ(program.call("sceChkreg_driver", "sceChkregCheckRegion", {kFilm, kNorthAmerica}), 0u);
    EXPECT_EQ(program.call("sceIdStorage_driver", "sceIdStorageLookup", {0x7ABC, 0, kOut, 4}), 0x80000025u);
    // The console's address, for the system information.
    EXPECT_EQ(program.call("sceIdStorage_driver", "sceIdStorageLookup", {0x44, 0, kOut, 6}), 0u);
    EXPECT_TRUE(anypsp::prx::adhoc::read_mac(program.mem, kOut) == anypsp::prx::adhoc::local_mac());

    for (const bool present : {false, true}) {
        anypsp::prx::set_disc_in_drive(present);
        EXPECT_EQ(program.call("sceUmdUser", "sceUmdCheckMedium", {}), present ? 1u : 0u);
        EXPECT_EQ(program.call("sceUmdUser", "sceUmdGetDriveStat", {}), present ? 0x12u : 1u);
    }
    EXPECT_EQ(anypsp::button_named("circle"), 0x2000u);
    EXPECT_EQ(anypsp::button_named("none of them"), 0u);
}

/// The internet browser names its parts without a folder, and wants one of them in the volatile memory.
void browser_part_tests(Program& program, const fs::path& root) {
    constexpr uint32_t kName = 0x08900200, kOptions = 0x08900300, kInfo = 0x08900400;
    constexpr uint32_t kLoad = 0x048BFC46, kUnload = 0x78A2FE0C; // sceUtilityAppletLoadModule, sceUtilityAppletUnloadModule
    const auto module = made_up_module();
    for (const char* folder : {"vsh/module", "kd"}) {
        fs::create_directories(root / "flash0" / folder);
        const std::string name = folder[0] == 'v' ? "part" : "driver";
        std::ofstream(root / "flash0" / folder / (name + ".prx"), std::ios::binary)
            .write(reinterpret_cast<const char*>(module.data()), static_cast<std::streamsize>(module.size()));
        program.mem.write_block(kName, name.c_str(), name.size() + 1);
        for (const uint32_t partition : {2u, 5u}) {
            const uint32_t options[] = {0x14, partition, partition, 0, 0x100};
            program.mem.write_block(kOptions, options, sizeof(options));
            const uint32_t id = program.call("sceUtility_private", kLoad, {kName, 0, kOptions});
            EXPECT_TRUE(id < 0x80000000u);
            program.mem.write_u32(kInfo, 0x60);
            EXPECT_EQ(program.call("ModuleMgrForUser", "sceKernelQueryModuleInfo", {id, kInfo}), 0u);
            const uint32_t address = program.mem.read_u32(kInfo + 8);
            EXPECT_EQ(address >= 0x08400000u && address < 0x08800000u, partition == 5u);
            EXPECT_EQ(program.call("sceUtility_private", kUnload, {id}), id);
        }
    }
    program.mem.write_block(kName, "nothing", 8);
    EXPECT_TRUE(program.call("sceUtility_private", kLoad, {kName, 0, 0}) != 0u);
}

void library_tests(Program& program, const fs::path& root) {
    // The program brings its own code for a library.
    const uint32_t nid = anypsp::nid::compute_nid("sceUmdCheckMedium");
    program.nids.set_aside("sceUmdUser");
    EXPECT_TRUE(program.nids.lookup("sceUmdUser", nid) == nullptr);
    EXPECT_TRUE(program.nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoOpen")) != nullptr);

    anypsp::DispatchTable table;
    EXPECT_TRUE(!table.do_without(program.ctx, "libMissing", 1));
    table.go_on_without_missing();
    EXPECT_TRUE(table.do_without(program.ctx, "libMissing", 1) && table.do_without(program.ctx, "libMissing", 1));

    // The program of a disc: when EBOOT.BIN is encrypted, BOOT.BIN takes its place. Other files do not get one.
    const auto module = made_up_module();
    const auto image = root / "disc.iso";
    const std::string encrypted = "~PSP" + std::string(60, 'x');
    std::ofstream(image, std::ios::binary) << disc_fixture::make_disc(
        {}, {{"EBOOT.BIN", encrypted}, {"BOOT.BIN", std::string(module.begin(), module.end())}, {"OTHER.BIN", encrypted}});
    anypsp::prx::set_disc_image(image.string());
    EXPECT_TRUE(anypsp::prx::vfs_disc_image() == image.string());
    constexpr uint32_t kPath = 0x08900000;
    const auto start = [&](const std::string& path) {
        program.mem.write_block(kPath, path.c_str(), path.size() + 1);
        program.ctx.halted = false;
        return program.call("LoadExecForUser", "sceKernelLoadExec", {kPath, 0});
    };
    EXPECT_EQ(start("disc0:/PSP_GAME/SYSDIR/OTHER.BIN"), 0x80020148u);
    EXPECT_TRUE(!anypsp::prx::next_program());
    EXPECT_EQ(start("disc0:/psp_game/sysdir/eboot.bin"), 0u);
    const auto& next = anypsp::prx::next_program();
    EXPECT_TRUE(next && next->checksum != 0 && next->path == "disc0:/psp_game/sysdir/eboot.bin");
    // The menu starts programs through one of several functions (uOFW loadexec.c).
    constexpr uint32_t kParameters = kPath + 0x100;
    for (uint32_t i = 0; i < 12; ++i) program.mem.write_u32(kParameters + i * 4u, i == 0 ? 48u : 0u);
    for (const uint32_t way : {0x061D9514u, 0xB7AB08DAu, 0x821BE114u, 0x1B97BDB3u}) {
        EXPECT_TRUE(program.call("LoadExecForKernel", way, {kPath, 0}) != 0u);
        program.ctx.halted = false;
        EXPECT_EQ(program.call("LoadExecForKernel", way, {kPath, kParameters}), 0u);
        EXPECT_TRUE(program.ctx.halted);
        program.ctx.halted = false;
    }
    anypsp::prx::set_vfs_root(root.string()); // takes the disc out again

    // A program started after others: the menu to come back to, its note, and the frames that have passed.
    std::vector<uint8_t> request;
    put_u32(request, 0, 5);  // the program's checksum
    put_u32(request, 8, 7);  // the menu's
    put_u32(request, 16, 9); // sizes of the path and of the note
    put_u32(request, 20, 3);
    put_u32(request, 24, 600);
    put_u32(request, 28, 0);
    const std::string rest = "ms0:/GAMEabcxy";
    const auto file = root / "request";
    for (const bool complete : {false, true}) {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(request.data()), static_cast<std::streamsize>(request.size()));
        if (complete) out << rest;
        out.close();
        try {
            anypsp::prx::take_start_request(file.string().c_str());
            EXPECT_TRUE(complete);
        } catch (const std::runtime_error&) {
            EXPECT_TRUE(!complete);
        }
    }
    const auto& taken = anypsp::prx::start_request();
    EXPECT_TRUE(taken && taken->checksum == 5 && taken->menu_checksum == 7 && taken->vblanks == 600);
    EXPECT_TRUE(taken && taken->path == "ms0:/GAME" && taken->menu_arguments == std::vector<uint8_t>({'a', 'b', 'c'}));
    EXPECT_TRUE(taken && taken->arguments == std::vector<uint8_t>({'x', 'y'}));

    // A disc that was changed before is in the drive of the next program as well.
    const std::string disc = (root / "second.iso").string();
    std::ofstream(disc, std::ios::binary) << disc_fixture::make_disc({{"DISC.TXT", "two"}}, {});
    put_u32(request, 28, static_cast<uint32_t>(disc.size()));
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(request.data()), static_cast<std::streamsize>(request.size()))
        << "ms0:/GAMEabc" << disc << "xy";
    anypsp::prx::take_start_request(file.string().c_str());
    EXPECT_TRUE(taken && taken->disc == disc && taken->arguments == std::vector<uint8_t>({'x', 'y'}));
    EXPECT_EQ(anypsp::prx::vfs_disc_image(), disc);
    anypsp::prx::set_disc_image({});
}

/// A made-up registry: DATE and SYSTEM in CONFIG, and XMB in SYSTEM. SYSTEM has two blocks.
void system_settings_tests(const fs::path& root) {
    std::vector<uint8_t> categories(0x5C + 256 * 58), values(5 * 512);
    const auto category = [&](uint32_t place, uint32_t parent, const std::string& name, std::initializer_list<uint32_t> blocks) {
        const size_t at = 0x5C + place * 58;
        put_u32(categories, at + 4, parent);
        put_text(categories, at + 14, name);
        put_u32(categories, at + 44, 0xFFFFFFFFu);
        for (size_t i = 0; const uint32_t block : blocks) {
            categories[at + 44 + i++] = static_cast<uint8_t>(block);
            categories[at + 44 + i++] = 0;
        }
    };
    const auto row = [&](size_t block, size_t number, uint8_t type, const std::string& name, uint32_t value) {
        const size_t at = block * 512 + number * 32;
        values[at] = type;
        put_text(values, at + 1, name);
        put_u32(values, at + 28, value);
    };
    category(7, 0xFFFF, "CONFIG", {0});
    category(9, 7, "DATE", {1});
    category(200, 7, "SYSTEM", {2, 4});
    category(255, 200, "XMB", {3});
    category(30, 7, "XMB", {1}); // of another category
    row(1, 1, 2, "time_format", 1);
    row(1, 2, 2, "language", 99);
    row(2, 1, 2, "owner_name", 5); // not a text
    row(2, 2, 3, "owner_name", 40u | 0x04u << 16 | 15u << 24);
    row(3, 15, 2, "language", 4);
    const std::string name = "A made-up name of more than 32 letters";
    for (size_t i = 0; i < name.size(); ++i) values[(i < 32 ? 2 * 512 + 15 * 32 : 4 * 512 - 32) + i] = static_cast<uint8_t>(name[i]);

    const auto found = anypsp::loader::read_system_settings(categories, values);
    EXPECT_TRUE(found.time_format == 1u && found.language == 4u && !found.date_format && !found.confirm_button);
    EXPECT_TRUE(found.nickname == name); // goes on in the next block
    for (const size_t size : {size_t{0}, size_t{0x60}, categories.size() - 58, categories.size() - 1}) {
        EXPECT_TRUE(!anypsp::loader::read_system_settings({categories.data(), size}, values).language || size > categories.size() - 58);
    }
    for (size_t size = 0; size < values.size(); size += 37) anypsp::loader::read_system_settings(categories, {values.data(), size}); // nothing outside

    // Games get them from their own console, or from the folder that the launcher names.
    fs::create_directories(root / "flash1" / "registry");
    const auto write = [](const fs::path& file, const std::vector<uint8_t>& data) {
        std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    };
    write(root / "flash1" / "registry" / "system.ireg", categories);
    write(root / "flash1" / "registry" / "system.dreg", values);
    fs::create_directories(root / "menu");
    write(root / "menu" / "system.ireg", categories);
    row(1, 1, 2, "time_format", 0);
    write(root / "menu" / "system.dreg", values);
    anypsp::GuestMemory mem;
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    const auto time_format = [&] {
        anypsp::CpuContext ctx;
        ctx.mem = &mem;
        ctx.r[4] = 5;
        ctx.r[5] = 0x08900000u;
        nids.lookup("sceUtility", anypsp::nid::compute_nid("sceUtilityGetSystemParamInt"))->handler(&ctx);
        return mem.read_u32(0x08900000u);
    };
    anypsp::prx::set_system_settings_folder("");
    EXPECT_EQ(time_format(), 1u);
    anypsp::prx::set_system_settings_folder((root / "menu").string());
    EXPECT_EQ(time_format(), 0u);
    fs::remove_all(root / "flash1");
    anypsp::prx::set_system_settings_folder("");
}

/// The menu sets the clock and the time zone. The computer's own clock stays, and the next program finds the same time.
void clock_tests(const fs::path& root) {
    constexpr uint32_t kTick = 0x08900000, kLocal = 0x08900010, kDate = 0x08900020, kMinute = 60000000, kHour = 60;
    const auto tick = [](Program& program, uint32_t address) {
        return program.mem.read_u32(address) | static_cast<uint64_t>(program.mem.read_u32(address + 4)) << 32;
    };
    constexpr uint32_t kSetCurrentTick = 0x929620CEu, kSetConf = 0xDFF30673u;
    // 2005-02-03 23:30 in UTC
    constexpr uint64_t kSet = (719162ull * 86400 + 1107473400ull) * 1000000;
    {
        Program program;
        program.mem.write_u32(kTick, static_cast<uint32_t>(kSet));
        program.mem.write_u32(kTick + 4, static_cast<uint32_t>(kSet >> 32));
        EXPECT_EQ(program.call("sceRtc_driver", kSetCurrentTick, {kTick}), 0u);
        EXPECT_TRUE(program.call("sceRtc_driver", kSetCurrentTick, {0}) != 0);
        EXPECT_EQ(program.call("sceRtc", "sceRtcGetLastAdjustedTime", {kLocal}), 0u);
        EXPECT_EQ(tick(program, kLocal), kSet);
        EXPECT_EQ(program.call("sceRtc_driver", kSetConf, {0, 0, static_cast<uint32_t>(-5 * 60), kHour}), 0u);
        program.call("sceRtc", "sceRtcConvertUtcToLocalTime", {kTick, kLocal});
        EXPECT_EQ(kSet - tick(program, kLocal), 4ull * kHour * kMinute);
        program.call("sceRtc", "sceRtcConvertLocalTimeToUTC", {kLocal, kLocal});
        EXPECT_EQ(tick(program, kLocal), kSet);
    }
    anypsp::host_date_set_shift(0);
    Program next;
    next.call("sceRtc", "sceRtcGetCurrentTick", {kTick});
    EXPECT_TRUE(tick(next, kTick) - kSet < kMinute);
    next.call("sceRtc", "sceRtcGetLastAdjustedTime", {kTick});
    EXPECT_EQ(tick(next, kTick), kSet);
    EXPECT_EQ(next.call("sceRtc_driver", kSetConf, {0, 0, 60, 0}), 0u);
    next.call("sceRtc", "sceRtcGetCurrentClockLocalTime", {kDate});
    EXPECT_EQ(next.mem.read_u32(kDate), 2005u | 2u << 16);
    EXPECT_EQ(next.mem.read_u32(kDate + 4), 4u); // the next day, at 0:30
    fs::remove(root / "flash1" / "registry" / "anypsp_clock.txt");
    anypsp::host_date_set_shift(0);
}

/// The drive says what kind of disc is in it.
void disc_type_tests(const fs::path& root) {
    Program program;
    constexpr uint32_t kInfo = 0x08900000;
    const auto type = [&] {
        program.mem.write_u32(kInfo, 8);
        EXPECT_EQ(program.call("sceUmdUser", "sceUmdGetDiscInfo", {kInfo}), 0u);
        return program.mem.read_u32(kInfo + 4);
    };
    EXPECT_EQ(type(), 0x10u); // programs without a disc have always been told that there is a game
    fs::create_directories(root / "disc0" / "UMD_VIDEO");
    EXPECT_EQ(type(), 0x20u);
    fs::create_directories(root / "disc0" / "PSP_GAME");
    EXPECT_EQ(type(), 0x30u);
    fs::remove_all(root / "disc0");
}

void impose_tests() {
    Program program;
    const auto set = [&](uint32_t what, uint32_t value) { return program.call("sceImpose_driver", 0x3C318569u, {what, value}); };
    const auto changes = [&] { return program.call("sceImpose_driver", 0x55864BD7u, {}); };
    changes();
    EXPECT_EQ(set(0x20, 1), 0u); // the time format
    EXPECT_EQ(changes(), 0x20u);
    EXPECT_EQ(changes(), 0u);
    for (const uint32_t number : {0x80000001u, 0x80000004u}) { // not the volume and the equalizer
        EXPECT_EQ(set(number, 1), 0u);
        EXPECT_EQ(changes(), 0u);
    }
    set(0x20, 0);
    changes();
}

} // namespace

void run_menu_tests() {
    start_list_tests();
    variable_tests();
    impose_tests();
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("anypsp-menu-test-" + std::to_string(suffix));
    fs::create_directories(root);
    anypsp::prx::set_vfs_root(root.string());
    system_settings_tests(root);
    disc_type_tests(root);
    clock_tests(root);
    Program program;
    network_helper_tests(program);
    file_tests(program, root);
    late_module_tests(program, root);
    console_tests(program);
    browser_part_tests(program, root);
    library_tests(program, root);
    anypsp::prx::set_vfs_root("");
    std::error_code ignored;
    fs::remove_all(root, ignored);
}
