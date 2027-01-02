#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceUtility/dialog_screen.hpp"
#include "libs/prx/sceUtility/on_screen_keyboard.hpp"
#include "libs/prx/sceUtility/original_screen.hpp"
#include "libs/prx/sceUtility/savedata.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "gpu/texture_files.hpp"
#include "media/resource_file.hpp"
#include "loader/param_sfo.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <bit>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace anypsp::prx;
using anypsp::loader::ParamSfo;

constexpr uint32_t kParam = 0x08900000u;
constexpr uint32_t kData = 0x08910000u;
constexpr uint32_t kList = 0x08920000u;
constexpr uint32_t kEntries = 0x08930000u;
constexpr uint32_t kNone = 0, kRunning = 2, kFinished = 3;

struct Fixture {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    fs::path root;

    Fixture() {
        register_all_prx_modules(nids);
        ctx.mem = &mem;
        ctx.nids = &nids;
        ctx.r[29] = 0x09000000u;
        const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
        root = fs::temp_directory_path() / ("anypsp-dialog-test-" + std::to_string(suffix));
        set_vfs_root(root.string());
    }
    ~Fixture() {
        set_vfs_root("");
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    uint32_t call(const std::string& name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        const auto* entry = nids.lookup("sceUtility", anypsp::nid::compute_nid("sceUtility" + name));
        EXPECT_TRUE(entry && entry->handler);
        if (!entry || !entry->handler) return 0xffffffffu;
        ctx.r[4] = a;
        ctx.r[5] = b;
        ctx.r[6] = c;
        entry->handler(&ctx);
        return ctx.r[2];
    }
    void clear(uint32_t addr, size_t size) { std::fill_n(mem.host_ptr(addr, size), size, uint8_t{0}); }
    void text(uint32_t addr, const std::string& value) { mem.write_block(addr, value.c_str(), value.size() + 1); }

    /// Updates a started dialog until it has finished, pressing `buttons` every other time.
    uint32_t finish(const std::string& type, uint32_t buttons = 0) {
        int updates = 0;
        while (call(type + "GetStatus") == kRunning && updates < 1000) {
            set_ctrl_state(updates++ % 2 == 1 ? buttons : 0u);
            call(type + "Update", 1);
        }
        set_ctrl_state(0);
        EXPECT_EQ(call(type + "GetStatus"), kFinished);
        EXPECT_EQ(call(type + "ShutdownStart"), 0u);
        EXPECT_EQ(call(type + "GetStatus"), kNone);
        return mem.read_u32(kParam + 28);
    }

    /// Fills the parameters of a save of the made-up game TEST00001.
    void save_param(uint32_t mode, const std::string& save, const std::string& data = "") {
        clear(kParam, 1536);
        mem.write_u32(kParam, 1536);
        mem.write_u32(kParam + 8, 1);
        mem.write_u32(kParam + 48, mode);
        text(kParam + 60, "TEST00001");
        text(kParam + 76, save);
        text(kParam + 100, "DATA.BIN");
        clear(kData, 64);
        text(kData, data);
        mem.write_u32(kParam + 116, kData);
        mem.write_u32(kParam + 120, 64);
        mem.write_u32(kParam + 124, static_cast<uint32_t>(data.size()));
        text(kParam + 128, "Test game");
        text(kParam + 256, "Slot " + save);
        text(kParam + 1500, "0123456789abcde");
    }
    uint32_t run_save(uint32_t buttons = 0) {
        EXPECT_EQ(call("SavedataInitStart", kParam), 0u);
        return finish("Savedata", buttons);
    }
    fs::path folder(const std::string& save) const { return root / "ms0/PSP/SAVEDATA" / ("TEST00001" + save); }
};

void sfo_tests() {
    ParamSfo sfo;
    sfo.set_text("TITLE", "A title", 128);
    sfo.set_number("PARENTAL_LEVEL", 5);
    sfo.set_binary("SAVEDATA_PARAMS", {0x41, 0, 7});
    auto bytes = sfo.serialize();
    const auto copy = ParamSfo::parse(bytes);
    EXPECT_TRUE(copy.has_value());
    if (!copy) return;
    EXPECT_EQ(copy->text("TITLE"), std::string("A title"));
    EXPECT_EQ(copy->binary("SAVEDATA_PARAMS"), (std::vector<uint8_t>{0x41, 0, 7}));
    EXPECT_EQ(copy->binary("PARENTAL_LEVEL"), (std::vector<uint8_t>{5, 0, 0, 0}));
    EXPECT_EQ(copy->text("MISSING"), std::string());
    EXPECT_EQ(copy->serialize(), bytes);
    // No cut or changed file may be read beyond its end.
    for (size_t size = 0; size < bytes.size(); ++size) (void)ParamSfo::parse(std::span(bytes).first(size));
    for (size_t at = 0; at < 68; ++at) {
        auto damaged = bytes;
        damaged[at] = 0xff;
        (void)ParamSfo::parse(damaged);
    }
    EXPECT_TRUE(!ParamSfo::parse(std::span(bytes).first(19)));
}

void savedata_tests(Fixture& f) {
    auto& m = f.mem;
    // Save and load without questions.
    f.save_param(1, "A", "first");
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_TRUE(fs::is_regular_file(f.folder("A") / "DATA.BIN"));
    EXPECT_TRUE(fs::is_regular_file(f.folder("A") / "PARAM.SFO"));
    f.save_param(0, "A");
    f.clear(kParam + 256, 128);
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_EQ(m.read_cstr(kData), std::string("first"));
    EXPECT_EQ(m.read_u32(kParam + 124), 5u);
    EXPECT_EQ(m.read_cstr(kParam + 256), std::string("Slot A"));
    f.save_param(0, "B");
    EXPECT_EQ(f.run_save(), 0x80110307u);

    // Protected files need the same key, and plain reading refuses them.
    f.save_param(0, "A");
    m.write_u8(kParam + 1500, 'x');
    EXPECT_EQ(f.run_save(), 0x80110306u);
    f.save_param(16, "A");
    EXPECT_EQ(f.run_save(), 0x80110326u);
    f.clear(kParam + 1500, 16);
    m.write_u32(kParam + 48, 1);
    EXPECT_EQ(f.run_save(), 0x80110388u);

    // A second, unprotected file; both are listed.
    f.save_param(18, "A", "plain");
    f.text(kParam + 100, "OTHER.BIN");
    EXPECT_EQ(f.run_save(), 0u);
    f.save_param(12, "A");
    f.clear(kList, 64);
    for (uint32_t i = 0; i < 3; ++i) {
        m.write_u32(kList + i * 4, 4);
        m.write_u32(kList + 24 + i * 4, kEntries + i * 0x1000);
    }
    m.write_u32(kParam + 1528, kList);
    EXPECT_EQ(f.run_save(), 0u);
    const char* const files[] = {"DATA.BIN", "OTHER.BIN", "PARAM.SFO"};
    for (uint32_t i = 0; i < 3; ++i) {
        EXPECT_EQ(m.read_u32(kList + 12 + i * 4), 1u);
        EXPECT_EQ(m.read_cstr(kEntries + i * 0x1000 + 64), std::string(files[i]));
    }
    EXPECT_EQ(m.read_u32(kEntries + 8), 5u);

    // The list of saves, with wildcards.
    f.save_param(13, "A2", "second");
    EXPECT_EQ(f.run_save(), 0u);
    for (const auto& [pattern, count] : {std::pair{"<>", 2u}, {"A", 1u}, {"A?", 1u}, {"A*", 2u}, {"B*", 0u}}) {
        f.save_param(11, pattern);
        m.write_u32(kList, 10);
        m.write_u32(kList + 8, kEntries);
        m.write_u32(kParam + 1524, kList);
        EXPECT_EQ(f.run_save(), 0u);
        EXPECT_EQ(m.read_u32(kList + 4), count);
    }

    // Sizes: three files and the folder take a cluster each.
    f.save_param(8, "A", "12345");
    f.clear(kList, 256);
    m.write_u32(kParam + 1488, kList);
    m.write_u32(kParam + 1492, kList + 64);
    m.write_u32(kParam + 1496, kList + 128);
    f.text(kList + 64, "TEST00001");
    f.text(kList + 80, "A");
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_EQ(m.read_u32(kList), 0x8000u);
    EXPECT_EQ(m.read_u32(kList + 64 + 36), 4u);
    EXPECT_EQ(m.read_cstr(kList + 64 + 44), std::string("128 KB"));
    EXPECT_EQ(m.read_u32(kList + 128), 3u);

    // The user picks the second save of a list, which then becomes the current one.
    f.save_param(4, "");
    f.text(kList, "A");
    f.text(kList + 20, "A2");
    m.write_u8(kList + 40, 0);
    m.write_u32(kParam + 96, kList);
    EXPECT_EQ(f.call("SavedataInitStart", kParam), 0u);
    EXPECT_EQ(f.call("SavedataGetStatus"), kRunning);
    set_ctrl_state(PSP_CTRL_DOWN);
    f.call("SavedataUpdate", 1);
    set_ctrl_state(0);
    f.call("SavedataUpdate", 1);
    EXPECT_EQ(f.finish("Savedata", PSP_CTRL_CROSS), 0u);
    EXPECT_EQ(m.read_cstr(kData), std::string("second"));
    EXPECT_EQ(m.read_cstr(kParam + 76), std::string("A2"));

    // A program gets the pictures it has room for, and nothing of data that it has no room for.
    f.save_param(1, "P", "twelve bytes");
    f.mem.write_block(0x08a80000u, "picture", 7);
    f.mem.write_u32(kParam + 1412, 0x08a80000u);
    f.mem.write_u32(kParam + 1416, 7);
    f.mem.write_u32(kParam + 1420, 7);
    EXPECT_EQ(f.run_save(), 0u);
    f.save_param(0, "P");
    f.mem.write_u32(kParam + 1412, 0x08a80100u);
    f.mem.write_u32(kParam + 1416, 4);
    f.mem.write_u32(kParam + 1420, 0);
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_EQ(f.mem.read_u32(kParam + 124), 12u);
    EXPECT_EQ(f.mem.read_u32(kParam + 52), 1021u);
    EXPECT_EQ(f.mem.read_u32(kParam + 1420), 4u);
    EXPECT_EQ(f.mem.read_cstr(0x08a80100u), std::string("pict"));
    f.mem.write_u32(kParam + 120, 11);
    EXPECT_EQ(f.run_save(), 0x80110306u);
    EXPECT_EQ(f.mem.read_u32(kParam + 124), 0u);
    fs::remove_all(f.folder("P"));

    // Without a save the dialog says so, until the user goes back.
    f.save_param(2, "B");
    EXPECT_EQ(f.call("SavedataInitStart", kParam), 0u);
    EXPECT_EQ(f.call("SavedataGetStatus"), kRunning);
    for (const uint32_t button : {0u, uint32_t{PSP_CTRL_CROSS}, 0u}) {
        set_ctrl_state(button);
        f.call("SavedataUpdate", 1);
        EXPECT_EQ(f.call("SavedataGetStatus"), kRunning);
        EXPECT_TRUE(dialog_shown());
    }
    EXPECT_EQ(f.finish("Savedata", PSP_CTRL_CIRCLE), 0x80110307u);
    EXPECT_TRUE(!dialog_shown());

    // Leaving the question changes nothing.
    f.save_param(3, "A", "newer");
    EXPECT_EQ(f.run_save(PSP_CTRL_CIRCLE), 1u);
    f.save_param(0, "A");
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_EQ(m.read_cstr(kData), std::string("first"));

    // Without a user nothing is deleted; with one it is.
    f.save_param(10, "A2");
    EXPECT_EQ(f.run_save(), 1u);
    EXPECT_TRUE(fs::exists(f.folder("A2")));
    f.save_param(13, "A3", "third");
    EXPECT_EQ(f.run_save(), 0u);
    f.save_param(6, "A3");
    EXPECT_EQ(f.run_save(PSP_CTRL_LEFT | PSP_CTRL_CROSS), 0x80110347u); // "No" is the default
    EXPECT_TRUE(!fs::exists(f.folder("A3")));

    // Names cannot leave the save folder.
    std::ofstream(f.root / "ms0/keep.txt") << "x";
    for (const char* name : {"/../../../keep", "\\..\\x", "..", "a:b"}) {
        f.save_param(1, name, "x");
        const uint32_t result = f.run_save();
        EXPECT_TRUE(result == 0x80110388u || std::string(name) == "..");
        f.save_param(10, name);
        f.run_save();
    }
    f.save_param(18, "A", "x");
    f.text(kParam + 100, "../../k.txt");
    EXPECT_EQ(f.run_save(), 0x80110328u);
    EXPECT_TRUE(fs::exists(f.root / "ms0/keep.txt"));
    EXPECT_TRUE(fs::exists(f.folder("A")));

    // Damaged and missing parts.
    fs::remove(f.folder("A") / "DATA.BIN");
    f.save_param(0, "A");
    EXPECT_EQ(f.run_save(), 0x80110309u);
    std::ofstream(f.folder("A") / "PARAM.SFO", std::ios::binary) << "broken";
    f.save_param(0, "A");
    EXPECT_EQ(f.run_save(), 0x80110306u);
    f.save_param(20, "A2");
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_TRUE(!fs::exists(f.folder("A2") / "DATA.BIN"));
    for (const char* name : {"A", "A2"}) {
        f.save_param(9, name);
        EXPECT_EQ(f.run_save(), 0u);
        EXPECT_TRUE(!fs::exists(f.folder(name)));
        EXPECT_EQ(f.run_save(), 0x80110347u);
    }
}

/// The same questions as above, with somebody who answers them.
void save_menu_tests(Fixture& f) {
    const auto passes = [](uint32_t vblanks) { const_cast<DisplayState&>(get_display_state()).vblank_count += vblanks; };
    f.save_param(13, "M1", "one");
    EXPECT_EQ(f.run_save(), 0u);
    const auto list = [&](uint32_t mode) {
        f.save_param(mode, "", "two");
        f.text(kList, "M1");
        f.text(kList + 20, "M2");
        f.mem.write_u8(kList + 40, 0);
        f.mem.write_u32(kParam + 96, kList);
    };

    // Saving over something: "No" comes first and leads back to the list, "Yes" takes a moment.
    list(5);
    SavedataDialog save(&f.ctx, kParam, Unattended::Wait);
    const auto press = [&](uint32_t button) { return save.update(&f.ctx, button); };
    EXPECT_TRUE(!press(0) && !press(PSP_CTRL_UP) && !press(PSP_CTRL_CROSS)); // the question
    EXPECT_TRUE(!press(PSP_CTRL_CROSS));                                     // "No"
    EXPECT_TRUE(!press(PSP_CTRL_CROSS) && !press(PSP_CTRL_CIRCLE));          // asked again and left again
    EXPECT_TRUE(!press(PSP_CTRL_CROSS) && !press(PSP_CTRL_LEFT | PSP_CTRL_CROSS));
    EXPECT_TRUE(!press(PSP_CTRL_CIRCLE) && !press(0)); // cannot be stopped now
    std::ifstream before(f.folder("M1") / "PARAM.SFO", std::ios::binary);
    EXPECT_TRUE(before.good());
    before.close();
    passes(600);
    EXPECT_TRUE(!press(0) && !press(PSP_CTRL_CROSS)); // "completed", which only the other button closes
    EXPECT_TRUE(dialog_shown());
    EXPECT_TRUE(press(PSP_CTRL_CIRCLE) == std::optional<uint32_t>(0u));
    EXPECT_TRUE(!dialog_shown());
    f.save_param(0, "M1");
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_EQ(f.mem.read_cstr(kData), std::string("two"));

    // Leaving the list ends it. A question without a list ends with "No" too.
    list(4);
    SavedataDialog load(&f.ctx, kParam, Unattended::Wait);
    EXPECT_TRUE(!load.update(&f.ctx, 0));
    EXPECT_TRUE(load.update(&f.ctx, PSP_CTRL_CIRCLE) == std::optional<uint32_t>(1u));
    f.save_param(2, "M1");
    SavedataDialog one(&f.ctx, kParam, Unattended::Wait);
    EXPECT_TRUE(!one.update(&f.ctx, 0) && !one.update(&f.ctx, PSP_CTRL_RIGHT));
    EXPECT_TRUE(one.update(&f.ctx, PSP_CTRL_CROSS) == std::optional<uint32_t>(1u));
    f.save_param(9, "M1");
    EXPECT_EQ(f.run_save(), 0u);
}

/// Two programs with one memory stick, as on a PSP.
void shared_stick_tests(Fixture& f) {
    const auto write = [](const fs::path& path) {
        fs::create_directories(path.parent_path());
        std::ofstream(path) << path.filename().string();
    };
    const fs::path shared = f.root / "shared", other = f.root / "other";
    write(shared / "flash0" / "font" / "x.pgf");
    write(other / "ms0" / "PSP" / "GAME" / "HOMEBREW" / "own.txt");
    set_system_folder(shared.string());
    set_vfs_root(f.root.string());
    f.save_param(1, "S", "shared");
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_TRUE(fs::exists(shared / "ms0" / "PSP" / "SAVEDATA" / "TEST00001S" / "PARAM.SFO") && !fs::exists(f.folder("S")));

    set_vfs_root(other.string());
    f.save_param(0, "S");
    EXPECT_EQ(f.run_save(), 0u);
    EXPECT_EQ(f.mem.read_cstr(kData), std::string("shared"));
    std::vector<uint8_t> data;
    EXPECT_EQ(vfs_read_file("flash0:/font/x.pgf", data), 0u);
    EXPECT_EQ(vfs_read_file("ms0:/PSP/SAVEDATA/TEST00001S/PARAM.SFO", data), 0u);
    EXPECT_EQ(vfs_read_file("ms0:/psp/game/homebrew/own.txt", data), 0u); // stays the program's own
    EXPECT_EQ(vfs_read_file("own.txt", data), 0x8002032Cu); // nobody chose a folder
    EXPECT_TRUE(vfs_read_file("ms0:/PSP/GAME/HOMEBREW/../../SAVEDATA/TEST00001S/PARAM.SFO", data) == 0u);
    EXPECT_TRUE(vfs_read_file("ms0:/../font/x.pgf", data) != 0u);
    set_system_folder("");
    set_vfs_root(f.root.string());
}

void message_param(Fixture& f, uint32_t options) {
    f.clear(kParam, 708);
    f.mem.write_u32(kParam, 708);
    f.mem.write_u32(kParam + 8, 1);
    f.mem.write_u32(kParam + 52, 1);
    f.text(kParam + 60, "Continue?");
    f.mem.write_u32(kParam + 572, options);
}

void dialog_tests(Fixture& f) {
    constexpr uint32_t kInvalidStatus = 0x80110001u, kInvalidSize = 0x80110004u, kWrongType = 0x80110005u;
    f.clear(kParam, 0x800);
    EXPECT_EQ(f.call("MsgDialogInitStart", kParam), kInvalidSize);
    EXPECT_EQ(f.call("HtmlViewerInitStart", kParam), kInvalidSize);

    message_param(f, 0x11);
    EXPECT_EQ(f.call("MsgDialogInitStart", kParam), 0u);
    EXPECT_EQ(f.call("MsgDialogInitStart", kParam), kInvalidStatus);
    EXPECT_EQ(f.call("SavedataInitStart", kParam), kInvalidStatus);
    EXPECT_EQ(f.call("SavedataGetStatus"), kWrongType);
    EXPECT_EQ(f.call("MsgDialogShutdownStart"), kInvalidStatus);
    EXPECT_EQ(f.finish("MsgDialog", PSP_CTRL_CROSS), 0u);
    EXPECT_EQ(f.mem.read_u32(kParam + 576), 1u); // yes
    EXPECT_EQ(f.call("MsgDialogUpdate", 1), kInvalidStatus);

    const auto answer = [&](uint32_t options, uint32_t button) {
        message_param(f, options);
        EXPECT_EQ(f.call("MsgDialogInitStart", kParam), 0u);
        f.finish("MsgDialog", button);
        return f.mem.read_u32(kParam + 576);
    };
    EXPECT_EQ(answer(0x111, PSP_CTRL_CROSS), 2u);  // "no" is the default
    EXPECT_EQ(answer(0x11, PSP_CTRL_CIRCLE), 3u);  // back
    EXPECT_EQ(answer(0x11, 0), 1u);                // nobody there
    message_param(f, 0x201);
    EXPECT_EQ(f.call("MsgDialogInitStart", kParam), 0u);
    f.finish("MsgDialog");
    EXPECT_EQ(f.mem.read_u32(kParam + 48), 0x80110501u);

    // Dialogs without a counterpart here end as if the user had left them.
    f.clear(kParam, 0x44);
    f.mem.write_u32(kParam, 0x44);
    EXPECT_EQ(f.call("NetconfInitStart", kParam), 0u);
    EXPECT_EQ(f.finish("Netconf"), 1u);

    // Keyboard: one field with room for 5 characters.
    const auto enter = [&](const std::string& before, const std::string& typed) {
        f.clear(kParam, 0x40);
        f.clear(kList, 0x400);
        f.mem.write_u32(kParam, 0x40);
        f.mem.write_u32(kParam + 8, 1); // Cross confirms
        f.mem.write_u32(kParam + 48, 1);
        f.mem.write_u32(kParam + 52, kList);
        f.mem.write_u32(kList + 32, kList + 0x100);
        f.mem.write_u32(kList + 36, 6);
        f.mem.write_u32(kList + 40, kList + 0x200);
        for (size_t i = 0; i < before.size(); ++i) f.mem.write_u16(kList + 0x100 + static_cast<uint32_t>(i * 2), before[i]);
        set_osk_text(typed);
        EXPECT_EQ(f.call("OskInitStart", kParam), 0u);
        EXPECT_EQ(f.finish("Osk"), 0u);
        std::string result;
        for (uint32_t at = kList + 0x200; f.mem.read_u16(at) != 0; at += 2) result += static_cast<char>(f.mem.read_u16(at));
        return result + (f.mem.read_u32(kList + 44) == 2 ? " confirmed" : "");
    };
    EXPECT_EQ(enter("", "Anna"), std::string("Anna confirmed"));
    EXPECT_EQ(enter("Bob", "Christine"), std::string("Chris confirmed"));
    EXPECT_EQ(enter("Bob", ""), std::string("Bob confirmed")); // accepted as it was

    // With the buttons: ".@1" is selected first.
    enter("Bo", "");
    EXPECT_EQ(f.call("OskInitStart", kParam), 0u);
    EXPECT_EQ(f.call("OskGetStatus"), kRunning);
    for (const uint32_t button : {PSP_CTRL_RIGHT, PSP_CTRL_CROSS, PSP_CTRL_CROSS, PSP_CTRL_START, PSP_CTRL_START}) {
        for (const uint32_t held : {button, 0u}) {
            set_ctrl_state(held);
            f.call("OskUpdate", 1);
        }
    }
    EXPECT_EQ(f.finish("Osk"), 0u);
    EXPECT_EQ(f.mem.read_u16(kList + 0x204), static_cast<uint16_t>('b'));
    EXPECT_EQ(f.mem.read_u16(kList + 0x206), 0u);
}

/// The steps of Sony's instruction manual, and what it says about each key.
void keyboard_tests() {
    OnScreenKeyboard k;
    const auto press = [&](std::initializer_list<uint32_t> buttons) {
        DialogAnswer answer = DialogAnswer::Pending;
        for (const uint32_t button : buttons) {
            answer = k.update(button, true);
            k.update(0, true);
        }
        return answer;
    };
    constexpr uint32_t X = PSP_CTRL_CROSS, O = PSP_CTRL_CIRCLE, Up = PSP_CTRL_UP, Down = PSP_CTRL_DOWN, Left = PSP_CTRL_LEFT,
                       Right = PSP_CTRL_RIGHT, L = PSP_CTRL_LTRIGGER, R = PSP_CTRL_RTRIGGER;
    k.open(u"", 20, 1, X); // Cross is still held from the game
    k.update(X, true);
    EXPECT_TRUE(k.text().empty());
    k.update(0, true);
    press({Right, Right, X, X});
    EXPECT_TRUE(k.text() == u"e");
    press({X});
    EXPECT_TRUE(k.text() == u"f");
    press({X});
    EXPECT_TRUE(k.text() == u"D"); // capitals follow, then the digit
    press({X, X});
    press({Down, Down, Left, X, X});
    EXPECT_TRUE(k.text() == u"Fu");
    press({Up, Right, X, X});
    EXPECT_TRUE(k.text() == u"Fun");
    press({Up, Up, Up, Left, Left, Left});
    EXPECT_EQ(k.picture(u"", true).selected, 0u); // Space
    EXPECT_EQ(press({Right, X}), DialogAnswer::Pending); // Enter confirms the letter first
    EXPECT_EQ(press({X}), DialogAnswer::Confirm);

    // The same key again after R types another letter. a/A changes the last one and those after it.
    k.open(u"", 20, 1, 0);
    press({Right});
    EXPECT_EQ(k.picture(u"", true).choices.size(), 7u); // a b c A B C 2
    press({X, R, X});
    EXPECT_TRUE(k.text() == u"aa");
    press({Down, Down, Down, Left, X});
    EXPECT_TRUE(k.text() == u"aA");
    press({Right, X, X, X}); // "/=0"
    EXPECT_TRUE(k.text() == u"aA0");
    press({X});
    EXPECT_TRUE(k.text() == u"aA/");
    EXPECT_EQ(press({O}), DialogAnswer::Pending); // only that one
    EXPECT_TRUE(k.text() == u"aA");
    press({PSP_CTRL_TRIANGLE, L, L, PSP_CTRL_SQUARE});
    EXPECT_TRUE(k.text() == u"A ");
    press({PSP_CTRL_SELECT, Right, X, X}); // numbers only
    EXPECT_TRUE(k.text() == u"22A ");
    EXPECT_EQ(press({O}), DialogAnswer::Cancel);

    // Web addresses: whole shortcuts that go and come as one.
    k.open(u"", 12, 1, 0);
    press({PSP_CTRL_SELECT, PSP_CTRL_SELECT, Down, Down, Down, X});
    EXPECT_TRUE(k.mode() == OnScreenKeyboard::Mode::Web && k.text() == u"http://");
    press({Right, Right, X});
    EXPECT_TRUE(k.text() == u"http://.com");
    press({Up, Up, Up, Left, X, X, X, X, X}); // one more fits: a b c 2, and nothing longer
    EXPECT_TRUE(k.text() == u"http://.coma");
    k.open(u"", 12, 1, 0);
    press({PSP_CTRL_SELECT, PSP_CTRL_SELECT, Right, X, X, X, X, X});
    EXPECT_TRUE(k.text() == u".ac");
    press({O});
    EXPECT_TRUE(k.text().empty());

    // The full-size layout. Shift is for one letter, Caps for all that follow.
    press({PSP_CTRL_SELECT, Down, X, Down, Down, Down, X, Up, Up, Up, X, X});
    EXPECT_TRUE(k.mode() == OnScreenKeyboard::Mode::FullSize && k.text() == u"qQq");
    press({Down, Down, Down, Right, X, Up, X, X});
    EXPECT_TRUE(k.text() == u"qQqXX");
    press({PSP_CTRL_SELECT});
    EXPECT_TRUE(k.mode() == OnScreenKeyboard::Mode::Letters);

    // What the program allows.
    k.open(u"", 20, 1, 0, kOskDigits);
    press({PSP_CTRL_SELECT, Right, X});
    k.type(u'x');
    EXPECT_TRUE(k.text() == u"2");
    k.open(u"", 20, 1, 0, kOskCapitals);
    press({Right, X});
    EXPECT_TRUE(k.text() == u"A");
    k.open(u"", 20, 1, 0, kOskSmall); // still with capitals and symbols, but neither numbers only nor web addresses
    EXPECT_EQ(k.picture(u"", true).choices.size(), 3u);
    press({PSP_CTRL_SELECT});
    EXPECT_TRUE(k.mode() == OnScreenKeyboard::Mode::FullSize);
    k.open(u"", 20, 1, 0, 0x1000); // Japanese only, which is not there
    press({Right, X});
    EXPECT_TRUE(k.text() == u"a");

    // Lines and their limit, the limit of characters, and the picture with help.
    k.open(u"ab", 6, 2, 0);
    press({Down, Down, Down, Right, Right, X, X});
    EXPECT_TRUE(k.text() == u"ab\n");
    k.type(u'c');
    press({Up, Up, Up, Up, Left, Left, Left, X}); // the key for the line above
    k.type(u'd');
    EXPECT_TRUE(k.text() == u"adb\nc");
    k.type(u'e');
    k.type(u'f');
    EXPECT_TRUE(k.text() == u"adeb\nc");
    std::vector<uint32_t> picture(480 * 272, 0xffffffffu);
    show_keyboard(k.picture(u"Name", true));
    EXPECT_TRUE(dialog_shown());
    draw_dialog(picture.data(), 480, 272);
    const auto keys = picture;
    EXPECT_EQ(picture[0], 0xffffffffu); // the program's picture stays around the keys
    press({Right, Right, Right, Right, X});
    show_keyboard(k.picture(u"Name", true));
    std::fill(picture.begin(), picture.end(), 0xffffffffu);
    draw_dialog(picture.data(), 480, 272);
    EXPECT_TRUE(k.picture(u"", true).help && picture != keys);
    press({O}); // closes only the help
    EXPECT_TRUE(!k.picture(u"", true).help);
    hide_dialog();
}

/// Calls a function of any library.
uint32_t call_in(Fixture& f, const char* library, uint32_t nid, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
    const auto* entry = f.nids.lookup(library, nid);
    EXPECT_TRUE(entry && entry->handler);
    if (!entry || !entry->handler) return 0xffffffffu;
    f.ctx.r[4] = a;
    f.ctx.r[5] = b;
    f.ctx.r[6] = c;
    entry->handler(&f.ctx);
    return f.ctx.r[2];
}

/// Making and joining a group. Nothing runs here but the calls, so the requests stay open.
void group_tests(Fixture& f) {
    constexpr uint32_t kBusy = 0x80410b10u;
    const auto start = [&](uint32_t action) {
        f.clear(kParam, 0x44);
        f.mem.write_u32(kParam, 0x44);
        f.mem.write_u32(kParam + 8, 1);
        f.mem.write_u32(kParam + 48, action);
        f.mem.write_u32(kParam + 52, kData);
        f.text(kData, "GROUP1");
        f.clear(kList, 16);
        EXPECT_EQ(call_in(f, "sceNetAdhocctl", anypsp::nid::compute_nid("sceNetAdhocctlInit"), 0x2000, 0x30, kList), 0u);
        EXPECT_EQ(f.call("NetconfInitStart", kParam), 0u);
        EXPECT_EQ(f.call("NetconfGetStatus"), kRunning);
        for (int i = 0; i < 3; ++i) EXPECT_EQ(f.call("NetconfUpdate", 1), 0u);
        EXPECT_EQ(f.call("NetconfGetStatus"), kRunning);
        EXPECT_EQ(call_in(f, "sceNetAdhocctl", anypsp::nid::compute_nid("sceNetAdhocctlScan")), kBusy); // it asked for something
    };
    start(4);
    adhoc::GroupName name{'G', 'R', 'O', 'U', 'P', '1'};
    adhoc::enter_group(adhoc::new_group(name, adhoc::GroupMode::Normal));
    EXPECT_EQ(f.finish("Netconf"), 0u);
    EXPECT_EQ(call_in(f, "sceNetAdhocctl", anypsp::nid::compute_nid("sceNetAdhocctlTerm")), 0u);
    start(5); // nobody has made the group
    EXPECT_EQ(f.finish("Netconf", PSP_CTRL_CIRCLE), 1u);
    EXPECT_EQ(call_in(f, "sceNetAdhocctl", anypsp::nid::compute_nid("sceNetAdhocctlTerm")), 0u);
}

void install_tests(Fixture& f) {
    const auto install = [&](uint32_t mode) {
        f.clear(kParam, 0x598);
        f.mem.write_u32(kParam, 0x598);
        f.mem.write_u32(kParam + 8, 1);
        f.mem.write_u32(kParam + 48, mode);
        f.text(kParam + 52, "TEST00001");
        f.text(kParam + 68, "INSTALL");
        f.text(kParam + 88, "Test game");
        f.text(kParam + 216, "Game data");
        f.mem.write_u32(kParam + 1368, 3);
        EXPECT_EQ(f.call("GamedataInstallInitStart", kParam), 0u);
    };
    const fs::path source = f.root / "disc0/PSP_GAME/INSDIR", target = f.folder("INSTALL");
    fs::remove_all(source);
    install(0);
    EXPECT_EQ(f.finish("GamedataInstall"), 1u); // nothing to install
    fs::create_directories(source);
    std::ofstream(source / "A.BIN", std::ios::binary) << std::string(3000, 'a');
    std::ofstream(source / "B.BIN", std::ios::binary) << "bb";
    install(2);
    EXPECT_EQ(f.finish("GamedataInstall"), 0x80111908u);
    EXPECT_TRUE(!fs::exists(target));
    for (const uint32_t mode : {0u, 1u}) {
        fs::remove_all(target);
        install(mode);
        EXPECT_EQ(f.finish("GamedataInstall"), 0u);
        EXPECT_EQ(f.mem.read_u32(kParam + 1372), 100u);
        EXPECT_EQ(f.mem.read_u32(kParam + 1376), 0u);
        std::vector<uint8_t> data;
        EXPECT_EQ(vfs_read_file("ms0:/PSP/SAVEDATA/TEST00001INSTALL/A.BIN", data), 0u);
        EXPECT_TRUE(data == std::vector<uint8_t>(3000, 'a'));
        EXPECT_TRUE(fs::file_size(target / "B.BIN") == 2u);
        EXPECT_EQ(vfs_read_file("ms0:/PSP/SAVEDATA/TEST00001INSTALL/PARAM.SFO", data), 0u);
        const auto sfo = ParamSfo::parse(data);
        EXPECT_TRUE(sfo && sfo->text("SAVEDATA_TITLE") == "Game data" && sfo->text("SAVEDATA_DIRECTORY") == "TEST00001INSTALL" &&
                    sfo->text("CATEGORY") == "MS" && sfo->number("PARENTAL_LEVEL") == 3u);
    }
    fs::remove_all(target);
    std::ofstream(target) << "a file where the folder has to be";
    install(0);
    EXPECT_EQ(f.finish("GamedataInstall"), 1u); // it cannot write
    fs::remove_all(target);
    install(0);
    EXPECT_EQ(f.call("GamedataInstallGetStatus"), kRunning);
    EXPECT_EQ(f.call("GamedataInstallAbort"), 0u);
    EXPECT_EQ(f.finish("GamedataInstall"), 1u);

    // Starting a program that is not there.
    f.clear(kParam, 0x64);
    f.mem.write_u32(kParam, 0x64);
    f.text(kParam + 52, "TEST00002");
    EXPECT_EQ(f.call("InstallInitStart", kParam), 0u);
    EXPECT_EQ(f.call("MsgDialogGetStatus"), 0x80110005u);
    EXPECT_EQ(f.finish("Install"), 1u);

    // One that is there, with a function in the place of sceKernelLoadExec that only notes what it gets.
    static std::string started;
    static uint32_t parameters;
    started.clear();
    parameters = 1;
    f.nids.register_handler("LoadExecForUser", anypsp::nid::compute_nid("sceKernelLoadExec"), "sceKernelLoadExec",
                            [](anypsp::CpuContext* ctx) {
                                started += ctx->mem->read_cstr(ctx->r[4]);
                                parameters = ctx->r[5];
                                ctx->r[2] = 0;
                            }, true);
    fs::create_directories(f.root / "ms0/PSP/GAME/TEST00002");
    std::ofstream(f.root / "ms0/PSP/GAME/TEST00002/EBOOT.PBP") << "made up";
    EXPECT_EQ(f.call("InstallInitStart", kParam), 0u);
    EXPECT_EQ(f.call("InstallGetStatus"), kRunning);
    EXPECT_TRUE(started.empty()); // not before the update
    f.finish("Install");
    EXPECT_EQ(started, std::string("ms0:/PSP/GAME/TEST00002/EBOOT.PBP")); // once
    EXPECT_EQ(parameters, 0u);
}

void screenshot_tests(Fixture& f) {
    const auto start = [&](uint32_t mode) {
        f.clear(kParam, 0x1b4);
        f.mem.write_u32(kParam, 0x1b4);
        f.mem.write_u32(kParam + 48, mode);
        f.mem.write_u32(kParam + 56, 1); // PNG
        f.mem.write_u32(kParam + 64, kData);
        f.mem.write_u32(kParam + 68, 4);
        f.mem.write_u32(kParam + 84, 2);
        f.mem.write_u32(kParam + 88, 2);
        f.text(kParam + 92, "TEST00001");
        f.text(kParam + 104, "SHOT");
        f.mem.write_u32(kParam + 296, 1); // with a number
        EXPECT_EQ(f.call("ScreenshotInitStart", kParam), 0u);
    };
    start(0); // asks the user
    EXPECT_EQ(f.call("ScreenshotContStart", kParam), 0x80110001u);
    EXPECT_EQ(f.finish("Screenshot"), 1u);
    start(100);
    EXPECT_EQ(f.call("ScreenshotGetStatus"), kRunning);
    EXPECT_EQ(f.call("ScreenshotUpdate", 1), 0u);
    EXPECT_EQ(f.call("ScreenshotGetStatus"), 5u); // waits
    EXPECT_EQ(f.call("ScreenshotShutdownStart"), 0x80110001u);
    EXPECT_EQ(f.call("ScreenshotContStart", kParam), 0u);
    EXPECT_EQ(f.finish("Screenshot"), 0u);
#ifdef _WIN32
    f.clear(kData, 32);
    f.mem.write_u16(kData, 0xf800);     // blue in 5650
    f.mem.write_u16(kData + 10, 0x001f); // red in the second row
    for (const char* name : {"SHOT_0001.png", "SHOT_0002.png"}) {
        start(1);
        EXPECT_EQ(f.finish("Screenshot"), 0u);
        anypsp::gpu::TextureImage image;
        EXPECT_TRUE(anypsp::gpu::read_picture(f.root / "ms0/PSP/SCREENSHOT/TEST00001" / name, image));
        EXPECT_TRUE(image.width == 2 && image.height == 2);
        EXPECT_TRUE(image.rgba == std::vector<uint32_t>({0xffff0000u, 0xff000000u, 0xff000000u, 0xff0000ffu}));
    }
#endif
}

/// Without an account there is no ticket, and none is made up.
void account_tests(Fixture& f) {
    constexpr uint32_t kGetTicket = 0x3F1C1F70u, kAbortRequest = 0xD99455DDu, kDestroyRequest = 0x72BB0467u;
    f.mem.write_u32(kData, 0x12345678u);
    EXPECT_EQ(call_in(f, "sceNpAuth", kGetTicket, 1, kData, 4), 0x80550480u);
    EXPECT_EQ(f.mem.read_u32(kData), 0x12345678u);
    EXPECT_EQ(call_in(f, "sceNpAuth", kGetTicket, 1, 0, 4), 0x80550311u);
    EXPECT_EQ(call_in(f, "sceNpAuth", kAbortRequest, 1), 0u);
    EXPECT_EQ(call_in(f, "sceNpAuth", kDestroyRequest, 1), 0u);
}

/// A resource file with one picture, one text and one page, all made up here.
std::vector<uint8_t> made_up_resource() {
    std::vector<uint8_t> file(0xa4);
    const auto word = [&](uint32_t value) {
        for (int i = 0; i < 4; ++i) file.push_back(static_cast<uint8_t>(value >> 8 * i));
        return static_cast<uint32_t>(file.size() - 4);
    };
    const auto set = [&](size_t at, uint32_t value) {
        for (size_t i = 0; i < 4; ++i) file[at + i] = static_cast<uint8_t>(value >> 8 * i);
    };
    const auto entry = [&](uint32_t kind, uint32_t name, uint32_t count) {
        const uint32_t at = word(kind);
        for (const uint32_t value : {name, 0u, 0x28u, count, 0u, 0u, 0u, 0u, 0u}) word(value);
        return at;
    };
    for (size_t at = 4; at < 0xa4; at += 4) set(at, 0xffffffffu);
    set(0, 0x46525000u);
    set(0x0c, 0);
    set(0x24, entry(0x400, 0xffffffffu, 1)); // pictures
    const uint32_t picture = entry(0x401, 0, 0);
    word(5); // GIM, stored
    const uint32_t info = word(0);
    word(0);
    word(0);
    set(0x30, entry(0x800, 0xffffffffu, 1)); // objects
    entry(0x801, 4, 1);
    entry(0x802, 0, 0);
    for (const float value : {10.0f, -20.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 30.0f, 40.0f, 0.0f, 1.0f, 1.0f, 1.0f}) word(std::bit_cast<uint32_t>(value));
    word(0x11);
    word(0xffffu);
    word(0);
    word(0x402);
    word(picture);
    word(0);
    set(0x40, word(0x00435241u)); // names: "ARC" and "PG"
    word(0x00004750u);
    const uint32_t gim = word(0x2e47494du);
    set(0x80, gim);
    for (int i = 0; i < 3; ++i) word(0);
    word(4); // a picture of 2 x 2 colors
    word(0x10 + 0x30 + 0x20);
    word(0);
    word(0x10);
    for (const uint32_t value : {0x30u, 3u, 0x00020002u, 0x00100020u, 1u, 0u, 0u, 0x30u, 0u, 0u, 0u, 0u}) word(value);
    for (const uint32_t value : {0xff0000ffu, 0xff00ff00u, 0u, 0u, 0x80ff0000u, 0xffffffffu, 0u, 0u}) word(value);
    set(info, static_cast<uint32_t>(file.size()) - gim);
    return file;
}

void resource_tests() {
    using anypsp::media::ResourceFile;
    using anypsp::media::unpack_rlz;
    const std::vector<uint8_t> packed = {
        0x05, 0xdf, 0x60, 0xfa, 0x7b, 0x5f, 0xb2, 0x70, 0x08, 0x7e, 0x8f, 0x0e,
        0x31, 0x27, 0x8a, 0x01, 0xda, 0xa6, 0x84, 0x98, 0x46, 0x9b, 0x53, 0x0f,
        0xda, 0x26, 0xc6, 0x80, 0x1b, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const std::string text = "Any PSP, any PSP, any key: " + std::string(70, 'a') + "! Any PSP, any PSP.";
    const auto unpacked = unpack_rlz(packed, 200);
    EXPECT_TRUE(std::string(unpacked.begin(), unpacked.end()) == text);
    EXPECT_TRUE(unpack_rlz(packed, text.size() - 1).empty()); // no more than was asked for
    const std::vector<uint8_t> stored = {0xff, 0, 0, 0, 2, 'h', 'i', 0};
    EXPECT_TRUE(unpack_rlz(stored, 9) == std::vector<uint8_t>({'h', 'i'}));
    for (size_t size = 0; size < packed.size(); ++size) { // cut off or damaged data ends, whatever it gives
        unpack_rlz({packed.data(), size}, 200);
        auto damaged = packed;
        damaged[size] ^= 0x55;
        EXPECT_TRUE(unpack_rlz(damaged, 200).size() <= 200);
    }

    const auto file = made_up_resource();
    const auto resource = ResourceFile::open(file);
    EXPECT_TRUE(resource != nullptr);
    if (!resource) return;
    const auto* picture = resource->picture("ARC");
    EXPECT_TRUE(picture && picture->width == 2 && picture->height == 2);
    EXPECT_TRUE(picture && picture->pixels == std::vector<uint32_t>({0xff0000ffu, 0xff00ff00u, 0x80ff0000u, 0xffffffffu}));
    EXPECT_TRUE(resource->picture("PG") == nullptr);
    const auto page = resource->page("PG");
    EXPECT_TRUE(page.size() == 1 && page[0].picture == "ARC" && page[0].x == 10.0f && page[0].y == -20.0f);
    EXPECT_TRUE(page.size() == 1 && page[0].width == 30.0f && page[0].height == 40.0f && page[0].anchor == 0x11u);
    EXPECT_TRUE(resource->text(1, 0).empty());
    for (size_t size = 0; size < file.size(); ++size) { // nothing is read outside of a file that was cut off
        if (const auto part = ResourceFile::open({file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size)})) {
            part->picture("ARC");
            part->page("PG");
        }
    }
}

/// The PSP's own look, with made-up pictures only.
void original_screen_tests() {
    EXPECT_TRUE(utf16_of("a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80") == std::u16string(u"a\u00e9\u20ac\U0001f600"));
    EXPECT_TRUE(utf16_of("\xff" "b\xe2\x82") == std::u16string(u"\ufffd" u"b\ufffd"));
    for (int i = 0; i < 0x10000; ++i) utf16_of(std::string{static_cast<char>(i), static_cast<char>(i >> 8), static_cast<char>(i * 7)});

    const auto file = anypsp::media::ResourceFile::open(made_up_resource());
    EXPECT_TRUE(file != nullptr);
    if (!file) return;
    constexpr uint32_t kWidth = 32, kHeight = 24, kGrey = 0xff808080u;
    std::vector<uint32_t> pixels(kWidth * kHeight, kGrey);
    const ScreenFonts fonts;
    const OriginalScreen screen(pixels.data(), kWidth, kHeight, *file, fonts);
    const auto at = [&](uint32_t x, uint32_t y) { return pixels[y * kWidth + x]; };
    const OriginalScreen::Picture light{2, 2, std::vector<uint32_t>(4, 0xffffffffu)};
    screen.image(light, 4, 4, 4, 4, 0.5f);
    EXPECT_TRUE((at(5, 5) & 0xffu) >= 0xbfu && (at(5, 5) & 0xffu) <= 0xc0u);
    EXPECT_EQ(at(8, 8), kGrey);
    screen.around_box(light, 12, 4, 8, 8, 1.0f, 0.25f, true); // a shadow takes away
    EXPECT_EQ(at(15, 7), 0xff404040u);
    EXPECT_EQ(at(20, 7), kGrey);
    for (const float x : {-1000.0f, -3.5f, 30.5f, 1000.0f}) { // nothing is drawn outside
        screen.image(light, x, x, 9, 9);
        screen.around_box(light, x, x, 9, 9, 2.0f, 1.0f, true);
        screen.text(x, x, u"text", 8, {});
    }
}

void drawing_tests() {
    std::vector<uint32_t> picture(480 * 272, 0xffffffffu);
    draw_dialog(picture.data(), 480, 272);
    EXPECT_EQ(std::count(picture.begin(), picture.end(), 0xffffffffu), 480 * 272);
    DialogScreen screen{"Title", std::string(3000, 'x') + "\n\xc3\xa9", std::vector<std::string>(60, "choice"), 59, "hint"};
    show_dialog(screen);
    draw_dialog(picture.data(), 480, 272);
    EXPECT_TRUE(std::count(picture.begin(), picture.end(), 0xffffffffu) > 100);
    EXPECT_EQ(picture[0], 0xff3f3f3fu);
    hide_dialog();
    EXPECT_EQ(answer_dialog(screen, PSP_CTRL_DOWN, true), DialogAnswer::Pending);
    EXPECT_EQ(screen.selected, 59u); // the last one is the end
    answer_dialog(screen, PSP_CTRL_LEFT, true);
    EXPECT_EQ(screen.selected, 58u);
    EXPECT_EQ(answer_dialog(screen, PSP_CTRL_CIRCLE, false), DialogAnswer::Confirm);
}

} // namespace

void run_utility_dialog_tests() {
    sfo_tests();
    Fixture f;
    dialog_tests(f);
    group_tests(f);
    install_tests(f);
    screenshot_tests(f);
    account_tests(f);
    savedata_tests(f);
    save_menu_tests(f);
    shared_stick_tests(f);
    keyboard_tests();
    resource_tests();
    original_screen_tests();
    drawing_tests();
}
