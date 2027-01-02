#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace anypsp::launcher {

/// A game as the launcher shows it.
struct Game {
    std::filesystem::path file;      ///< the ISO or CSO image of its disc, the EBOOT.PBP of homebrew, or the program of the PSP's menu
    std::string title, id;           ///< UTF-8, from its PARAM.SFO
    std::vector<uint8_t> icon;       ///< a PNG file, or empty
    std::vector<uint8_t> background; ///< the same, as large as the PSP's screen
    std::filesystem::path program;   ///< the built game. The file may not exist yet
    std::filesystem::path root;      ///< its root folder with settings, and the files of homebrew
    std::filesystem::path system;    ///< has the memory stick `ms0` and the PSP's files `flash0` and `flash1`, for all games
    bool homebrew = false;           ///< has no disc, but files of its own beside the EBOOT.PBP
    bool menu = false;               ///< the PSP's own menu, from the user's firmware
    bool built_elsewhere = false;    ///< the program was found beside the disc
    bool encrypted = false;          ///< cannot be built: the disc only has an encrypted program, and there is no other one beside it

    std::filesystem::path folder() const { return program.parent_path(); }
    /// What the user calls it: the name of the image, or of homebrew's folder.
    std::filesystem::path name() const { return homebrew ? file.parent_path().filename() : file.stem(); }
    bool has_disc() const { return !homebrew && !menu; }
};

/// Reads what a disc or an EBOOT.PBP says about itself. Nothing when it is not one of a game.
std::optional<Game> read_game(const std::filesystem::path& file);

/// The games in a folder and in the folders directly in it, by title. Homebrew has to be in a folder of its own, as on
/// a memory stick; when `folder` is a whole memory stick, that in its PSP/GAME is found too. A game goes into its own folder in `built`, so
/// that nothing is written beside the discs. Only when a folder has one disc, one program and an `anypsp_root`, that
/// program is taken as the built game, unless it is too old (see uses_shared_folder()). A folder with the decrypted firmware of a PSP, in `flash0` and `flash1` or `F0` and
/// `F1`, gives the PSP's menu.
std::vector<Game> find_games(const std::filesystem::path& folder, const std::filesystem::path& built);

/// What the launcher remembers about a game.
struct GameNote {
    bool favourite = false;
    int64_t last_played = 0; ///< in seconds since 1970, or 0
};
using GameNotes = std::map<std::filesystem::path, GameNote>; // by Game::file

/// One line for each game: `*` or `-`, the time, and the file.
GameNotes read_notes(std::string_view text);
std::string write_notes(const GameNotes& notes);

/// The places in `games` of those whose title, number or file name has all words of `search`, in capital or small letters. Favourites
/// come first; each part is in the order of `games`, or the game that was played last comes first.
std::vector<size_t> games_to_show(const std::vector<Game>& games, const GameNotes& notes, std::string_view search, bool last_played_first);

/// Whether a built program knows the folder with the memory stick for all games. Older ones only look into their own root.
bool uses_shared_folder(const std::filesystem::path& program);

/// Earlier every game had a memory stick of its own, and the menu its own settings. Copies what is there to the shared ones, once for each
/// game and without replacing anything. The old files stay. Throws std::filesystem::filesystem_error.
void copy_to_shared_folder(const Game& game);

/// What the PSP's menu needs to start the game on the disc as its built program: the file for the option `--disc-game`.
std::string disc_game_file(const Game& game);

/// Several folders can have firmware. Leaves one menu, if possible one that can be built.
void keep_one_menu(std::vector<Game>& games);

/// One value of a settings file (see default_settings_text()), or nothing.
std::string setting(std::string_view text, std::string_view name);

/// Sets one value and leaves everything else, also the comments, as it is.
std::string with_setting(std::string text, std::string_view name, std::string_view value);

/// The names of the settings that say what keys do, in the order in which the file has them.
const std::vector<const char*>& key_settings();

/// The value that counts: of the file, or the usual one when it lacks the setting.
std::string setting_or_usual(std::string_view text, std::string_view name);

/// Gives a button of the PSP another key, or another button of a gamepad: the one of the same kind that it had goes, the
/// other kind stays. A key can only do one thing, so another button loses it.
std::string with_key(std::string text, std::string_view action, uint16_t key);

/// Takes over all settings of another file, except for saving textures, which is work on one game.
std::string with_settings_of(std::string text, std::string_view other);

/// Settings for the picture that go together.
struct Preset {
    std::string name; ///< for the user
    std::vector<std::pair<std::string, std::string>> settings;
};
const std::vector<Preset>& presets();

/// The place in presets() of the one that a settings file has all values of, or their number when it has a mixture.
size_t preset_of(std::string_view text);
std::string with_preset(std::string text, const Preset& preset);

/// A step of building a game.
struct BuildStep {
    std::string what;                    ///< for the user
    std::filesystem::path program;
    std::vector<std::wstring> arguments;
    std::filesystem::path output = {}; ///< for its messages, if not the same file as for the others
};

/// How to build a game. Uses the code that the game loaded in earlier runs, if start_arguments() let it be saved.
std::vector<BuildStep> build_steps(const Game& game, const std::filesystem::path& recompiler,
                                   const std::filesystem::path& source);

/// The download of AnyPSP has a compiler in this folder beside the launcher, with the finished parts of AnyPSP that
/// every game needs. Without it, games are built with CMake and the compiler of the user.
std::filesystem::path own_compiler(const std::filesystem::path& launcher_folder);

/// What to do with the compiler of the download once the game is translated.
struct CompilerSteps {
    std::vector<BuildStep> files; ///< in any order, also at the same time; those that did not change are left out
    BuildStep link;
};
CompilerSteps compiler_steps(const Game& game, const std::filesystem::path& compiler);

/// CMake refuses to go on with a build whose folder was moved or copied, so that one is removed and made again.
void forget_moved_build(const Game& game);

/// Copies the files of homebrew, or the firmware for the menu, to where the program looks for them. What it has changed
/// there since stays, unless the user has a newer file. Throws std::filesystem::filesystem_error.
void copy_files(const Game& game);

/// Where the last build step leaves the program, to be copied to Game::program.
std::filesystem::path build_result(const Game& game);

/// How to start a built game. Its folder needs a folder `runs` for reports.
std::vector<std::wstring> start_arguments(const Game& game);

/// Why a game stopped, for the user, from the report of its run (docs/dev/DIAGNOSTICS.md). Empty when it ended normally.
std::string stop_reason(std::string_view report);

/// Joins arguments the way Windows programs take them apart.
std::wstring command_line(const std::filesystem::path& program, const std::vector<std::wstring>& arguments);

} // namespace anypsp::launcher
