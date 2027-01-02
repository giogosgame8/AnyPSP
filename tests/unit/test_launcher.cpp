#include "launcher/firmware.hpp"
#include "launcher/library.hpp"
#include "loader/param_sfo.hpp"
#include "recompiler/cfg.hpp"
#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/load_exec.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/run_report.hpp"
#include "runtime/host_settings.hpp"
#include "unit/disc_fixture.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;
using namespace anypsp::launcher;

namespace {

std::string disc(const std::string& title, const std::string& id) {
    anypsp::loader::ParamSfo values;
    values.set_text("TITLE", title, 128);
    values.set_text("DISC_ID", id, 16);
    const auto param = values.serialize();
    return disc_fixture::make_disc({{"PARAM.SFO", {param.begin(), param.end()}}, {"ICON0.PNG", "icon"}}, {{"BOOT.BIN", "x"}});
}

void write(const fs::path& path, const std::string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << data;
}

void test_finds_games(const fs::path& top) {
    const fs::path games = top / "games", built = top / "built";
    write(games / "b.iso", disc("Zebra\nRun", "TEST00001"));
    write(games / "a.ISO", disc("apple", "TEST00002"));
    write(games / "broken.iso", "not a disc");
    write(games / "song.mp3", "x");
    write(games / "Own" / "own.iso", disc("Mine", "../X:1"));
    write(games / "Own" / "Own.exe", "..--system-folder..");
    write(games / "Older" / "older.iso", disc("~Older", "TEST00005"));
    write(games / "Older" / "Older.exe", "knows nothing of a shared memory stick");
    fs::create_directories(games / "Older" / "anypsp_root");
    fs::create_directories(games / "Own" / "anypsp_root");
    write(games / "far" / "away" / "c.iso", disc("Too deep", "TEST00004"));

    const auto found = find_games(games, built);
    EXPECT_EQ(found.size(), size_t{4});
    if (found.size() != 4) return;
    EXPECT_TRUE(!found[3].built_elsewhere && found[3].folder() == built / "TEST00005"); // is built anew
    EXPECT_TRUE(found[3].root == games / "Older" / "anypsp_root" && found[3].system == top / "anypsp_shared");
    EXPECT_EQ(found[0].title, std::string("apple"));
    EXPECT_EQ(found[1].title, std::string("Mine"));
    EXPECT_EQ(found[2].title, std::string("Zebra Run"));
    EXPECT_EQ(std::string(found[0].icon.begin(), found[0].icon.end()), std::string("icon"));
    EXPECT_TRUE(found[0].background.empty());
    // Nothing is written beside the discs.
    EXPECT_TRUE(found[2].program == built / "TEST00001" / "game.exe");
    EXPECT_TRUE(found[2].root == built / "TEST00001" / "anypsp_root");
    EXPECT_TRUE(!found[2].built_elsewhere);
    EXPECT_TRUE(found[1].built_elsewhere && found[1].program == games / "Own" / "Own.exe");
    EXPECT_TRUE(found[1].root == games / "Own" / "anypsp_root");
    EXPECT_TRUE(find_games(top / "missing", built).empty());

    // An ID cannot lead out of the folder.
    fs::remove(games / "Own" / "Own.exe");
    for (const auto& game : find_games(games, built)) EXPECT_TRUE(game.folder().parent_path() == built);
}

std::string pbp(const std::string& title, const std::string& icon) {
    std::string param;
    if (!title.empty()) {
        anypsp::loader::ParamSfo values;
        values.set_text("TITLE", title, 128);
        values.set_text("DISC_ID", "UCJS10041", 16); // what the tools for homebrew write
        const auto data = values.serialize();
        param.assign(data.begin(), data.end());
    }
    std::string out("\0PBP\0\0\1\0", 8);
    const size_t start = 40, picture = start + param.size(), rest = picture + icon.size();
    for (const size_t offset : {start, picture, rest, rest, rest, rest, rest, rest}) {
        for (int shift = 0; shift < 32; shift += 8) out += static_cast<char>(offset >> shift);
    }
    return out + param + icon;
}

void test_finds_menu(const fs::path& top) {
    const fs::path built = top / "built_menu", program = fs::path("vsh") / "module" / "vshmain.prx";
    write(top / "firmware" / "dump" / "F0" / program, "\x7F""ELF and so on");
    write(top / "firmware" / "dump" / "F1" / "registry" / "system.dreg", "settings");
    write(top / "firmware" / "a_locked_one" / "flash0" / program, "~PSP");
    auto found = find_games(top / "firmware", built);
    EXPECT_EQ(found.size(), size_t{1});
    if (found.size() != 1) return;
    EXPECT_TRUE(found[0].menu && !found[0].has_disc() && !found[0].encrypted);
    EXPECT_TRUE(found[0].folder() == built / "psp-menu");
    const auto start = start_arguments(found[0]);
    EXPECT_TRUE(std::find(start.begin(), start.end(), L"--disc") == start.end());
    const fs::path settings = found[0].system / "flash1" / "registry" / "system.dreg";
    copy_files(found[0]);
    EXPECT_TRUE(fs::is_regular_file(found[0].system / "flash0" / program));
    EXPECT_EQ(fs::file_size(settings), 8u);
    write(settings, "changed");
    fs::last_write_time(settings, fs::last_write_time(settings) + std::chrono::seconds(10));
    copy_files(found[0]);
    EXPECT_EQ(fs::file_size(settings), 7u); // what the menu has saved stays
    // A file that came from a PSP is read-only, and a newer one still takes its place.
    const fs::path module = found[0].system / "flash0" / program;
    fs::permissions(module, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
    write(top / "firmware" / "dump" / "F0" / program, "\x7F""ELF and more than that");
    fs::last_write_time(top / "firmware" / "dump" / "F0" / program, fs::last_write_time(module) + std::chrono::seconds(10));
    copy_files(found[0]);
    EXPECT_EQ(fs::file_size(module), 23u);
    // The user's own copy of their PSP beside the launcher is neither changed nor taken for AnyPSP's folder.
    const fs::path own = built.parent_path() / "flash0" / program;
    write(own, "~PSP");
    copy_files(found[0]);
    EXPECT_EQ(fs::file_size(own), 4u);
    const auto beside = find_games(built.parent_path(), built);
    EXPECT_TRUE(std::count_if(beside.begin(), beside.end(), [](const Game& game) { return game.menu; }) == 1);
    fs::remove_all(built.parent_path() / "flash0");
    auto itself = find_games(found[0].system, built); // the shared folder is one with firmware, too
    std::erase_if(itself, [](const Game& game) { return !game.menu; });
    EXPECT_EQ(itself.size(), size_t{1});
    for (const auto& game : itself) copy_files(game);
    EXPECT_EQ(fs::file_size(settings), 7u);

    found = find_games(top / "firmware" / "a_locked_one", built);
    EXPECT_TRUE(found.size() == 1 && found[0].menu && found[0].encrypted);
    const auto other = find_games(top / "firmware", built); // of another folder of the user
    found.insert(found.end(), other.begin(), other.end());
    keep_one_menu(found);
    EXPECT_TRUE(found.size() == 1 && !found[0].encrypted);
}

/// A made-up list of modules in the form of `pspbtcnf.bin`: one of the menu, one that AnyPSP stands in for.
std::string start_list() {
    constexpr size_t kModules = 0x40, kEntry = 0x20;
    const std::string names[] = {"/kd/registry.prx", "/kd/other.prx", "/vsh/module/common.prx"};
    std::string out(kModules + std::size(names) * kEntry, '\0');
    const auto put = [&](size_t at, size_t value) {
        for (size_t i = 0; i < 4; ++i) out[at + i] = static_cast<char>(value >> (8 * i));
    };
    put(0, 0x0F803001);
    put(0x20, kModules);
    put(0x24, std::size(names));
    put(0x30, out.size());
    const size_t text = out.size();
    for (size_t i = 0; i < std::size(names); ++i) {
        put(kModules + i * kEntry, out.size() - text);
        put(kModules + i * kEntry + 8, 1);
        out += names[i] + '\0';
    }
    return out;
}

void test_checks_firmware(const fs::path& top) {
    using Names = std::vector<std::string>;
    const std::string program = "\x7F""ELF and so on";
    const fs::path dump = top / "psp" / "dump", system = dump / "F0", module = system / "vsh" / "module";
    const auto says = [](const Firmware& firmware, const char* text) { return describe(firmware).find(text) != std::string::npos; };

    fs::create_directories(top / "psp");
    auto found = check_firmware(top / "psp");
    EXPECT_TRUE(found.folder.empty() && !found.usable() && says(found, "no PSP firmware"));
    EXPECT_TRUE(check_firmware(top / "not_there").folder.empty());

    write(system / "kd" / "pspbtcnf.bin", start_list());
    write(system / "kd" / "registry.prx", program);
    write(module / "vshmain.prx", program);
    write(module / "common.prx", program);
    write(system / "font" / "ltn0.pgf", "x");
    write(system / "vsh" / "resource" / "a.rco", "x");
    write(system / "vsh" / "etc" / "version.txt", "release:6.61:\nbuild:1");
    found = check_firmware(top / "psp"); // one folder further out
    EXPECT_TRUE(found.usable() && found.folder == dump && found.version == "6.61");
    EXPECT_TRUE(!found.has_settings && says(found, "new settings") && !says(found, "has been tried"));
    fs::create_directories(dump / "F1");
    for (const fs::path& chosen : {dump, system, dump / "F1", system / ""}) {
        found = check_firmware(chosen);
        EXPECT_TRUE(found.usable() && found.has_settings && found.folder == dump);
    }

    write(module / "common.prx", "~PSP");
    write(module / "late_plugin.prx", "~SCE"); // not in the list of the start, but the menu loads it later
    write(system / "kd" / "registry.prx", "?");
    fs::remove(module / "vshmain.prx");
    fs::remove(system / "font" / "ltn0.pgf");
    write(system / "vsh" / "etc" / "version.txt", "release:6.60:");
    found = check_firmware(dump);
    EXPECT_TRUE(!found.usable());
    EXPECT_TRUE(found.encrypted == Names({"/vsh/module/common.prx", "/vsh/module/late_plugin.prx"}));
    EXPECT_TRUE(found.missing == Names({"/vsh/module/vshmain.prx", "/font/"}));
    EXPECT_TRUE(found.unreadable == Names({"/kd/registry.prx"}));
    EXPECT_TRUE(says(found, "2 files are still encrypted") && says(found, "2 things are missing") && says(found, "1 file cannot be read"));
    EXPECT_TRUE(says(found, "version 6.60"));

    write(system / "kd" / "pspbtcnf.bin", "~PSP");
    EXPECT_EQ(check_firmware(dump).encrypted.size(), size_t{3});
    write(system / "kd" / "pspbtcnf.bin", "something else");
    EXPECT_TRUE(check_firmware(dump).unreadable == Names({"/kd/pspbtcnf.bin"}));
    fs::remove(system / "kd" / "pspbtcnf.bin");
    EXPECT_EQ(check_firmware(dump).missing.size(), size_t{3});
}

void test_finds_homebrew(const fs::path& top) {
    const fs::path card = top / "card", built = top / "built";
    write(card / "EBOOT.PBP", pbp("Not in a folder of its own", ""));
    write(card / "Cave" / "EBOOT.PBP", pbp("Cave Game", "icon"));
    write(card / "PSP" / "GAME" / "Cave" / "eboot.pbp", pbp("Other Cave", ""));
    write(card / "PSP" / "GAME" / "NoTitle" / "EBOOT.PBP", pbp("", ""));
    write(card / "PSP" / "GAME" / "Broken" / "EBOOT.PBP", "something else");
    write(card / "PSP" / "GAME" / "Broken2" / "EBOOT.PBP", pbp("Broken", "icon").substr(0, 60));
    write(card / "PSP" / "GAME" / "Data" / "PARAM.PBP", pbp("Data", ""));

    const auto found = find_games(card, built);
    EXPECT_EQ(found.size(), size_t{3});
    if (found.size() != 3) return;
    EXPECT_EQ(found[0].title, std::string("Cave Game"));
    EXPECT_EQ(found[1].title, std::string("NoTitle"));
    EXPECT_EQ(found[2].title, std::string("Other Cave"));
    EXPECT_EQ(std::string(found[0].icon.begin(), found[0].icon.end()), std::string("icon"));
    EXPECT_TRUE(found[0].homebrew && !found[0].built_elsewhere);
    EXPECT_TRUE(found[0].folder() == built / "homebrew" / "Cave" && found[2].folder() == built / "homebrew" / "Cave-2");
    const auto start = start_arguments(found[0]);
    EXPECT_TRUE(std::find(start.begin(), start.end(), L"--disc") == start.end());

    // The game gets copies of its files. What it changed in them stays, until the user has something newer.
    const fs::path level = card / "Cave" / "data" / "level.txt", save = card / "Cave" / "save.txt";
    const fs::path own = found[0].root / "ms0" / "PSP" / "GAME" / "HOMEBREW";
    const auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    write(level, "one");
    write(save, "new game");
    copy_files(found[0]);
    EXPECT_EQ(read(own / "data" / "level.txt"), std::string("one"));
    EXPECT_TRUE(fs::exists(own / "EBOOT.PBP"));
    write(own / "save.txt", "far");
    fs::last_write_time(own / "save.txt", fs::last_write_time(save) + std::chrono::seconds(10));
    write(level, "two");
    fs::last_write_time(level, fs::last_write_time(own / "data" / "level.txt") + std::chrono::seconds(10));
    copy_files(found[0]);
    EXPECT_EQ(read(own / "save.txt"), std::string("far"));
    EXPECT_EQ(read(own / "data" / "level.txt"), std::string("two"));

    // It must not copy itself into itself.
    Game inside = found[0];
    inside.root = card / "Cave" / "built" / "anypsp_root";
    bool refused = false;
    try {
        copy_files(inside);
    } catch (const fs::filesystem_error&) {
        refused = true;
    }
    EXPECT_TRUE(refused);
}

void test_changes_settings() {
    const std::string text = anypsp::default_settings_text();
    EXPECT_EQ(setting(text, "sharpness"), std::string("auto"));
    EXPECT_EQ(setting(text, "nothing"), std::string());
    const std::string changed = with_setting(text, "sharpness", "3");
    EXPECT_EQ(setting(changed, "sharpness"), std::string("3"));
    EXPECT_TRUE(changed.find("# 1: as on a PSP") != std::string::npos); // the comment stays
    EXPECT_EQ(with_setting(changed, "sharpness", "auto").size(), text.size());
    std::vector<std::string> problems;
    EXPECT_EQ(anypsp::parse_settings(changed, problems).sharpness, 3u);
    EXPECT_TRUE(problems.empty());
    EXPECT_EQ(with_setting("volume=5\r\nx = 1", "volume", "70"), std::string("volume= 70\r\nx = 1"));
    EXPECT_EQ(with_setting("# volume = 1\nx = 1", "volume", "70"), std::string("# volume = 1\nx = 1\nvolume = 70\n"));
}

void test_keys() {
    const std::string text = anypsp::default_settings_text();
    EXPECT_EQ(setting_or_usual("", "cross"), std::string("Z, PadA"));
    EXPECT_EQ(setting_or_usual("cross = \n", "cross"), std::string());
    // Another key for the keyboard leaves the gamepad alone, and the other way round.
    std::string changed = with_key(text, "cross", 'P');
    EXPECT_EQ(setting(changed, "cross"), std::string("P, PadA"));
    changed = with_key(changed, "l", anypsp::kPadLS);
    EXPECT_EQ(setting(changed, "l"), std::string("Q, PadLS"));
    EXPECT_EQ(with_key(changed, "l", anypsp::kPadLS), changed);
    // A key that did something else does not any more.
    changed = with_key(changed, "square", 'X');
    EXPECT_EQ(setting(changed, "square"), std::string("X, PadX"));
    EXPECT_EQ(setting(changed, "circle"), std::string("PadB"));
    changed = with_key(changed, "home", 'I');
    EXPECT_EQ(setting(changed, "home"), std::string("I"));
    EXPECT_EQ(setting(changed, "stick_up"), std::string("None"));
    EXPECT_EQ(setting(with_key("", "cross", 'X'), "circle"), std::string("PadB")); // also when the file lacks it
    EXPECT_EQ(with_key(changed, "cross", 0x5B), changed);                             // the Windows key cannot be used
    std::vector<std::string> problems;
    const auto settings = anypsp::parse_settings(changed, problems);
    EXPECT_TRUE(problems.empty());
    EXPECT_TRUE(settings.keys[static_cast<size_t>(anypsp::HostAction::Square)] == std::vector<uint16_t>({'X', anypsp::kPadX}));

    // key_settings() has all of them: with every key set to one that is not in the defaults, no default is left.
    size_t names = 0;
    for (const char* name : key_settings()) names += setting(text, name).empty() ? 0u : 1u;
    EXPECT_EQ(names, anypsp::kHostActionCount);
}

void test_settings_for_all() {
    const std::string one = with_key(with_setting(with_setting("", "volume", "30"), "save_textures", "yes"), "cross", 'P');
    const std::string other = with_settings_of("# mine\nvolume = 80\nglow = 50\n", one);
    EXPECT_TRUE(other.starts_with("# mine\n"));
    EXPECT_EQ(setting(other, "volume"), std::string("30"));
    EXPECT_EQ(setting(other, "glow"), std::string("0"));
    EXPECT_EQ(setting(other, "cross"), std::string("P, PadA"));
    EXPECT_EQ(setting(other, "save_textures"), std::string());
    std::vector<std::string> problems;
    anypsp::parse_settings(other, problems);
    EXPECT_TRUE(problems.empty());
}

void test_presets() {
    const std::string text = anypsp::default_settings_text();
    EXPECT_EQ(presets()[preset_of(text)].name, std::string("Sharp")); // without a choice
    EXPECT_EQ(preset_of("volume = 5\n"), preset_of(text));              // an old file, which lacks the newer settings
    for (size_t i = 0; i < presets().size(); ++i) {
        const std::string changed = with_preset(text, presets()[i]);
        EXPECT_EQ(preset_of(changed), i);
        std::vector<std::string> problems;
        anypsp::parse_settings(changed, problems);
        EXPECT_TRUE(problems.empty());
        EXPECT_EQ(preset_of(with_setting(changed, "crispness", "77")), presets().size());
    }
}

void test_builds_and_starts(const fs::path& top) {
    Game game;
    game.file = top / "a game.iso";
    game.program = top / "T1" / "game.exe";
    game.root = top / "T1" / "anypsp_root";
    const auto has = [](const BuildStep& step, const std::wstring& text) {
        return std::find(step.arguments.begin(), step.arguments.end(), text) != step.arguments.end();
    };
    auto steps = build_steps(game, "recomp.exe", "source");
    EXPECT_EQ(steps.size(), size_t{3});
    EXPECT_TRUE(steps[0].program == "recomp.exe" && has(steps[0], game.file.wstring()));
    EXPECT_TRUE(!has(steps[0], L"--modules") && !has(steps[0], L"--entries"));
    EXPECT_TRUE(has(steps[1], L"-DANYPSP_SOURCE_DIR=source"));
    EXPECT_TRUE(has(steps[2], L"recompiled_app"));

    // The download has a compiler of its own, which only compiles what is new.
    EXPECT_TRUE(own_compiler(top).empty());
    write(top / "compiler" / "anypsp" / "version.txt", "0.1/../beta\n");
    EXPECT_TRUE(own_compiler(top) == top / "compiler");
    const fs::path code = game.folder() / "code", objects = code / "objects-0.1..beta";
    write(code / "main.cpp", "a longer file");
    write(code / "recomp_funcs.cpp", "short");
    write(code / "recomp_funcs.hpp", "shared");
    write(code / "objects-0.0.9" / "main.o", "of another version");
    auto compiler = compiler_steps(game, top / "compiler");
    EXPECT_EQ(compiler.files.size(), size_t{2});
    EXPECT_TRUE(has(compiler.files[0], (code / "main.cpp").wstring()) && has(compiler.files[0], (objects / "main.o").wstring()));
    EXPECT_TRUE(has(compiler.link, build_result(game).wstring()));
    EXPECT_TRUE(!fs::exists(code / "objects-0.0.9") && fs::exists(objects / "all.txt"));
    const auto later = fs::last_write_time(code / "recomp_funcs.hpp") + std::chrono::seconds(5);
    for (const char* name : {"main.o", "recomp_funcs.o"}) {
        write(objects / name, "compiled");
        fs::last_write_time(objects / name, later);
    }
    EXPECT_TRUE(compiler_steps(game, top / "compiler").files.empty());
    fs::last_write_time(code / "main.cpp", later + std::chrono::seconds(5));
    EXPECT_EQ(compiler_steps(game, top / "compiler").files.size(), size_t{1});
    fs::last_write_time(code / "recomp_funcs.hpp", later + std::chrono::seconds(5));
    EXPECT_EQ(compiler_steps(game, top / "compiler").files.size(), size_t{2});

    // What earlier runs saved makes the next build faster.
    write(game.folder() / "modules" / "08900000_1.prx", "x");
    write(game.folder() / "runs" / "1.json", "{}");
    write(game.folder() / "runs" / "2.json", "{}");
    steps = build_steps(game, "recomp.exe", "source");
    EXPECT_TRUE(has(steps[0], L"--modules") && has(steps[0], (game.folder() / "runs").wstring()));
    // A program only reports what its own build lacked, so a run must not replace the report of another.
    EXPECT_TRUE(start_arguments(game).back() == (game.folder() / "runs" / "3.json").wstring());

    // A build goes on where it was made, and starts again in a folder that was moved.
    const fs::path cache = game.folder() / "code" / "build" / "CMakeCache.txt";
    const auto text = (game.folder() / "code").generic_u8string();
    write(cache, "A:B=C\nCMAKE_HOME_DIRECTORY:INTERNAL=" + std::string(text.begin(), text.end()) + "\n");
    forget_moved_build(game);
    EXPECT_TRUE(fs::exists(cache));
    write(cache, "CMAKE_HOME_DIRECTORY:INTERNAL=" + std::string(text.begin(), text.end()) + "/before\n");
    forget_moved_build(game);
    EXPECT_TRUE(!fs::exists(cache) && fs::exists(game.folder() / "code"));

    // All games share the folder with the memory stick.
    game.system = top;
    const auto start = start_arguments(game);
    EXPECT_TRUE(std::find(start.begin(), start.end(), L"--keep-modules") != start.end());
    const auto shared = std::find(start.begin(), start.end(), L"--system-folder");
    EXPECT_TRUE(shared != start.end() && *(shared + 1) == top.wstring());

    // The PSP's menu starts the program of the disc with the same arguments.
    write(top / "disc-game.txt", disc_game_file(game));
    const auto lines = anypsp::prx::read_disc_game((top / "disc-game.txt").string());
    EXPECT_EQ(lines.size(), start.size() + 1);
    for (size_t i = 0; i < lines.size(); ++i) {
        EXPECT_TRUE(fs::path(std::u8string(lines[i].begin(), lines[i].end())) == fs::path(i == 0 ? game.program.wstring() : start[i - 1]));
    }
    write(top / "disc-game.txt", "a.exe\nx\" --other");
    EXPECT_TRUE(anypsp::prx::read_disc_game((top / "disc-game.txt").string()).empty());
    EXPECT_TRUE(anypsp::prx::read_disc_game((top / "missing.txt").string()).empty());
    game.built_elsewhere = true;
    const auto plain = start_arguments(game);
    EXPECT_TRUE(std::find(plain.begin(), plain.end(), L"--keep-modules") == plain.end());

    EXPECT_TRUE(command_line("a.exe", {L"b", L"c d", L"", L"e\\", L"f g\\", L"h\"i"}) ==
               L"\"a.exe\" b \"c d\" \"\" e\\ \"f g\\\\\" \"h\\\"i\"");
}

void test_shares_memory_stick(const fs::path& top) {
    const auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    Game game;
    game.system = top / "psp";
    game.root = top / "one" / "anypsp_root";
    copy_to_shared_folder(game); // nothing there yet
    EXPECT_TRUE(!fs::exists(game.root));
    const fs::path saves = fs::path("ms0") / "PSP" / "SAVEDATA";
    write(game.root / saves / "A" / "PARAM.SFO", "old");
    write(game.root / saves / "A" / "MORE.BIN", "old");
    write(game.root / saves / "B" / "PARAM.SFO", "b");
    write(game.root / "ms0" / "PSP" / "GAME" / "HOMEBREW" / "EBOOT.PBP", "x");
    write(game.root / "ms0" / "PSP" / "GAME" / "MORE00001" / "data.edat", "more");
    write(game.root / "flash1" / "registry" / "system.dreg", "not of the menu");
    write(game.system / saves / "A" / "PARAM.SFO", "newer");
    copy_to_shared_folder(game);
    EXPECT_EQ(read(game.system / saves / "A" / "PARAM.SFO"), std::string("newer"));
    EXPECT_TRUE(!fs::exists(game.system / saves / "A" / "MORE.BIN")); // never a mixture of two saves
    EXPECT_EQ(read(game.system / saves / "B" / "PARAM.SFO"), std::string("b"));
    EXPECT_EQ(read(game.system / "ms0" / "PSP" / "GAME" / "MORE00001" / "data.edat"), std::string("more"));
    EXPECT_TRUE(!fs::exists(game.system / "ms0" / "PSP" / "GAME" / "HOMEBREW") && !fs::exists(game.system / "flash1"));
    EXPECT_EQ(read(game.root / saves / "B" / "PARAM.SFO"), std::string("b")); // the old one stays

    fs::remove_all(game.system / saves / "B"); // what the user deletes does not come back
    copy_to_shared_folder(game);
    EXPECT_TRUE(!fs::exists(game.system / saves / "B"));

    Game same; // has nothing but a save that the shared one has too
    same.system = game.system;
    same.root = top / "two" / "anypsp_root";
    write(same.root / saves / "A" / "PARAM.SFO", "old");
    copy_to_shared_folder(same);
    fs::remove_all(game.system / saves / "A");
    copy_to_shared_folder(same);
    EXPECT_TRUE(!fs::exists(game.system / saves / "A"));

    Game menu;
    menu.menu = true;
    menu.system = game.system;
    menu.root = top / "menu" / "anypsp_root";
    write(menu.root / "flash1" / "registry" / "system.dreg", "chosen");
    copy_to_shared_folder(menu);
    EXPECT_EQ(read(game.system / "flash1" / "registry" / "system.dreg"), std::string("chosen"));
}

void test_finds_one_of_many() {
    std::vector<Game> games(4);
    const char* const titles[] = {"Alpha Racer", "Beta", "Gamma racer 2", "Omega"};
    for (size_t i = 0; i < games.size(); ++i) {
        games[i].title = titles[i];
        games[i].id = "TEST0000" + std::to_string(i);
        games[i].file = fs::path("d") / (std::to_string(i) + " My file.iso");
    }
    using Places = std::vector<size_t>;
    GameNotes notes;
    EXPECT_TRUE(games_to_show(games, notes, "", false) == (Places{0, 1, 2, 3}));
    EXPECT_TRUE(games_to_show(games, notes, " RACER", false) == (Places{0, 2}));
    EXPECT_TRUE(games_to_show(games, notes, "racer gam", false) == (Places{2}));
    EXPECT_TRUE(games_to_show(games, notes, "test00003", false) == (Places{3}));
    EXPECT_TRUE(games_to_show(games, notes, "1 my", false) == (Places{1}));
    EXPECT_TRUE(games_to_show(games, notes, "nothing", true).empty());
    notes[games[3].file] = {true, 0};
    notes[games[1].file] = {false, 50};
    notes[games[2].file] = {false, 70};
    EXPECT_TRUE(games_to_show(games, notes, "", false) == (Places{3, 0, 1, 2}));
    EXPECT_TRUE(games_to_show(games, notes, "", true) == (Places{3, 2, 1, 0}));

    notes[fs::path(u8"d/\u00e9 \u3042.iso")] = {true, 1'800'000'000};
    notes["forgotten.iso"] = {};
    const GameNotes read = read_notes(write_notes(notes) + "rubbish\n* x y\n-\n");
    EXPECT_EQ(read.size(), 4u); // without the one that says nothing
    EXPECT_EQ(read.at(fs::path(u8"d/\u00e9 \u3042.iso")).last_played, 1'800'000'000);
    EXPECT_TRUE(read.at(games[3].file).favourite && !read.at(games[1].file).favourite);
}

void test_stop_reason() {
    anypsp::nid::NidRegistry nids;
    nids.register_handler("sceExample", 0x12345678u, "sceExampleOpen", nullptr, false);
    const anypsp::DispatchTable dispatch;
    anypsp::RunReport report("", nids, dispatch);
    EXPECT_EQ(stop_reason(report.to_json()), std::string());
    EXPECT_EQ(stop_reason(""), std::string());
    anypsp::CpuContext ctx;
    report.set_error(ctx, anypsp::MissingNidError("missing", "sceExample", 0x12345678u, ""));
    EXPECT_EQ(stop_reason(report.to_json()),
              std::string("The game needs a function that AnyPSP does not have yet: sceExampleOpen (0x12345678) of sceExample."));
    report.set_error(ctx, anypsp::MissingNidError("missing", "sceOther", 0x12345678u, ""));
    EXPECT_EQ(stop_reason(report.to_json()), std::string("The game needs a function that AnyPSP does not have yet: 0x12345678 of sceOther."));
    report.set_error(ctx, std::runtime_error("a \"bad\"\nthing"));
    EXPECT_EQ(stop_reason(report.to_json()), std::string("The game stopped with an error: a \"bad\" thing"));
}

/// "Build again" takes code that a game keeps among its data from what a run saved, so it has to know what is data.
void test_knows_code_from_data() {
    anypsp::loader::LoadedElf elf;
    auto& segment = elf.segments.emplace_back();
    segment.type = 1;
    segment.flags = 7;
    segment.vaddr = 0x08804000;
    segment.filesz = segment.memsz = 0x1000;
    using Ranges = std::vector<std::pair<uint32_t, uint32_t>>;
    EXPECT_TRUE(anypsp::recompiler::code_ranges(elf) == Ranges({{0x08804000, 0x08805000}}));
    elf.imports.emplace_back().stub_addr = 0x08804100; // data begins behind the last one
    EXPECT_TRUE(anypsp::recompiler::code_ranges(elf) == Ranges({{0x08804000, 0x08804108}}));
    auto& section = elf.sections.emplace_back();
    section.flags = 4;
    section.addr = 0x08804000;
    section.size = 0x200;
    EXPECT_TRUE(anypsp::recompiler::code_ranges(elf) == Ranges({{0x08804000, 0x08804200}}));
}

} // namespace

void run_launcher_tests() {
    const fs::path top = fs::temp_directory_path() /
                         ("anypsp-launcher-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    test_finds_games(top);
    test_finds_homebrew(top);
    test_finds_menu(top);
    test_checks_firmware(top);
    test_changes_settings();
    test_keys();
    test_settings_for_all();
    test_presets();
    test_stop_reason();
    test_finds_one_of_many();
    test_builds_and_starts(top);
    test_shares_memory_stick(top / "sharing");
    test_knows_code_from_data();
    std::error_code ignored;
    fs::remove_all(top, ignored);
}
