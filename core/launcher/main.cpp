// The launcher: one window with all games, that builds and starts them and changes their settings.
#include "launcher/build_job.hpp"
#include "launcher/firmware.hpp"
#include "launcher/library.hpp"
#include "runtime/cheats.hpp"
#include "runtime/host_gamepad.hpp"

#include <windows.h>
#include <windowsx.h>

#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <ctime>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>

namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using namespace anypsp::launcher;

constexpr UINT kBuildFinished = WM_APP + 1;
constexpr UINT_PTR kPadTimer = 1, kProgressTimer = 2;
constexpr float kTile = 216.0f, kTileHeight = 120.0f, kTileStep = 240.0f, kRowStep = 172.0f;
constexpr float kTop = 128.0f, kLeft = 32.0f, kBar = 108.0f, kPanel = 400.0f, kRow = 29.0f, kKeyRow = 25.0f;

struct Choice {
    const char* name;  ///< in the settings file
    const wchar_t* label;
    std::vector<std::pair<const char*, const wchar_t*>> values;
};

constexpr char kPreset[] = "preset"; // not a setting, but sets several
constexpr char kGroup[] = "";        // only a heading
constexpr char kKeysPage[] = "keys";    // leads to the list of keys
constexpr char kCheatsPage[] = "cheats"; // leads to the list of cheats
constexpr char kForAll[] = "for_all";   // gives all games these settings

const std::vector<Choice>& choices() {
    static const std::vector<Choice> all = {
        {kGroup, L"Graphics", {}},
        {kPreset, L"Preset", {}},
        {"sharpness", L"Sharpness", {{"auto", L"Automatic"}, {"1", L"As on a PSP"}, {"2", L"2x"}, {"3", L"3x"}, {"4", L"4x"}, {"6", L"6x"}, {"8", L"8x"}}},
        {"smooth_edges", L"Smooth edges", {{"no", L"Off"}, {"yes", L"On"}}},
        {"better_enlarging", L"Better enlarging", {{"no", L"Off"}, {"yes", L"On"}}},
        {"crispness", L"Crispness", {{"0", L"Off"}, {"20", L"20 %"}, {"40", L"40 %"}, {"60", L"60 %"}, {"80", L"80 %"}, {"100", L"100 %"}}},
        {"clear_textures", L"Clear textures", {{"1", L"Off"}, {"2", L"2x"}, {"4", L"4x"}, {"8", L"8x"}, {"16", L"16x"}}},
        {"shaded_corners", L"Shaded corners", {{"0", L"Off"}, {"25", L"25 %"}, {"50", L"50 %"}, {"75", L"75 %"}, {"100", L"100 %"}}},
        {"shadows", L"Shadows", {{"0", L"Off"}, {"25", L"25 %"}, {"50", L"50 %"}, {"75", L"75 %"}, {"100", L"100 %"}}},
        {"glow", L"Glow", {{"0", L"Off"}, {"25", L"25 %"}, {"50", L"50 %"}, {"75", L"75 %"}, {"100", L"100 %"}}},
        {"smooth_colors", L"Smooth colors", {{"no", L"Off"}, {"yes", L"On"}}},
        {"use_graphics_card", L"Draw with the graphics card", {{"no", L"Off"}, {"yes", L"On"}}},
        {kGroup, L"Window and sound", {}},
        {"full_screen", L"Full screen", {{"no", L"Off"}, {"yes", L"On"}}},
        {"window_size", L"Window size", {{"1", L"1x"}, {"2", L"2x"}, {"3", L"3x"}, {"4", L"4x"}}},
        {"whole_pixels", L"Whole pixels only", {{"no", L"Off"}, {"yes", L"On"}}},
        {"volume", L"Volume", {{"0", L"0 %"}, {"25", L"25 %"}, {"50", L"50 %"}, {"75", L"75 %"}, {"100", L"100 %"}}},
        {"pause_in_background", L"Pause in the background", {{"no", L"Off"}, {"yes", L"On"}}},
        {"home_network", L"Multiplayer between computers", {{"no", L"Off"}, {"yes", L"On"}}},
        {"internet", L"Internet for the game", {{"no", L"Off"}, {"yes", L"On"}}},
        {kKeysPage, L"Keys and buttons", {}},
        {kCheatsPage, L"Cheats", {}},
        {kForAll, L"Use these settings for all games", {}},
    };
    return all;
}

/// What key_settings() are for.
const std::vector<const wchar_t*>& key_labels() {
    static const std::vector<const wchar_t*> all = {
        L"Up", L"Down", L"Left", L"Right", L"Cross", L"Circle", L"Square", L"Triangle", L"L", L"R", L"Start", L"Select", L"Home",
        L"Stick up", L"Stick down", L"Stick left", L"Stick right", L"Full screen", L"Pause", L"Sound off", L"Quieter", L"Louder",
        L"Save a picture", L"Faster", L"Slower", L"Change disc"};
    return all;
}

std::wstring wide(std::string_view text) {
    std::wstring out(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

fs::path own_folder() {
    wchar_t path[1024];
    GetModuleFileNameW(nullptr, path, 1024);
    return fs::path(path).parent_path();
}

/// Where the list of folders and the built games are: beside the launcher if it has a folders.txt, else in the user's
/// folder for programs.
fs::path data_folder() {
    std::error_code ignored;
    if (fs::is_regular_file(own_folder() / "folders.txt", ignored)) return own_folder();
    PWSTR local = nullptr;
    fs::path out = own_folder();
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) out = fs::path(local) / "AnyPSP";
    CoTaskMemFree(local);
    return out;
}

class Launcher {
public:
    bool create(HINSTANCE instance) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf())) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(writer_.GetAddressOf()))) ||
            FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pictures_)))) {
            return false;
        }
        title_font_ = font(26.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        font_ = font(15.0f, DWRITE_FONT_WEIGHT_NORMAL);
        small_font_ = font(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
        heading_font_ = font(17.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        state_font_ = font(14.0f, DWRITE_FONT_WEIGHT_NORMAL);
        state_font_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        state_font_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        WNDCLASSEXW type{};
        type.cbSize = sizeof(type);
        type.lpfnWndProc = &Launcher::handle;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        type.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        type.lpszClassName = L"AnyPSPLauncher";
        RegisterClassExW(&type);
        const float scale = static_cast<float>(GetDpiForSystem()) / 96.0f;
        hwnd_ = CreateWindowExW(0, type.lpszClassName, L"AnyPSP", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                static_cast<int>(1100 * scale), static_cast<int>(900 * scale), nullptr, nullptr, instance, this);
        if (!hwnd_) return false;
        search();
        ShowWindow(hwnd_, SW_SHOWDEFAULT);
        SetTimer(hwnd_, kPadTimer, 30, nullptr);
        return true;
    }

private:
    struct Button {
        D2D1_RECT_F place;
        std::function<void()> action;
        bool is_command = false; ///< can be reached with the arrow keys after F6
    };

    ComPtr<IDWriteTextFormat> font(float size, DWRITE_FONT_WEIGHT weight) {
        ComPtr<IDWriteTextFormat> out;
        writer_->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &out);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ComPtr<IDWriteInlineObject> dots;
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (SUCCEEDED(writer_->CreateEllipsisTrimmingSign(out.Get(), &dots))) out->SetTrimming(&trimming, dots.Get());
        return out;
    }

    // ---- The games ----

    void search() {
        const fs::path before = games_.empty() ? fs::path() : games_[selected_].file;
        folders_.clear();
        std::ifstream in(data_ / "folders.txt", std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) folders_.push_back(wide(line));
        }
        games_.clear();
        for (const auto& folder : folders_) {
            auto found = find_games(folder, data_ / "built");
            std::move(found.begin(), found.end(), std::back_inserter(games_));
        }
        keep_one_menu(games_);
        notes_ = read_notes(read_text(data_ / "games.txt"));
        by_time_ = setting(read_text(data_ / "launcher.ini"), "order") == "last_played";
        covers_.clear();
        background_.Reset();
        selected_ = 0;
        for (size_t i = 0; i < games_.size(); ++i) {
            if (games_[i].file == before) selected_ = i;
        }
        const std::string disc = read_text(data_ / "disc.txt");
        disc_ = disc.empty() ? fs::path() : fs::path(std::u8string(disc.begin(), disc.end()));
        select(selected_);
        sort_games();
    }

    // ---- Finding a game ----

    /// Chooses which games are in the window, and in which order.
    void sort_games() {
        shown_ = games_to_show(games_, notes_, search_, by_time_);
        if (!shown_.empty() && std::find(shown_.begin(), shown_.end(), selected_) == shown_.end()) select(shown_.front());
        if (shown_.empty()) show_settings_ = false;
        reveal_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void save_notes() { std::ofstream(data_ / "games.txt", std::ios::binary) << write_notes(notes_); }

    void toggle_favourite() {
        if (shown_.empty()) return;
        bool& favourite = notes_[games_[selected_].file].favourite;
        favourite = !favourite;
        save_notes();
        sort_games();
    }

    bool is_favourite(size_t index) const {
        const auto note = notes_.find(games_[index].file);
        return note != notes_.end() && note->second.favourite;
    }

    void toggle_order() {
        by_time_ = !by_time_;
        std::ofstream(data_ / "launcher.ini", std::ios::binary) << "order = " << (by_time_ ? "last_played" : "name") << "\n";
        sort_games();
    }

    /// Whoever types while the games are in front searches for one.
    void type_letter(wchar_t c) {
        if (show_settings_ || waiting_ || games_.empty()) return;
        if (c == L'\b') {
            if (search_.empty()) return;
            while (!search_.empty() && (static_cast<uint8_t>(search_.back()) & 0xC0u) == 0x80u) search_.pop_back();
            search_.pop_back();
        } else if (c < L' ' || (c == L' ' && search_.empty()) || (c >= 0xD800 && c < 0xE000)) {
            return;
        } else {
            char bytes[4];
            search_.append(bytes, static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, &c, 1, bytes, 4, nullptr, nullptr)));
        }
        on_commands_ = false;
        sort_games();
    }

    /// Asks for a folder. Empty when the user changed their mind.
    fs::path ask_for_folder(const wchar_t* title) {
        ComPtr<IFileOpenDialog> dialog;
        ComPtr<IShellItem> item;
        PWSTR path = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
        dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        dialog->SetTitle(title);
        if (FAILED(dialog->Show(hwnd_)) || FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
        fs::path folder = path;
        CoTaskMemFree(path);
        return folder;
    }

    void add_folder() {
        const fs::path folder = ask_for_folder(L"Folder with your games (.iso, .cso, or folders with an EBOOT.PBP)");
        if (!folder.empty()) add(folder);
    }

    void add_firmware() {
        const fs::path chosen = ask_for_folder(L"Folder with \u201Cflash0\u201D and \u201Cflash1\u201D of your own PSP, decrypted");
        if (chosen.empty()) return;
        const Firmware firmware = check_firmware(chosen);
        std::wstring result = wide(describe(firmware));
        if (firmware.usable()) {
            add(firmware.folder);
            const auto menu = std::find_if(games_.begin(), games_.end(), [](const Game& game) { return game.menu; });
            if (menu != games_.end()) {
                select(static_cast<size_t>(menu - games_.begin()));
                const fs::path used = menu->file.parent_path().parent_path().parent_path().parent_path();
                if (used != firmware.folder) result += L"\n\nThe list has one PSP menu. It still uses the firmware that you added first:\n" + used.wstring();
            }
        }
        MessageBoxW(hwnd_, result.c_str(), L"PSP firmware", MB_OK | (firmware.usable() ? MB_ICONINFORMATION : MB_ICONWARNING));
    }

    void add(const fs::path& folder) {
        if (std::find(folders_.begin(), folders_.end(), folder) == folders_.end()) {
            std::error_code ignored;
            fs::create_directories(data_, ignored);
            const auto name = folder.u8string();
            std::string text = read_text(data_ / "folders.txt");
            if (!text.empty() && text.back() != '\n') text += '\n';
            text.append(name.begin(), name.end()).append("\n");
            std::ofstream(data_ / "folders.txt", std::ios::binary) << text;
        }
        search();
    }

    void select(size_t index) {
        if (index != selected_) message_.clear();
        selected_ = index;
        waiting_ = sure_ = false;
        background_.Reset();
        settings_.clear();
        if (!games_.empty()) {
            settings_ = read_text(games_[index].root / "anypsp.ini");
            if (settings_.empty()) settings_ = read_text(data_ / "anypsp.ini"); // the choice for all games
            if (settings_.empty()) settings_ = anypsp::default_settings_text();
        }
        look_at_program();
        reveal_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void look_at_program() {
        std::error_code ignored;
        exists_ = !games_.empty() && fs::is_regular_file(games_[selected_].program, ignored);
        ready_ = exists_ && uses_shared_folder(games_[selected_].program);
    }

    /// Programs that are too old for the shared memory stick do not count.
    bool built() const { return ready_; }

    // ---- The disc in the PSP ----

    /// The game whose disc the PSP's menu shows, or null.
    const Game* disc_game() const {
        const auto disc = std::find_if(games_.begin(), games_.end(), [&](const Game& game) { return game.has_disc() && game.file == disc_; });
        return disc == games_.end() ? nullptr : &*disc;
    }

    void insert_disc(const fs::path& file) {
        disc_ = file;
        const auto name = file.u8string();
        std::error_code ignored;
        fs::create_directories(data_, ignored);
        std::ofstream(data_ / "disc.txt", std::ios::binary) << std::string(name.begin(), name.end());
        message_ = game_ && games_[selected_].menu ? L"The disc counts from the next start." : L"";
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    /// The next game that can be played, and after the last one no disc.
    void change_disc() {
        const Game* now = disc_game();
        for (size_t i = now ? static_cast<size_t>(now - games_.data()) + 1 : 0; i < games_.size(); ++i) {
            if (games_[i].has_disc() && !games_[i].encrypted) return insert_disc(games_[i].file);
        }
        insert_disc({});
    }

    /// Every game had a memory stick of its own before. False when its files cannot be copied to the one for all games.
    bool share_memory_stick() {
        try {
            for (const Game& game : games_) copy_to_shared_folder(game);
            return true;
        } catch (const fs::filesystem_error& error) {
            message_ = L"The saves of earlier versions cannot be copied to the shared memory stick: " + error.path1().wstring();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return false;
        }
    }

    /// A built game contains the AnyPSP of its time and knows nothing of newer settings.
    bool outdated() const {
        std::error_code ignored;
        const fs::path recompiler = own_folder() / "anypsp-recomp.exe";
        return built() && !games_[selected_].built_elsewhere && fs::is_regular_file(recompiler, ignored) &&
               fs::last_write_time(games_[selected_].program, ignored) < fs::last_write_time(recompiler, ignored);
    }

    /// Makes the folders that a game needs, and its settings from the choice for all games.
    void prepare(const Game& game) {
        std::error_code ignored;
        fs::create_directories(game.root, ignored);
        if (!game.built_elsewhere) fs::create_directories(game.folder() / "runs", ignored);
        if (fs::exists(game.root / "anypsp.ini", ignored)) return;
        const std::string all = read_text(data_ / "anypsp.ini");
        write_settings(game.root, all.empty() ? anypsp::default_settings_text() : all);
    }

    void play() {
        if (shown_.empty() || game_) return;
        if (!built()) return build(selected_);
        const Game& game = games_[selected_];
        const Game* const disc = game.menu ? disc_game() : nullptr;
        if (is_being_built(game) || (disc && is_being_built(*disc))) return;
        if (disc && !uses_shared_folder(disc->program)) {
            build(static_cast<size_t>(disc - games_.data()));
            message_ = L"The game on the disc is built first. Then choose \u201CPlay\u201D again.";
            return;
        }
        if (!share_memory_stick()) return;
        std::error_code ignored;
        fs::create_directories(data_ / "logs", ignored);
        prepare(game);
        const auto log = data_ / "logs" / (game.name().wstring() + L".txt");
        std::vector<std::wstring> arguments = start_arguments(game);
        if (game.built_elsewhere) arguments.insert(arguments.end(), {L"--report", fs::path(log).replace_extension(L".json").wstring()});
        reports_ = {arguments.back()};
        if (disc) {
            prepare(*disc);
            const auto disc_arguments = start_arguments(*disc);
            if (!disc->built_elsewhere) reports_.push_back(disc_arguments.back());
            std::ofstream(data_ / "disc-game.txt", std::ios::binary) << disc_game_file(*disc);
            arguments.insert(arguments.end(), {L"--disc", disc->file.wstring(), L"--disc-game", (data_ / "disc-game.txt").wstring()});
        }
        for (const auto& report : reports_) fs::remove(report, ignored);
        game_ = start_program(game.program, arguments, game.folder(), log, false);
        message_ = game_ ? L"" : L"The game cannot be started.";
        if (game_) {
            notes_[game.file].last_played = static_cast<int64_t>(std::time(nullptr));
            save_notes();
            sort_games();
            SetTimer(hwnd_, kProgressTimer, 500, nullptr);
            ShowWindow(hwnd_, SW_MINIMIZE);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    bool is_being_built(const Game& game) const { return job_.running() && job_.file() == game.file; }
    bool waits_for_build(const Game& game) const { return std::find(queue_.begin(), queue_.end(), game.file) != queue_.end(); }

    /// Builds a game, or puts it behind those that are built now.
    void build(size_t index) {
        if (index >= games_.size() || games_[index].built_elsewhere || games_[index].encrypted || is_being_built(games_[index])) return;
        if (waits_for_build(games_[index])) { // changed their mind
            std::erase(queue_, games_[index].file);
        } else {
            queue_.push_back(games_[index].file);
        }
        message_.clear();
        build_next();
    }

    /// All games that can be built and are not, or stops with those that wait.
    void build_all() {
        if (!queue_.empty()) {
            queue_.clear();
        } else {
            for (const Game& game : games_) {
                if (!game.encrypted && !game.built_elsewhere && !is_being_built(game) && !uses_shared_folder(game.program)) queue_.push_back(game.file);
            }
            message_ = queue_.empty() ? L"All games that can be built are built." : L"";
        }
        build_next();
    }

    /// Games are built one after another, and none is started while the user plays.
    void build_next() {
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (game_ || job_.running()) return;
        size_t index = games_.size();
        while (index == games_.size() && !queue_.empty()) {
            index = static_cast<size_t>(std::find_if(games_.begin(), games_.end(), [&](const Game& game) { return game.file == queue_.front(); }) - games_.begin());
            queue_.pop_front();
        }
        if (index == games_.size()) return;
        if (!share_memory_stick()) return queue_.clear(); // before the firmware brings settings that are not the user's
        build_start_ = GetTickCount64();
        job_.start(games_[index], own_folder() / "anypsp-recomp.exe", fs::path(wide(ANYPSP_SOURCE_DIR)), own_compiler(own_folder()),
                   [](void* window) { PostMessageW(static_cast<HWND>(window), kBuildFinished, 0, 0); }, hwnd_);
        SetTimer(hwnd_, kProgressTimer, 500, nullptr);
    }

    void build_finished() {
        const auto game = std::find_if(games_.begin(), games_.end(), [&](const Game& one) { return one.file == job_.file(); });
        if (!job_.error().empty()) {
            const std::wstring title = game == games_.end() ? L"" : wide(game->title) + L": ";
            message_ += (message_.empty() ? L"" : L"\n") + title + wide(job_.error());
        }
        look_at_program();
        build_next();
        look_at_game();
    }

    void look_at_game() {
        if (game_ && WaitForSingleObject(game_, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(game_, &code);
            CloseHandle(game_);
            game_ = nullptr;
            std::string reason;
            for (const auto& report : reports_) reason = reason.empty() ? stop_reason(read_text(report)) : reason;
            message_ = !reason.empty() ? wide(reason)
                       : code == 0     ? L""
                                       : L"The game stopped with an error. Its last messages are in the folder \"logs\".";
            settings_.clear();
            select(selected_);
            ShowWindow(hwnd_, SW_RESTORE);
            build_next();
        }
        if (!game_ && !job_.running()) KillTimer(hwnd_, kProgressTimer);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    /// Of the selected game, also when its file is older than the setting.
    std::string value_of(const Choice& choice) const { return setting_or_usual(settings_, choice.name); }

    void save_settings() {
        const bool saved = write_settings(games_[selected_].root, settings_);
        message_ = !saved ? L"The settings cannot be saved." : game_ ? L"Settings count from the next start." : L"";
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    static bool write_settings(const fs::path& folder, const std::string& text) {
        std::error_code ignored;
        fs::create_directories(folder, ignored);
        std::ofstream out(folder / "anypsp.ini", std::ios::binary);
        out << text;
        return static_cast<bool>(out.flush());
    }

    void use_for_all() {
        if (!std::exchange(sure_, true)) {
            message_ = L"This replaces the settings of all " + std::to_wstring(games_.size()) + L" games, also their keys. Choose it again to do it.";
            return InvalidateRect(hwnd_, nullptr, FALSE), void();
        }
        sure_ = false;
        bool saved = write_settings(data_, with_settings_of(anypsp::default_settings_text(), settings_)); // for games to come
        for (const Game& game : games_) {
            std::string text = read_text(game.root / "anypsp.ini");
            if (text.empty()) continue; // gets them at its first start
            saved = write_settings(game.root, with_settings_of(std::move(text), settings_)) && saved;
        }
        message_ = saved ? L"All games have these settings now, and so will new ones." : L"The settings of some games cannot be saved.";
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    /// Reads the game's cheats. The first time they can come out of a collection for many games beside the built ones.
    void open_cheats() {
        const Game& game = games_[selected_];
        cheats_text_ = read_text(game.root / "cheats.ini");
        if (cheats_text_.empty()) cheats_text_ = anypsp::cheats_for_game(read_text(data_ / "cheat.db"), game.id);
        cheats_ = anypsp::Cheats(cheats_text_).all();
        cheat_row_ = first_cheat_ = 0;
        page_ = Page::Cheats;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void change_cheat(size_t row) {
        if (row >= cheats_.size() || !cheats_[row].problem.empty()) return;
        cheat_row_ = row;
        cheats_text_ = anypsp::with_cheat(cheats_text_, cheats_[row], !cheats_[row].on);
        cheats_ = anypsp::Cheats(cheats_text_).all();
        const fs::path root = games_[selected_].root;
        std::error_code ignored;
        fs::create_directories(root, ignored);
        std::ofstream out(root / "cheats.ini", std::ios::binary);
        out << cheats_text_;
        message_ = !out.flush() ? L"The cheats cannot be saved." : game_ ? L"Cheats count from the next start." : L"";
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    /// The next key or button is for the chosen button of the PSP.
    void wait_for_key(size_t row) {
        key_row_ = row;
        waiting_ = true;
        wait_end_ = GetTickCount64() + 6000;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void give_key(uint16_t code) {
        if (anypsp::key_name(code).empty()) return; // goes on waiting
        waiting_ = false;
        settings_ = with_key(settings_, key_settings()[key_row_], code);
        save_settings();
    }

    void change(size_t index, int step) {
        if (games_.empty() || index >= choices().size()) return;
        const Choice& choice = choices()[index];
        if (choice.name == kForAll) return use_for_all();
        sure_ = false;
        if (choice.name == kKeysPage) {
            page_ = Page::Keys;
            return InvalidateRect(hwnd_, nullptr, FALSE), void();
        }
        if (choice.name == kCheatsPage) return open_cheats();
        if (choice.name == kGroup) return;
        const auto next = [&](size_t place, size_t count) {
            if (place >= count) return step > 0 ? size_t{0} : count - 1;
            return (place + count + static_cast<size_t>(step)) % count;
        };
        if (choice.name == kPreset) {
            settings_ = with_preset(settings_, presets()[next(preset_of(settings_), presets().size())]);
        } else {
            const std::string now = value_of(choice);
            const auto place = std::find_if(choice.values.begin(), choice.values.end(), [&](const auto& value) { return now == value.first; });
            settings_ = with_setting(settings_, choice.name, choice.values[next(static_cast<size_t>(place - choice.values.begin()), choice.values.size())].first);
        }
        save_settings();
    }

    // ---- Keys and buttons ----

    size_t columns() const {
        const float width = target_ ? target_->GetSize().width - (show_settings_ ? kPanel : 0.0f) : 1000.0f;
        return static_cast<size_t>(std::max(1.0f, (width - 2 * kLeft + kTileStep - kTile) / kTileStep));
    }

    void move(int x, int y) {
        if (on_commands_) return move_command(x, y);
        if (show_settings_ && page_ == Page::Keys) {
            const auto count = static_cast<int>(key_settings().size());
            key_row_ = static_cast<size_t>((static_cast<int>(key_row_) + y + count) % count);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        if (show_settings_ && page_ == Page::Cheats) {
            const auto count = static_cast<int>(cheats_.size());
            if (count != 0) cheat_row_ = static_cast<size_t>((static_cast<int>(cheat_row_) + y + count) % count);
            if (x != 0) change_cheat(cheat_row_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        if (show_settings_) {
            if (std::exchange(sure_, sure_ && y == 0)) message_.clear();
            const auto count = static_cast<int>(choices().size());
            do row_ = static_cast<size_t>((static_cast<int>(row_) + y + count) % count);
            while (y != 0 && choices()[row_].name == kGroup);
            if (x != 0) change(row_, x);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        if (shown_.empty()) return;
        const auto next = static_cast<ptrdiff_t>(place_of_selected()) + x + y * static_cast<ptrdiff_t>(columns());
        if (next >= 0 && next < static_cast<ptrdiff_t>(shown_.size())) select(shown_[static_cast<size_t>(next)]);
    }

    /// In the order of the window.
    size_t place_of_selected() const { return static_cast<size_t>(std::find(shown_.begin(), shown_.end(), selected_) - shown_.begin()); }

    /// The buttons around the games, as they are read: the upper ones first, and from left to right.
    std::vector<const Button*> commands() const {
        std::vector<const Button*> out;
        for (const Button& button : buttons_) {
            if (button.is_command) out.push_back(&button);
        }
        std::sort(out.begin(), out.end(), [](const Button* a, const Button* b) {
            return std::pair(a->place.top, a->place.left) < std::pair(b->place.top, b->place.left);
        });
        return out;
    }

    /// From the games to the buttons around them, or back.
    void toggle_commands() {
        if (show_settings_) return;
        on_commands_ = !on_commands_;
        command_ = commands().size() - 1; // the one that plays
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void move_command(int x, int y) {
        const auto all = commands();
        if (all.empty()) return;
        command_ = std::min(command_, all.size() - 1);
        if (x != 0) command_ = (command_ + all.size() + static_cast<size_t>(x)) % all.size();
        if (y > 0) command_ = all.size() - 1;
        if (y < 0) {
            while (command_ > 0 && all[command_]->place.top > all.front()->place.top) --command_;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void use_command() {
        const auto all = commands();
        on_commands_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (command_ >= all.size()) return;
        const auto action = all[command_]->action; // it may draw again
        action();
    }

    void toggle_settings() {
        on_commands_ = false;
        show_settings_ = !show_settings_ && !shown_.empty();
        page_ = Page::Settings;
        waiting_ = sure_ = false;
        reveal_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    /// Out of the list of keys, then out of the settings.
    void back() {
        if (std::exchange(on_commands_, false)) return InvalidateRect(hwnd_, nullptr, FALSE), void();
        if (!show_settings_ && !search_.empty()) return search_.clear(), sort_games();
        if (page_ == Page::Settings) return show_settings_ ? toggle_settings() : void();
        page_ = Page::Settings;
        waiting_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void key(WPARAM code) {
        if (waiting_) {
            if (code != VK_ESCAPE) return give_key(static_cast<uint16_t>(code));
            waiting_ = false;
            return InvalidateRect(hwnd_, nullptr, FALSE), void();
        }
        switch (code) {
        case VK_LEFT: return move(-1, 0);
        case VK_RIGHT: return move(1, 0);
        case VK_UP: return move(0, -1);
        case VK_DOWN: return move(0, 1);
        case VK_RETURN: return on_commands_ ? use_command() : show_settings_ && page_ == Page::Keys ? wait_for_key(key_row_) : show_settings_ ? move(1, 0) : play();
        case VK_DELETE:
            if (!show_settings_ || page_ != Page::Keys) return;
            settings_ = with_setting(settings_, key_settings()[key_row_], "None");
            return save_settings();
        case VK_TAB: return toggle_settings();
        case VK_ESCAPE: return back();
        case VK_F2: return toggle_favourite();
        case VK_F3: return toggle_order();
        case VK_F5: return search();
        case VK_F6: return toggle_commands();
        default: return;
        }
    }

    void read_gamepad() {
        anypsp::HostKeys held;
        float x = 0.0f, y = 0.0f;
        const bool active = GetForegroundWindow() == hwnd_;
        if (active) pad_.read(held, x, y);
        if (waiting_ && GetTickCount64() > wait_end_) { // with a gamepad alone there is no other way out
            waiting_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (waiting_) x = y = 0.0f; // only its buttons can be chosen
        if (x < -0.5f) held.set(anypsp::kPadLeft);
        if (x > 0.5f) held.set(anypsp::kPadRight);
        if (y > 0.5f) held.set(anypsp::kPadUp);
        if (y < -0.5f) held.set(anypsp::kPadDown);
        // A button that is still held when the user comes back from a game does not count.
        if (!active || !was_active_) pad_before_.set();
        was_active_ = active;
        auto pressed = held & ~pad_before_;
        pad_before_ = held;
        if (!active) return;
        // A direction that is held goes on by itself, as with a keyboard.
        const ULONGLONG now = GetTickCount64();
        if (pressed.any()) repeat_at_ = now + 400;
        else if (!waiting_ && now >= repeat_at_) {
            for (const auto direction : {anypsp::kPadLeft, anypsp::kPadRight, anypsp::kPadUp, anypsp::kPadDown}) pressed[direction] = held[direction];
            repeat_at_ = now + 100;
        }
        if (waiting_) {
            for (uint16_t code = anypsp::kPadA; code < anypsp::kHostKeyCount; ++code) {
                if (pressed.test(code)) return give_key(code);
            }
            return;
        }
        const std::pair<anypsp::HostKey, WPARAM> keys[] = {
            {anypsp::kPadLeft, VK_LEFT}, {anypsp::kPadRight, VK_RIGHT}, {anypsp::kPadUp, VK_UP}, {anypsp::kPadDown, VK_DOWN},
            {anypsp::kPadA, VK_RETURN}, {anypsp::kPadB, VK_ESCAPE}, {anypsp::kPadY, VK_TAB}, {anypsp::kPadX, VK_F6}, {anypsp::kPadStart, VK_RETURN}};
        for (const auto& [button, code] : keys) {
            if (pressed.test(button)) return key(code);
        }
    }

    void click(float x, float y) {
        for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) { // the last one drawn is on top
            if (x < it->place.left || x >= it->place.right || y < it->place.top || y >= it->place.bottom) continue;
            const auto action = it->action; // it may draw again
            return action();
        }
    }

    // ---- The picture ----

    ComPtr<ID2D1Bitmap> decode(const std::vector<uint8_t>& png) {
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        ComPtr<ID2D1Bitmap> out;
        if (png.empty() || FAILED(pictures_->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(png.data()), static_cast<DWORD>(png.size()))) ||
            FAILED(pictures_->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)) || FAILED(pictures_->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            return nullptr;
        }
        target_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &out);
        return out;
    }

    void fill(const D2D1_RECT_F& place, uint32_t color, float opacity = 1.0f, float round = 0.0f) {
        brush_->SetColor(D2D1::ColorF(color, opacity));
        target_->FillRoundedRectangle(D2D1::RoundedRect(place, round, round), brush_.Get());
    }

    void text(const std::wstring& what, const D2D1_RECT_F& place, IDWriteTextFormat* format, uint32_t color,
              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
        format->SetTextAlignment(align);
        brush_->SetColor(D2D1::ColorF(color));
        target_->DrawTextW(what.c_str(), static_cast<UINT32>(what.size()), format, place, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void button(const std::wstring& label, const D2D1_RECT_F& place, uint32_t color, std::function<void()> action) {
        fill(place, color, 1.0f, 6.0f);
        text(label, place, font_.Get(), 0xFFFFFF, DWRITE_TEXT_ALIGNMENT_CENTER);
        buttons_.push_back({place, std::move(action), true});
    }

    void draw_games(const D2D1_RECT_F& area) {
        const size_t across = columns();
        const float height = area.bottom - area.top;
        const float rows = static_cast<float>((shown_.size() + across - 1) / across);
        if (reveal_) {
            const float top = static_cast<float>(place_of_selected() / across) * kRowStep;
            scroll_ = std::clamp(scroll_, top + kRowStep - height, std::max(0.0f, top));
            reveal_ = false;
        }
        scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, rows * kRowStep - height));
        covers_.resize(games_.size());
        target_->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
        for (size_t at = 0; at < shown_.size(); ++at) {
            const size_t i = shown_[at];
            const float x = kLeft + static_cast<float>(at % across) * kTileStep;
            const float y = area.top + 8.0f + static_cast<float>(at / across) * kRowStep - scroll_;
            if (y > area.bottom || y + kRowStep < area.top) continue;
            const auto place = D2D1::RectF(x, y, x + kTile, y + kTileHeight);
            if (i == selected_) fill(D2D1::RectF(x - 4, y - 4, x + kTile + 4, y + kTileHeight + 4), 0x3D8BFD, 1.0f, 8.0f);
            fill(place, 0x1B2230, 1.0f, 4.0f);
            if (!covers_[i]) covers_[i] = decode(games_[i].icon);
            if (covers_[i]) target_->DrawBitmap(covers_[i].Get(), place, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            if (is_favourite(i)) {
                fill(D2D1::RectF(x + kTile - 30, y + 4, x + kTile - 4, y + 30), 0x0E131C, 0.8f, 13.0f);
                text(L"\u2605", D2D1::RectF(x + kTile - 30, y + 4, x + kTile - 4, y + 30), font_.Get(), 0xFFD479, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            if (is_being_built(games_[i]) || waits_for_build(games_[i])) {
                fill(D2D1::RectF(x, y + kTileHeight - 24, x + kTile, y + kTileHeight), 0x0E131C, 0.85f);
                text(is_being_built(games_[i]) ? L"Being built" : L"Waits to be built", D2D1::RectF(x, y + kTileHeight - 24, x + kTile, y + kTileHeight),
                     small_font_.Get(), 0xFFFFFF, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            text(wide(games_[i].title), D2D1::RectF(x, y + kTileHeight + 6, x + kTile, y + kTileHeight + 30), font_.Get(),
                 i == selected_ ? 0xFFFFFF : 0xB8C0CC);
            const auto visible = D2D1::RectF(x, std::max(y, area.top), x + kTile, std::min(y + kTileHeight + 30, area.bottom));
            buttons_.push_back({visible, [this, i] { select(i); }});
        }
        target_->PopAxisAlignedClip();
    }

    /// Moves a list of which `room` rows fit just so far that the chosen row is in it. Returns the row after the last one.
    static size_t scroll_list(size_t& first, size_t chosen, size_t count, float room) {
        const size_t rows = std::min(count, static_cast<size_t>(std::max(room, 1.0f)));
        first = std::min({first, chosen <= 1 ? 0 : chosen, count - rows}); // a heading comes before the row 1
        if (chosen >= first + rows) first = chosen + 1 - rows;
        return first + rows;
    }

    void draw_keys(const D2D1_RECT_F& area) {
        fill(area, 0x0E131C, 0.92f);
        float y = area.top + 8;
        text(L"Keys and buttons", D2D1::RectF(area.left + 24, y, area.right, y + kRow), heading_font_.Get(), 0xFFFFFF);
        y += kRow;
        const size_t end = scroll_list(first_key_, key_row_, key_settings().size(), (area.bottom - y - 70) / kKeyRow);
        for (size_t i = first_key_; i < end; ++i, y += kKeyRow) {
            const auto place = D2D1::RectF(area.left + 12, y, area.right - 12, y + kKeyRow - 1);
            if (i == key_row_) fill(place, 0x27364D, 1.0f, 6.0f);
            const bool waits = waiting_ && i == key_row_;
            text(key_labels()[i], D2D1::RectF(area.left + 24, y, area.left + 150, y + kKeyRow - 1), font_.Get(), 0xD5DBE4);
            text(waits ? L"Press a key or a button \u2026" : wide(setting_or_usual(settings_, key_settings()[i])),
                 D2D1::RectF(area.left + 150, y, area.right - 24, y + kKeyRow - 1), font_.Get(), waits ? 0xFFD479 : 0x7DB3FF,
                 DWRITE_TEXT_ALIGNMENT_TRAILING);
            buttons_.push_back({place, [this, i] { wait_for_key(i); }});
        }
        text(L"Enter: another key. Delete: none.", D2D1::RectF(area.left + 24, y + 4, area.right - 12, y + 26), small_font_.Get(), 0x8A94A3);
        button(L"Back", D2D1::RectF(area.left + 24, y + 32, area.right - 24, y + 62), 0x27364D, [this] { back(); });
    }

    void draw_cheats(const D2D1_RECT_F& area) {
        fill(area, 0x0E131C, 0.92f);
        float y = area.top + 8;
        text(L"Cheats", D2D1::RectF(area.left + 24, y, area.right, y + kRow), heading_font_.Get(), 0xFFFFFF);
        y += kRow;
        const size_t end = scroll_list(first_cheat_, cheat_row_, cheats_.size(), (area.bottom - y - 140) / kKeyRow);
        for (size_t i = first_cheat_; i < end; ++i, y += kKeyRow) {
            const anypsp::Cheats::Cheat& cheat = cheats_[i];
            const auto place = D2D1::RectF(area.left + 12, y, area.right - 12, y + kKeyRow - 1);
            if (i == cheat_row_) fill(place, 0x27364D, 1.0f, 6.0f);
            const bool usable = cheat.problem.empty();
            text(wide(cheat.name), D2D1::RectF(area.left + 24, y, area.right - 110, y + kKeyRow - 1), font_.Get(), usable ? 0xD5DBE4 : 0x6B7482);
            text(!usable ? L"Unusable" : cheat.on ? L"On" : L"Off", D2D1::RectF(area.right - 110, y, area.right - 24, y + kKeyRow - 1), font_.Get(),
                 usable && cheat.on ? 0x7DB3FF : 0x6B7482, DWRITE_TEXT_ALIGNMENT_TRAILING);
            buttons_.push_back({place, [this, i] { cheat_row_ = i; change_cheat(i); }});
        }
        const std::wstring help = cheats_.empty() ? L"Put cheats in the format of CWCheat into a file cheats.ini in the game's folder, or a collection "
                                                    L"for many games as cheat.db beside the built games. AnyPSP brings none."
                                  : !cheats_[cheat_row_].problem.empty() ? wide(cheats_[cheat_row_].problem)
                                  : L"Cheats can damage saves. They only work with exactly this version of a game.";
        text(help, D2D1::RectF(area.left + 24, y + 6, area.right - 24, y + 92), state_font_.Get(), 0x8A94A3);
        button(L"Back", D2D1::RectF(area.left + 24, y + 98, area.right - 24, y + 128), 0x27364D, [this] { back(); });
    }

    void draw_settings(const D2D1_RECT_F& area) {
        if (page_ == Page::Keys) return draw_keys(area);
        if (page_ == Page::Cheats) return draw_cheats(area);
        fill(area, 0x0E131C, 0.92f);
        float y = area.top + 4;
        const size_t end = scroll_list(first_row_, row_, choices().size(), (area.bottom - y - 84) / kRow); // two groups need 8 more
        for (size_t i = first_row_; i < end; ++i, y += kRow) {
            const Choice& choice = choices()[i];
            if (choice.name == kGroup) {
                y += 8;
                text(choice.label, D2D1::RectF(area.left + 24, y, area.right, y + kRow), heading_font_.Get(), 0xFFFFFF);
                continue;
            }
            if (i == row_) fill(D2D1::RectF(area.left + 12, y, area.right - 12, y + kRow - 2), 0x27364D, 1.0f, 6.0f);
            const std::string now = value_of(choice);
            std::wstring shown = wide(now);
            if (choice.name == kPreset) {
                const size_t preset = preset_of(settings_);
                shown = preset < presets().size() ? wide(presets()[preset].name) : L"Your own";
            }
            for (const auto& [value, label] : choice.values) {
                if (now == value) shown = label;
            }
            const bool leads = choice.name == kKeysPage || choice.name == kCheatsPage || choice.name == kForAll;
            text(choice.label, D2D1::RectF(area.left + 24, y, area.right - (leads ? 40 : 150), y + kRow - 2), font_.Get(), 0xD5DBE4);
            text(leads ? L"\u203A" : L"\u2039  " + shown + L"  \u203A", D2D1::RectF(area.right - 150, y, area.right - 24, y + kRow - 2), font_.Get(), 0x7DB3FF,
                 DWRITE_TEXT_ALIGNMENT_TRAILING);
            buttons_.push_back({D2D1::RectF(area.left + 12, y, area.right - 12, y + kRow - 2), [this, i] {
                row_ = i;
                change(i, 1);
            }});
        }
        text(L"Only for this game, unless you choose the last line.", D2D1::RectF(area.left + 24, y + 4, area.right - 12, y + 26),
             small_font_.Get(), 0x8A94A3);
        const fs::path root = games_[selected_].root;
        button(L"Open the game's folder", D2D1::RectF(area.left + 24, y + 30, area.right - 24, y + 60), 0x27364D, [this, root] {
            std::error_code ignored;
            fs::create_directories(root, ignored);
            ShellExecuteW(hwnd_, L"open", root.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        });
    }

    /// The line above the games: the search, and what changes their order.
    void draw_search(const D2D1_RECT_F& area) {
        const float field = area.right - 474.0f;
        fill(D2D1::RectF(area.left, area.top, field, area.bottom), 0x0E131C, 0.8f, 6.0f);
        const auto inside = D2D1::RectF(area.left + 12, area.top, field - 12, area.bottom);
        if (search_.empty()) text(L"Type to find a game", inside, font_.Get(), 0x8A94A3);
        else text(wide(search_) + L"|", inside, font_.Get(), 0xFFFFFF);
        button(by_time_ ? L"Order: last played" : L"Order: name", D2D1::RectF(area.right - 460, area.top, area.right - 304, area.bottom), 0x27364D,
               [this] { toggle_order(); });
        const bool favourite = !shown_.empty() && is_favourite(selected_);
        button(favourite ? L"\u2605 No favourite" : L"\u2606 Favourite", D2D1::RectF(area.right - 290, area.top, area.right - 154, area.bottom), 0x27364D,
               [this] { toggle_favourite(); });
        button(queue_.empty() ? L"Build all" : L"Stop after this", D2D1::RectF(area.right - 140, area.top, area.right, area.bottom), 0x27364D,
               [this] { build_all(); });
    }

    void draw_bar(const D2D1_RECT_F& area) {
        fill(area, 0x0E131C, 0.92f);
        const Game& game = games_[selected_];
        const std::wstring needed = game.menu ? std::wstring(L"This firmware is encrypted, and AnyPSP has no keys. \u201CAdd PSP firmware\u201D says which files the menu needs.")
                                              : L"The program on this disc is encrypted, and AnyPSP has no keys. It needs a decrypted copy, made from your own game, "
                                                L"beside the disc image: " + game.file.stem().wstring() + L".elf";
        std::wstring state = game_        ? L"Running"
                             : game.encrypted && !built() ? needed
                             : outdated() ? L"Ready to play. It was built with an older AnyPSP: \u201CBuild again\u201D gives it what is new."
                             : built()    ? L"Ready to play"
                             : exists_    ? L"It was built with an AnyPSP that did not have one memory stick for all games. Build it once more."
                                          : L"Not built yet. The first start builds the game, which takes some minutes.";
        const Game* const disc = disc_game();
        if (game.menu && built()) state = (disc ? L"Disc in the PSP: " + wide(disc->title) : std::wstring(L"No disc in the PSP")) + L". " + state;
        if (!message_.empty()) state = message_;
        if (job_.running()) {
            const ULONGLONG seconds = (GetTickCount64() - build_start_) / 1000;
            wchar_t time[32];
            swprintf_s(time, L" (%llu:%02llu)", seconds / 60, seconds % 60);
            const std::wstring left = queue_.empty() ? L"" : L". " + std::to_wstring(queue_.size()) + (queue_.size() == 1 ? L" more game waits." : L" more games wait.");
            if (is_being_built(game)) state = wide(job_.step()) + time + left;
            else if (!built() || message_.empty()) state += L"\nAnother game is being built: " + wide(job_.step()) + time + left;
        }
        const float right = area.right - kLeft;
        const bool again = built() && !game.built_elsewhere && !game.encrypted;
        const bool can_insert = game.menu || (game.has_disc() && !game.encrypted);
        const float next = right - (again ? 474.0f : 324.0f), buttons = can_insert ? next - 136 : next + 4;
        text(wide(game.title), D2D1::RectF(kLeft, area.top + 16, buttons - 16, area.top + 56), title_font_.Get(), 0xFFFFFF);
        text(state, D2D1::RectF(kLeft, area.top + 58, buttons - 16, area.bottom - 4), state_font_.Get(), 0xB8C0CC);
        const float top = area.top + 30, bottom = area.top + 78;
        const bool busy = game_ || is_being_built(game) || (game.encrypted && !built());
        button(built() ? L"Play" : waits_for_build(game) ? L"Do not build" : L"Build", D2D1::RectF(right - 160, top, right, bottom), busy ? 0x3A4558 : 0x2F7DF6, [this] { play(); });
        button(L"Settings", D2D1::RectF(right - 310, top, right - 174, bottom), 0x27364D, [this] { toggle_settings(); });
        if (again) button(L"Build again", D2D1::RectF(right - 460, top, right - 324, bottom), 0x27364D, [this] { build(selected_); });
        if (game.menu) button(L"Change disc", D2D1::RectF(next - 136, top, next, bottom), 0x27364D, [this] { change_disc(); });
        else if (can_insert) {
            const bool inside = disc == &game;
            button(inside ? L"Take disc out" : L"Insert disc", D2D1::RectF(next - 136, top, next, bottom), 0x27364D,
                   [this, inside, file = game.file] { insert_disc(inside ? fs::path() : file); });
        }
    }

    void draw() {
        if (!target_) {
            RECT client{};
            GetClientRect(hwnd_, &client);
            const auto size = D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom));
            const auto dpi = static_cast<float>(GetDpiForWindow(hwnd_));
            if (FAILED(factory_->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), dpi, dpi),
                                                        D2D1::HwndRenderTargetProperties(hwnd_, size), &target_)) ||
                FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(0), brush_.ReleaseAndGetAddressOf()))) {
                target_.Reset();
                return;
            }
        }
        buttons_.clear();
        const auto size = target_->GetSize();
        target_->BeginDraw();
        target_->Clear(D2D1::ColorF(0x121824));
        if (!games_.empty()) {
            if (!background_) background_ = decode(games_[selected_].background);
            if (background_) {
                // As large as the window without other proportions; what is too much is cut off.
                const auto own = background_->GetSize();
                const float scale = std::max(size.width / own.width, size.height / own.height);
                const float w = own.width * scale, h = own.height * scale, x = (size.width - w) / 2, y = (size.height - h) / 2;
                target_->DrawBitmap(background_.Get(), D2D1::RectF(x, y, x + w, y + h), 0.35f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }
        text(L"AnyPSP", D2D1::RectF(kLeft, 16, 300, 64), title_font_.Get(), 0xFFFFFF);
        button(L"Add a folder", D2D1::RectF(size.width - kLeft - 140, 20, size.width - kLeft, 56), 0x27364D, [this] { add_folder(); });
        button(L"Look again", D2D1::RectF(size.width - kLeft - 290, 20, size.width - kLeft - 154, 56), 0x27364D, [this] { search(); });
        button(L"Add PSP firmware", D2D1::RectF(size.width - kLeft - 464, 20, size.width - kLeft - 304, 56), 0x27364D, [this] { add_firmware(); });
        if (games_.empty()) {
            text(folders_.empty() ? L"Add the folder where the images (.iso or .cso) of your own games or the folders of homebrew are." : L"There are no games in your folders.",
                 D2D1::RectF(0, 0, size.width, size.height), font_.Get(), 0xB8C0CC, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            draw_search(D2D1::RectF(kLeft, 72, size.width - kLeft, 108));
            const float side = show_settings_ ? kPanel : 0.0f, end = shown_.empty() ? size.height : size.height - kBar;
            if (shown_.empty()) text(L"No game is called that.", D2D1::RectF(0, kTop, size.width, end), font_.Get(), 0xB8C0CC, DWRITE_TEXT_ALIGNMENT_CENTER);
            draw_games(D2D1::RectF(0, kTop, size.width - side, end));
            if (show_settings_) draw_settings(D2D1::RectF(size.width - side, kTop - 12, size.width, end));
            if (!shown_.empty()) draw_bar(D2D1::RectF(0, end, size.width, size.height));
        }
        if (on_commands_) {
            const auto all = commands();
            const D2D1_RECT_F at = all[std::min(command_, all.size() - 1)]->place;
            brush_->SetColor(D2D1::ColorF(0xFFFFFF));
            target_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(at.left - 3, at.top - 3, at.right + 3, at.bottom + 3), 8, 8), brush_.Get(), 2.5f);
        }
        if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
            target_.Reset();
            background_.Reset();
            covers_.clear();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    LRESULT message(UINT type, WPARAM w, LPARAM l) {
        switch (type) {
        case WM_PAINT:
            draw();
            ValidateRect(hwnd_, nullptr);
            return 0;
        case WM_SIZE:
            if (target_) target_->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l)));
            reveal_ = true;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_DPICHANGED: {
            const auto& place = *reinterpret_cast<const RECT*>(l);
            if (target_) target_->SetDpi(static_cast<float>(LOWORD(w)), static_cast<float>(LOWORD(w)));
            SetWindowPos(hwnd_, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            const float scale = static_cast<float>(GetDpiForSystem()) / 96.0f;
            reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {static_cast<LONG>(820 * scale), static_cast<LONG>(480 * scale)};
            return 0;
        }
        case WM_KEYDOWN: key(w); return 0;
        case WM_CHAR: type_letter(static_cast<wchar_t>(w)); return 0;
        case WM_LBUTTONDOWN: {
            const float scale = static_cast<float>(GetDpiForWindow(hwnd_)) / 96.0f;
            click(static_cast<float>(GET_X_LPARAM(l)) / scale, static_cast<float>(GET_Y_LPARAM(l)) / scale);
            return 0;
        }
        case WM_MOUSEWHEEL:
            if (show_settings_ && !waiting_) return move(0, GET_WHEEL_DELTA_WPARAM(w) > 0 ? -1 : 1), 0;
            scroll_ -= static_cast<float>(GET_WHEEL_DELTA_WPARAM(w)) * 0.7f;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_TIMER:
            if (w == kPadTimer) read_gamepad();
            else look_at_game();
            return 0;
        case kBuildFinished:
            build_finished();
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: return DefWindowProcW(hwnd_, type, w, l);
        }
    }

    static LRESULT CALLBACK handle(HWND hwnd, UINT type, WPARAM w, LPARAM l) {
        if (type == WM_NCCREATE) {
            auto* self = static_cast<Launcher*>(reinterpret_cast<const CREATESTRUCTW*>(l)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Launcher*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self ? self->message(type, w, l) : DefWindowProcW(hwnd, type, w, l);
    }

    ComPtr<ID2D1Factory> factory_;
    ComPtr<IDWriteFactory> writer_;
    ComPtr<IWICImagingFactory> pictures_;
    ComPtr<ID2D1HwndRenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteTextFormat> title_font_, font_, small_font_, state_font_, heading_font_;
    ComPtr<ID2D1Bitmap> background_;
    std::vector<ComPtr<ID2D1Bitmap>> covers_;
    HWND hwnd_ = nullptr;

    fs::path data_ = data_folder();
    std::vector<fs::path> folders_;
    std::vector<Game> games_;
    std::string settings_; ///< the text of the selected game's file
    size_t selected_ = 0, row_ = 1;
    std::vector<size_t> shown_; ///< the places in games_ of those in the window, in their order
    GameNotes notes_;
    std::string search_;        ///< what the user looks for, in UTF-8
    bool by_time_ = false;      ///< the last played game comes first
    std::deque<fs::path> queue_; ///< the games to build after the one that is built now
    size_t key_row_ = 4;
    size_t first_row_ = 0, first_key_ = 0; ///< the first ones that are shown
    bool show_settings_ = false, reveal_ = true;
    enum class Page { Settings, Keys, Cheats };
    Page page_ = Page::Settings; ///< what the side shows
    std::string cheats_text_;    ///< the file with the cheats of the selected game
    std::vector<anypsp::Cheats::Cheat> cheats_;
    size_t cheat_row_ = 0, first_cheat_ = 0;
    bool waiting_ = false;   ///< for a key
    bool sure_ = false;      ///< that all games shall change
    ULONGLONG wait_end_ = 0;
    float scroll_ = 0.0f;
    std::wstring message_;
    std::vector<fs::path> reports_; // of the running game, and of the one on the disc
    fs::path disc_; ///< in the PSP, for its menu
    bool exists_ = false, ready_ = false; ///< the program of the selected game
    std::vector<Button> buttons_;
    HANDLE game_ = nullptr;
    BuildJob job_;
    ULONGLONG build_start_ = 0;
    anypsp::HostGamepad pad_;
    anypsp::HostKeys pad_before_;
    bool was_active_ = false;
    ULONGLONG repeat_at_ = 0;
    bool on_commands_ = false; ///< the arrow keys choose a button, not a game
    size_t command_ = 0;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    {
        Launcher launcher;
        if (!launcher.create(instance)) {
            MessageBoxW(nullptr, L"The window cannot be opened.", L"AnyPSP", MB_ICONERROR);
            return 1;
        }
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    CoUninitialize();
    return 0;
}
