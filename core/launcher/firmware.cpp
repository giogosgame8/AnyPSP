#include "launcher/firmware.hpp"

#include "loader/start_list.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string_view>

namespace fs = std::filesystem;

namespace anypsp::launcher {
namespace {

constexpr const char* kSystemNames[] = {"flash0", "F0"};
constexpr const char* kSettingsNames[] = {"flash1", "F1"};
constexpr const char* kTriedVersion = "6.61";
constexpr const char* kStartList = "/kd/pspbtcnf.bin";
constexpr const char* kMenu = "/vsh/module/vshmain.prx";

/// The first of these folders that is there.
template <size_t N>
fs::path inner_folder(const fs::path& folder, const char* const (&names)[N]) {
    for (const char* name : names) {
        std::error_code ignored;
        if (fs::is_directory(folder / name, ignored)) return folder / name;
    }
    return {};
}

fs::path find_folder(const fs::path& chosen) {
    const auto fits = [](const fs::path& folder) { return !inner_folder(folder, kSystemNames).empty(); };
    if (fits(chosen)) return chosen;
    std::error_code ignored;
    std::vector<fs::path> inner;
    for (fs::directory_iterator it(chosen, fs::directory_options::skip_permission_denied, ignored), end; !ignored && it != end; it.increment(ignored)) {
        std::error_code unknown;
        if (it->is_directory(unknown) && fits(it->path())) inner.push_back(it->path());
    }
    if (!inner.empty()) return *std::min_element(inner.begin(), inner.end());
    // The user went one folder too far.
    const fs::path name = chosen.has_filename() ? chosen.filename() : chosen.parent_path().filename();
    const fs::path outer = chosen.has_filename() ? chosen.parent_path() : chosen.parent_path().parent_path();
    const auto is_name = [&](const char* known) { return name == known; };
    const bool inside = std::any_of(std::begin(kSystemNames), std::end(kSystemNames), is_name) ||
                        std::any_of(std::begin(kSettingsNames), std::end(kSettingsNames), is_name);
    return inside && fits(outer) ? outer : fs::path();
}

std::optional<std::string> read_start(const fs::path& file, size_t most) {
    std::error_code ignored;
    std::ifstream in(file, std::ios::binary);
    if (!fs::is_regular_file(file, ignored) || !in) return std::nullopt;
    std::string out(most, '\0');
    in.read(out.data(), static_cast<std::streamsize>(most));
    out.resize(static_cast<size_t>(in.gcount()));
    return out;
}

bool is_encrypted(std::string_view start) { return start.starts_with("~PSP") || start.starts_with("~SCE"); }

std::string count_and_examples(const std::vector<std::string>& files, const char* one, const char* many) {
    constexpr size_t kExamples = 5;
    std::string out = std::to_string(files.size()) + " " + (files.size() == 1 ? one : many) + ":\n";
    for (size_t i = 0; i < std::min(files.size(), kExamples); ++i) out += "    flash0" + files[i] + "\n";
    if (files.size() > kExamples) out += "    and " + std::to_string(files.size() - kExamples) + " more\n";
    return out + "\n";
}

} // namespace

Firmware check_firmware(const fs::path& chosen) {
    Firmware out;
    out.folder = find_folder(chosen);
    if (out.folder.empty()) return out;
    const fs::path system = inner_folder(out.folder, kSystemNames);
    out.has_settings = !inner_folder(out.folder, kSettingsNames).empty();
    const auto place = [&](const std::string& name) { return system / name.substr(1); };

    constexpr size_t kLargestList = 1u << 20;
    std::set<std::string> modules{kMenu};
    if (const auto list = read_start(place(kStartList), kLargestList); !list) {
        out.missing.emplace_back(kStartList);
    } else if (is_encrypted(*list)) {
        out.encrypted.emplace_back(kStartList);
    } else {
        const auto names = loader::menu_modules({reinterpret_cast<const uint8_t*>(list->data()), list->size()});
        if (names.empty()) out.unreadable.emplace_back(kStartList);
        modules.insert(names.begin(), names.end());
    }
    // The menu loads the others when they are needed. Those that are there have to be readable, too.
    std::error_code ignored;
    for (fs::directory_iterator it(system / "vsh" / "module", ignored), end; !ignored && it != end; it.increment(ignored)) {
        const auto name = it->path().filename().generic_u8string();
        if (it->path().extension() == ".prx") modules.insert("/vsh/module/" + std::string(name.begin(), name.end()));
    }
    for (const std::string& name : modules) {
        const auto start = read_start(place(name), 4);
        if (!start) out.missing.push_back(name);
        else if (is_encrypted(*start)) out.encrypted.push_back(name);
        else if (*start != "\x7F""ELF") out.unreadable.push_back(name);
    }
    for (const char* folder : {"/font", "/vsh/resource"}) {
        std::error_code unknown;
        if (!fs::is_directory(place(folder), unknown) || fs::is_empty(place(folder), unknown)) out.missing.push_back(std::string(folder) + "/");
    }

    constexpr std::string_view kRelease = "release:";
    const std::string about = read_start(system / "vsh" / "etc" / "version.txt", 256).value_or("");
    if (about.starts_with(kRelease)) {
        const std::string version = about.substr(kRelease.size(), about.find(':', kRelease.size()) - kRelease.size());
        const bool sensible = version.size() <= 8 && version.find_first_not_of("0123456789.") == version.npos;
        if (sensible) out.version = version;
    }
    return out;
}

std::string describe(const Firmware& firmware) {
    if (firmware.folder.empty()) {
        return "There is no PSP firmware in this folder.\n\nChoose the folder that has the two folders \"flash0\" and \"flash1\" of your PSP in it. "
               "Some tools call them \"F0\" and \"F1\".";
    }
    std::string out;
    if (firmware.usable()) {
        out = "Everything the PSP menu needs is there. You can find \"PSP menu\" in the list now.";
        if (!firmware.has_settings) out += "\n\nThere is no \"flash1\" folder. That is fine: the menu starts with new settings.";
    } else {
        out = "This firmware cannot be used yet.\n\n";
        if (!firmware.encrypted.empty()) {
            out += count_and_examples(firmware.encrypted, "file is still encrypted", "files are still encrypted") +
                   "AnyPSP has no keys and cannot decrypt them. You need a decrypted copy of the firmware from your own PSP.\n\n";
        }
        if (!firmware.missing.empty()) {
            out += count_and_examples(firmware.missing, "thing is missing", "things are missing") + "Copy the whole \"flash0\" of your PSP, not only a part of it.\n\n";
        }
        if (!firmware.unreadable.empty()) {
            out += count_and_examples(firmware.unreadable, "file cannot be read", "files cannot be read") + "They are damaged, or still packed. Make the copy again.\n\n";
        }
        out.resize(out.size() - 2);
    }
    if (!firmware.version.empty() && firmware.version != kTriedVersion) {
        out += "\n\nThis is version " + firmware.version + ". Only " + kTriedVersion + " has been tried, so it may not work.";
    }
    return out;
}

} // namespace anypsp::launcher
