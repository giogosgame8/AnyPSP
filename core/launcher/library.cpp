#include "launcher/library.hpp"

#include "loader/disc_image.hpp"
#include "loader/param_sfo.hpp"
#include "loader/program_file.hpp"
#include "runtime/host_settings.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <sstream>
#include <iterator>
#include <set>

namespace anypsp::launcher {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kLargestPicture = 4u << 20;
constexpr const char* kSystemOption = "--system-folder";

std::vector<uint8_t> read_file(loader::DiscImage& disc, const std::string& path) {
    const auto entry = disc.find(path);
    if (!entry || entry->is_directory || entry->size > kLargestPicture) return {};
    std::vector<uint8_t> data(entry->size);
    data.resize(disc.read(uint64_t{entry->sector} * loader::DiscImage::kSectorSize, data.data(), data.size()));
    return data;
}

std::string lower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

bool has_type(const fs::path& path, std::string_view type) {
    const auto name = path.extension().u8string();
    return lower({name.begin(), name.end()}) == type;
}

std::string_view trim(std::string_view text) {
    const size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

/// Where the value of a setting is: from behind the '=' to the comment or the end of the line.
std::optional<std::pair<size_t, size_t>> find_value(std::string_view text, std::string_view name) {
    for (size_t start = 0; start < text.size();) {
        const size_t end = std::min(text.find('\n', start), text.size());
        const auto line = text.substr(start, end - start);
        const auto code = line.substr(0, line.find('#'));
        const size_t equals = code.find('=');
        if (equals != std::string_view::npos && lower(std::string(trim(code.substr(0, equals)))) == name) {
            const size_t length = code.size() - (code.ends_with('\r') ? 1u : 0u);
            return std::pair{start + equals + 1, start + length};
        }
        start = end + 1;
    }
    return std::nullopt;
}

/// The files directly in a folder and its folders. Folders that cannot be read are left out.
void list(const fs::path& folder, std::vector<fs::path>& files, std::vector<fs::path>* folders) {
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        if (it->is_regular_file(ignored)) files.push_back(it->path());
        else if (folders && it->is_directory(ignored)) folders->push_back(it->path());
    }
    std::sort(files.begin(), files.end());
}

/// The PSP's menu in a folder with firmware.
std::optional<Game> read_menu(const fs::path& folder) {
    for (const char* flash0 : {"flash0", "F0"}) {
        Game menu;
        menu.file = folder / flash0 / "vsh" / "module" / "vshmain.prx";
        std::ifstream in(menu.file, std::ios::binary);
        std::array<char, 4> start{};
        if (!in.read(start.data(), start.size())) continue;
        menu.title = "PSP menu";
        menu.menu = true;
        menu.encrypted = start != std::array<char, 4>{0x7F, 'E', 'L', 'F'};
        return menu;
    }
    return std::nullopt;
}

} // namespace

std::optional<Game> read_game(const fs::path& path) {
    try {
        Game game;
        game.file = path;
        game.homebrew = has_type(path, ".pbp");
        std::vector<uint8_t> about;
        if (game.homebrew) {
            using loader::PbpPart;
            const auto read = [&](PbpPart part) { return loader::read_pbp_part(path, part, kLargestPicture); };
            const auto param = read(PbpPart::Param);
            if (!param) return std::nullopt;
            about = *param;
            game.icon = read(PbpPart::Icon).value_or(std::vector<uint8_t>());
            game.background = read(PbpPart::Background).value_or(std::vector<uint8_t>());
        } else {
            loader::DiscImage disc(path);
            about = read_file(disc, "PSP_GAME/PARAM.SFO");
            game.icon = read_file(disc, "PSP_GAME/ICON0.PNG");
            game.background = read_file(disc, "PSP_GAME/PIC1.PNG");
            game.encrypted = loader::lacks_decrypted_program(path);
        }
        const auto param = loader::ParamSfo::parse(about);
        if (!param && !game.homebrew) return std::nullopt;
        if (param) {
            game.title = param->text("TITLE");
            game.id = param->text("DISC_ID");
        }
        std::replace_if(game.title.begin(), game.title.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');
        if (trim(game.title).empty()) {
            const auto name = game.name().u8string();
            game.title.assign(name.begin(), name.end());
        }
        return game;
    } catch (const std::exception&) {
        return std::nullopt; // damaged or something else
    }
}

std::vector<Game> find_games(const fs::path& folder, const fs::path& built) {
    std::vector<Game> games;
    std::set<std::string> used;
    std::set<fs::path> used_folders;
    const auto search = [&](const fs::path& where, std::vector<fs::path>* folders) {
        std::vector<fs::path> files, programs;
        list(where, files, folders);
        std::copy_if(files.begin(), files.end(), std::back_inserter(programs), [](const auto& f) { return has_type(f, ".exe"); });
        const size_t first = games.size();
        for (const auto& file : files) {
            const auto file_name = file.filename().u8string();
            const bool homebrew = !folders && lower({file_name.begin(), file_name.end()}) == "eboot.pbp";
            if (!homebrew && !has_type(file, ".iso") && !has_type(file, ".cso")) continue;
            auto game = read_game(file);
            if (!game) continue;
            if (homebrew) { // many have the same ID or none
                fs::path own = game->name();
                for (int copy = 2; !used_folders.insert(own).second; ++copy) own = fs::path(game->name()).concat("-" + std::to_string(copy));
                game->program = built / "homebrew" / own / "game.exe";
                game->root = built / "homebrew" / own / "anypsp_root";
                games.push_back(std::move(*game));
                continue;
            }
            std::string name;
            for (const char c : game->id) {
                if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-') name += c;
            }
            fs::path own = name;
            if (name.empty()) own = file.stem();
            else if (!used.insert(name).second) own += fs::path("-").concat(file.stem().native()); // another copy
            game->program = built / own / "game.exe";
            game->root = built / own / "anypsp_root";
            games.push_back(std::move(*game));
        }
        if (auto menu = read_menu(where)) {
            menu->program = built / "psp-menu" / "game.exe";
            menu->root = built / "psp-menu" / "anypsp_root";
            games.push_back(std::move(*menu));
            return;
        }
        std::error_code ignored;
        if (games.size() == first + 1 && programs.size() == 1 && fs::is_directory(where / "anypsp_root", ignored)) {
            games.back().root = where / "anypsp_root";
            games.back().built_elsewhere = uses_shared_folder(programs[0]);
            if (games.back().built_elsewhere) games.back().program = programs[0];
        }
    };
    std::vector<fs::path> folders;
    search(folder, &folders);
    std::vector<fs::path> ignored_files;
    list(folder / "PSP" / "GAME", ignored_files, &folders);
    std::sort(folders.begin(), folders.end());
    // A folder of its own: a "flash0" or "ms0" that is already there may be the user's copy of their PSP, which is not to be changed.
    const fs::path system = built.parent_path() / "anypsp_shared";
    for (const auto& inner : folders) {
        std::error_code ignored;
        if (!fs::equivalent(inner, system, ignored)) search(inner, nullptr);
    }
    for (Game& game : games) game.system = system;
    keep_one_menu(games);
    std::stable_sort(games.begin(), games.end(), [](const Game& a, const Game& b) { return lower(a.title) < lower(b.title); });
    return games;
}

bool uses_shared_folder(const fs::path& program) {
    std::ifstream in(program, std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return data.find(kSystemOption) != std::string::npos;
}

void copy_to_shared_folder(const Game& game) {
    const fs::path note = game.root / "shared.txt";
    const bool anything = fs::is_directory(game.root / "ms0") || (game.menu && fs::is_directory(game.root / "flash1"));
    if (game.system.empty() || fs::exists(note) || !anything) return;
    const auto copy = [&](const fs::path& from, const fs::path& to) {
        if (fs::exists(to)) return;
        fs::create_directories(to.parent_path());
        // Under another name first, so that a copy that was interrupted is not taken for a whole one.
        const fs::path part = fs::path(to).concat(".part");
        fs::remove_all(part);
        fs::copy(from, part, fs::copy_options::recursive | fs::copy_options::skip_symlinks);
        fs::rename(part, to);
    };
    const fs::path stick = game.root / "ms0", saves = stick / "PSP" / "SAVEDATA", own = stick / "PSP" / "GAME" / "HOMEBREW";
    const auto merge = [&](const fs::path& folder) {
        if (!fs::is_directory(folder)) return;
        for (fs::recursive_directory_iterator it(folder), end; it != end; ++it) {
            // A save is only copied as a whole, and the files of homebrew stay with it.
            const bool save = it->path().parent_path() == saves, is_folder = it->is_directory();
            if (it->path() == own || save) it.disable_recursion_pending();
            if (it->path() == own || (is_folder && !save)) continue;
            copy(it->path(), game.system / it->path().lexically_relative(game.root));
        }
    };
    merge(stick);
    if (game.menu) merge(game.root / "flash1");
    // Once only, even if there was nothing to copy: what is deleted from the shared one later must not come back.
    std::ofstream(note) << "What was in ms0 here has been copied to the memory stick that all games share:\n" << (game.system / "ms0").string() << "\n";
}

std::string disc_game_file(const Game& game) {
    const auto utf8 = [](const fs::path& text) {
        const auto name = text.u8string();
        return std::string(name.begin(), name.end());
    };
    std::string out = utf8(game.program) + "\n";
    for (const auto& argument : start_arguments(game)) out += utf8(argument) + "\n";
    return out;
}

void keep_one_menu(std::vector<Game>& games) {
    const auto usable = std::find_if(games.begin(), games.end(), [](const Game& game) { return game.menu && !game.encrypted; });
    const auto kept = usable != games.end() ? usable : std::find_if(games.begin(), games.end(), [](const Game& game) { return game.menu; });
    if (kept == games.end()) return;
    const std::filesystem::path file = kept->file;
    std::erase_if(games, [&](const Game& game) { return game.menu && game.file != file; });
}

std::string setting(std::string_view text, std::string_view name) {
    const auto place = find_value(text, name);
    return place ? std::string(trim(text.substr(place->first, place->second - place->first))) : std::string();
}

std::string with_setting(std::string text, std::string_view name, std::string_view value) {
    const auto place = find_value(text, name);
    if (!place) {
        if (!text.empty() && text.back() != '\n') text += '\n';
        return text.append(name).append(" = ").append(value).append("\n");
    }
    std::string written = " " + std::string(value);
    const size_t before = place->second - place->first;
    if (place->second < text.size() && text[place->second] == '#') { // keep the comments in their column
        written.resize(std::max(before, written.size() + 1), ' ');
    }
    return text.replace(place->first, before, written);
}

const std::vector<const char*>& key_settings() {
    static const std::vector<const char*> all = {"up", "down", "left", "right", "cross", "circle", "square", "triangle", "l", "r",
                                                 "start", "select", "home", "stick_up", "stick_down", "stick_left", "stick_right",
                                                 "toggle_full_screen", "toggle_pause", "toggle_mute", "volume_down", "volume_up",
                                                 "screenshot", "toggle_fast", "toggle_slow", "change_disc"};
    return all;
}

std::string setting_or_usual(std::string_view text, std::string_view name) {
    return find_value(text, name) ? setting(text, name) : setting(default_settings_text(), name);
}

std::string with_key(std::string text, std::string_view action, uint16_t key) {
    const std::string chosen = key_name(key);
    if (chosen.empty()) return text;
    const auto is_pad = [](std::string_view name) { return lower(std::string(name)).starts_with("pad"); };
    // The keys of a button without some of them.
    const auto keep = [&](const std::string& name, const auto& stays) {
        std::string out;
        const std::string now = setting_or_usual(text, name);
        for (std::string_view rest = now; !rest.empty();) {
            const size_t comma = std::min(rest.find(','), rest.size());
            const std::string_view one = trim(rest.substr(0, comma));
            rest.remove_prefix(std::min(comma + 1, rest.size()));
            if (one.empty() || lower(std::string(one)) == "none" || !stays(one)) continue;
            out.append(out.empty() ? "" : ", ").append(one);
        }
        return out;
    };
    for (const char* name : key_settings()) {
        if (name == action) continue;
        const std::string now = keep(name, [](std::string_view) { return true; });
        const std::string left = keep(name, [&](std::string_view one) { return lower(std::string(one)) != lower(chosen); });
        if (left != now) text = with_setting(std::move(text), name, left.empty() ? "None" : left);
    }
    const std::string left = keep(std::string(action), [&](std::string_view one) { return is_pad(one) != is_pad(chosen); });
    const std::string both = left.empty() ? chosen : is_pad(chosen) ? left + ", " + chosen : chosen + ", " + left;
    return with_setting(std::move(text), action, both);
}

std::string with_settings_of(std::string text, std::string_view other) {
    const std::string usual = default_settings_text();
    for (std::string_view rest = usual; !rest.empty();) {
        const size_t end = std::min(rest.find('\n'), rest.size());
        const std::string_view code = rest.substr(0, end);
        rest.remove_prefix(std::min(end + 1, rest.size()));
        const std::string_view line = code.substr(0, code.find('#'));
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) continue;
        const std::string name(trim(line.substr(0, equals)));
        if (name != "save_textures") text = with_setting(std::move(text), name, setting_or_usual(other, name));
    }
    return text;
}

const std::vector<Preset>& presets() {
    const auto preset = [](const char* name, const char* sharpness, const char* smooth_colors, const char* smooth_edges,
                           const char* better_enlarging, const char* crispness, const char* clear_textures,
                           const char* shaded_corners, const char* shadows, const char* glow) {
        return Preset{name, {{"sharpness", sharpness}, {"smooth_colors", smooth_colors}, {"smooth_edges", smooth_edges},
                             {"better_enlarging", better_enlarging}, {"crispness", crispness}, {"clear_textures", clear_textures},
                             {"shaded_corners", shaded_corners}, {"shadows", shadows}, {"glow", glow}}};
    };
    static const std::vector<Preset> all = {
        preset("As on a PSP", "1", "no", "no", "no", "0", "1", "0", "0", "0"),
        preset("Sharp", "auto", "yes", "no", "no", "0", "1", "0", "0", "0"), // what a new settings file has
        preset("Enhanced", "auto", "yes", "yes", "yes", "20", "8", "50", "50", "25"),
        preset("Maximum", "4", "yes", "yes", "yes", "40", "16", "100", "100", "50"),
    };
    return all;
}

size_t preset_of(std::string_view text) {
    const std::string usual = default_settings_text();
    const auto fits = [&](const Preset& preset) {
        return std::all_of(preset.settings.begin(), preset.settings.end(), [&](const auto& wanted) {
            const std::string now = setting(text, wanted.first);
            return lower(now.empty() ? setting(usual, wanted.first) : now) == wanted.second;
        });
    };
    return static_cast<size_t>(std::find_if(presets().begin(), presets().end(), fits) - presets().begin());
}

std::string with_preset(std::string text, const Preset& preset) {
    for (const auto& [name, value] : preset.settings) text = with_setting(std::move(text), name, value);
    return text;
}

std::vector<BuildStep> build_steps(const Game& game, const fs::path& recompiler, const fs::path& source) {
    const fs::path code = game.folder() / "code", build = code / "build";
    const fs::path modules = game.folder() / "modules", reports = game.folder() / "runs";
    std::error_code ignored;
    BuildStep translate{"Translating the game", recompiler, {game.file.wstring(), L"--out", code.wstring()}};
    if (fs::is_directory(modules, ignored)) {
        translate.arguments.insert(translate.arguments.end(), {L"--modules", modules.wstring()});
    }
    if (fs::is_directory(reports, ignored)) {
        translate.arguments.insert(translate.arguments.end(), {L"--entries", reports.wstring()});
    }
    return {std::move(translate),
            {"Preparing the build", "cmake",
             {L"-S", code.wstring(), L"-B", build.wstring(), L"-DANYPSP_SOURCE_DIR=" + source.wstring(),
              L"-DANYPSP_BUILD_TESTS=OFF", L"-DCMAKE_BUILD_TYPE=Release"}},
            {"Building the game", "cmake",
             {L"--build", build.wstring(), L"--config", L"Release", L"--target", L"recompiled_app", L"--parallel"}}};
}

fs::path own_compiler(const fs::path& launcher_folder) {
    std::error_code ignored;
    const fs::path folder = launcher_folder / "compiler";
    return fs::is_regular_file(folder / "anypsp" / "version.txt", ignored) ? folder : fs::path();
}

CompilerSteps compiler_steps(const Game& game, const fs::path& compiler) {
    const fs::path code = game.folder() / "code", result = build_result(game), parts = compiler / "anypsp";
    // What another version of AnyPSP compiled does not fit.
    std::string version;
    std::getline(std::ifstream(parts / "version.txt"), version);
    std::erase_if(version, [](char c) { return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '-'); });
    const fs::path objects = code / ("objects-" + version);
    std::error_code ignored;
    for (const auto& entry : fs::directory_iterator(code)) {
        const fs::path& path = entry.path();
        if (entry.is_directory() && path.filename().native().starts_with(fs::path("objects-").native()) && path != objects) fs::remove_all(path, ignored);
    }
    fs::create_directories(objects);
    fs::create_directories(result.parent_path());

    const fs::path program = compiler / "bin" / "clang-23.exe";
    const std::wstring options = L"@" + (parts / "options.txt").wstring();
    CompilerSteps steps;
    std::vector<std::pair<uintmax_t, BuildStep>> files;
    std::ofstream list(objects / "all.txt", std::ios::binary); // a command line has no room for the names of all files
    fs::file_time_type shared = fs::file_time_type::min();
    for (const auto& entry : fs::directory_iterator(code)) {
        if (has_type(entry.path(), ".hpp")) shared = std::max(shared, entry.last_write_time());
    }
    for (const auto& entry : fs::directory_iterator(code)) {
        if (!has_type(entry.path(), ".cpp")) continue;
        const fs::path object = objects / entry.path().filename().replace_extension(".o");
        list << "code/" << objects.filename().string() << "/" << object.filename().string() << "\n";
        if (fs::is_regular_file(object, ignored) && fs::last_write_time(object) > std::max(shared, entry.last_write_time())) continue;
        files.push_back({entry.file_size(), {"Building the game", program,
                                             {options, L"-I", (parts / "include").wstring(), L"-c", entry.path().wstring(), L"-o", object.wstring()},
                                             fs::path(object).replace_extension(".txt")}});
    }
    // Large ones first, so that in the end none is waited for alone.
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (auto& file : files) steps.files.push_back(std::move(file.second));
    steps.link = {"Putting the game together", program,
                  {options, L"-o", result.wstring(), L"@" + fs::relative(objects / "all.txt", game.folder()).wstring(),
                   L"-L", (parts / "lib").wstring(), L"@" + (parts / "libraries.txt").wstring()}};
    return steps;
}

void forget_moved_build(const Game& game) {
    constexpr std::string_view kFrom = "CMAKE_HOME_DIRECTORY:INTERNAL=";
    const fs::path code = game.folder() / "code", build = code / "build";
    bool moved = false;
    {
        std::ifstream cache(build / "CMakeCache.txt");
        for (std::string line; std::getline(cache, line);) {
            if (!line.starts_with(kFrom)) continue;
            const std::string from = line.substr(kFrom.size());
            std::error_code gone;
            moved = !fs::equivalent(fs::path(std::u8string(from.begin(), from.end())), code, gone);
        }
    }
    std::error_code ignored;
    if (moved) fs::remove_all(build, ignored);
}

/// Copies what is missing or older there. Files that were copied from a PSP are often read-only and hidden, and such
/// files cannot be overwritten on Windows, only replaced.
static void copy_newer(const fs::path& from, const fs::path& to) {
    fs::create_directories(to);
    for (const auto& entry : fs::recursive_directory_iterator(from)) {
        const fs::path target = to / entry.path().lexically_relative(from);
        if (entry.is_symlink()) continue;
        if (entry.is_directory()) {
            fs::create_directories(target);
        } else if (entry.is_regular_file()) {
            if (fs::exists(target)) {
                if (entry.last_write_time() <= fs::last_write_time(target)) continue;
                fs::permissions(target, fs::perms::owner_write, fs::perm_options::add);
                fs::remove(target);
            }
            fs::copy_file(entry.path(), target);
        }
    }
}

void copy_files(const Game& game) {
    if (game.menu) {
        const fs::path flash0 = game.file.parent_path().parent_path().parent_path();
        const fs::path flash1 = flash0.parent_path() / (flash0.filename() == "F0" ? "F1" : "flash1");
        for (const auto& [from, to] : {std::pair(flash0, game.system / "flash0"), std::pair(flash1, game.system / "flash1")}) {
            fs::create_directories(to);
            std::error_code ignored;
            if (fs::is_directory(from, ignored) && !fs::equivalent(from, to, ignored)) copy_newer(from, to); // the menu makes new settings when there are none
        }
        return;
    }
    const fs::path from = fs::weakly_canonical(game.file.parent_path()), to = fs::weakly_canonical(game.root / "ms0" / "PSP" / "GAME" / "HOMEBREW");
    if (std::mismatch(from.begin(), from.end(), to.begin(), to.end()).first == from.end()) {
        throw fs::filesystem_error("AnyPSP's own folder is inside that of the game", from, to, std::make_error_code(std::errc::invalid_argument));
    }
    copy_newer(from, to);
}

fs::path build_result(const Game& game) {
    return game.folder() / "code" / "build" / "Release" / "recompiled_app.exe";
}

std::vector<std::wstring> start_arguments(const Game& game) {
    std::vector<std::wstring> out = {L"--window", L"--root", game.root.wstring()};
    if (!game.system.empty()) out.insert(out.end(), {fs::path(kSystemOption).wstring(), game.system.wstring()});
    if (game.has_disc()) out.insert(out.end(), {L"--disc", game.file.wstring()});
    if (!game.built_elsewhere) {
        // A program only reports the code that its own build lacked, so every run gets a report of its own.
        fs::path report;
        std::error_code ignored;
        for (int number = 1; report.empty() || fs::exists(report, ignored); ++number) {
            report = game.folder() / "runs" / (std::to_string(number) + ".json");
        }
        out.insert(out.end(), {L"--keep-modules", (game.folder() / "modules").wstring(), L"--report", report.wstring()});
    }
    return out;
}

GameNotes read_notes(std::string_view text) {
    GameNotes out;
    std::istringstream in{std::string(text)};
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t space = line.find(' ', 2);
        if (line.size() < 2 || (line[0] != '*' && line[0] != '-') || line[1] != ' ' || space == std::string::npos) continue;
        GameNote note{line[0] == '*'};
        if (std::from_chars(line.data() + 2, line.data() + space, note.last_played).ec != std::errc{}) continue;
        const std::string file = line.substr(space + 1);
        out[fs::path(std::u8string(file.begin(), file.end()))] = note;
    }
    return out;
}

std::string write_notes(const GameNotes& notes) {
    std::string out;
    for (const auto& [file, note] : notes) {
        if (!note.favourite && note.last_played == 0) continue;
        const auto name = file.u8string();
        out += (note.favourite ? "* " : "- ") + std::to_string(note.last_played) + " " + std::string(name.begin(), name.end()) + "\n";
    }
    return out;
}

std::vector<size_t> games_to_show(const std::vector<Game>& games, const GameNotes& notes, std::string_view search, bool last_played_first) {
    const auto small = [](std::string text) {
        for (char& c : text) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return text;
    };
    std::vector<std::string> words;
    std::istringstream in(small(std::string(search)));
    for (std::string word; in >> word;) words.push_back(word);
    const auto note_of = [&](size_t i) {
        const auto note = notes.find(games[i].file);
        return note == notes.end() ? GameNote{} : note->second;
    };
    std::vector<size_t> out;
    for (size_t i = 0; i < games.size(); ++i) {
        const auto file = games[i].name().u8string();
        const std::string all = small(games[i].title + "\n" + games[i].id + "\n" + std::string(file.begin(), file.end()));
        if (std::all_of(words.begin(), words.end(), [&](const std::string& word) { return all.find(word) != std::string::npos; })) out.push_back(i);
    }
    std::stable_sort(out.begin(), out.end(), [&](size_t a, size_t b) {
        const GameNote first = note_of(a), second = note_of(b);
        if (first.favourite != second.favourite) return first.favourite;
        return last_played_first && first.last_played > second.last_played;
    });
    return out;
}

std::string stop_reason(std::string_view report) {
    const auto text = [&](const std::string& name) {
        const std::string start = "\"" + name + "\": \"";
        std::string out;
        size_t at = report.find(start);
        if (at == std::string_view::npos) return out;
        for (at += start.size(); at < report.size() && report[at] != '"'; ++at) {
            const bool escaped = report[at] == '\\' && at + 1 < report.size();
            if (escaped) ++at;
            out += escaped && (report[at] == 'n' || report[at] == 'r' || report[at] == 't') ? ' ' : report[at];
        }
        return out;
    };
    const std::string kind = text("kind");
    if (kind.empty()) return {};
    if (kind == "missing_nid") {
        const std::string name = text("symbol_hint"), nid = text("nid");
        return "The game needs a function that AnyPSP does not have yet: " + (name.empty() ? nid : name + " (" + nid + ")") + " of " +
               text("module") + ".";
    }
    return "The game stopped with an error: " + text("message");
}

std::wstring command_line(const fs::path& program, const std::vector<std::wstring>& arguments) {
    std::wstring line = L"\"" + program.wstring() + L"\"";
    for (const auto& argument : arguments) {
        line += L' ';
        if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos) {
            line += argument;
            continue;
        }
        line += L'"';
        size_t backslashes = 0;
        for (const wchar_t c : argument) {
            // Backslashes only count as such before a quote.
            if (c == L'"') line.append(backslashes + 1, L'\\');
            backslashes = c == L'\\' ? backslashes + 1 : 0;
            line += c;
        }
        line.append(backslashes, L'\\');
        line += L'"';
    }
    return line;
}

} // namespace anypsp::launcher
