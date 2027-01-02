#include "libs/prx/sceUtility/savedata.hpp"
#include "gpu/texture_files.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"
#include "loader/param_sfo.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>

namespace anypsp::prx {
namespace {

using loader::ParamSfo;

namespace fs = std::filesystem;

enum Mode : uint32_t {
    AutoLoad, AutoSave, Load, Save, ListLoad, ListSave, ListDelete, ListAllDelete, Sizes, AutoDelete, Delete,
    List, Files, MakeDataSecure, MakeData, ReadDataSecure, ReadData, WriteDataSecure, WriteData, EraseSecure,
    Erase, DeleteData, GetSize,
};

// Offsets in SceUtilitySavedataParam. Programs built with an older SDK pass a shorter one.
constexpr uint32_t kMode = 48, kBind = 52, kGameName = 60, kSaveName = 76, kSaveNameList = 96, kFileName = 100;
constexpr uint32_t kBuffer = 116, kBufferSize = 120, kDataSize = 124;
constexpr uint32_t kTitle = 128, kSaveTitle = 256, kDetail = 384, kParentalLevel = 1408;
constexpr uint32_t kPictures = 1412, kNewData = 1476, kFocus = 1480, kMsFree = 1488, kMsData = 1492, kUtilityData = 1496;
constexpr uint32_t kKey = 1500, kSecureVersion = 1516, kIdList = 1524, kFileList = 1528, kSizeInfo = 1532;
constexpr uint32_t kSizeWithFree = 1500, kFullSize = 1536;
constexpr uint32_t kSaveNameSize = 20;

constexpr uint32_t kBound = 1021; // what a PSP writes there; what it means is not known
constexpr uint32_t kCancelled = 1;
constexpr uint32_t kAutomaticUpdates = 120;
constexpr uint32_t kWorkingVblanks = 60; // a guess: a PSP says "Saving..." for as long as its memory stick needs
constexpr uint32_t kClusterSize = 0x8000;
constexpr uint32_t kMaxFreeClusters = 0x7ffff; // the most that the PSP reports
constexpr uint32_t kMaxFreeKb = 0xfffffb;

constexpr const char* kSfoName = "PARAM.SFO";
constexpr std::array<const char*, 4> kPictureNames{"ICON0.PNG", "ICON1.PMF", "PIC1.PNG", "SND0.AT3"};

// PARAM.SFO lists the protected files: 13 bytes name, 16 bytes checksum, 3 unused.
constexpr size_t kListEntry = 32, kListEntries = 99, kListName = 13, kDigestSize = 16;

/// Last digit of an error; the digit before it depends on the kind of mode.
enum class Problem : uint32_t { NoMemoryStick = 1, Access = 5, Broken = 6, NoData = 7, Parameter = 8, NoFile = 9 };

uint32_t error_code(uint32_t mode, Problem problem) {
    uint32_t kind = 0x20;
    if (mode == AutoLoad || mode == Load || mode == ListLoad) kind = 0x00;
    if (mode == AutoSave || mode == Save || mode == ListSave) kind = 0x80;
    if (mode == ListDelete || mode == ListAllDelete || mode == AutoDelete || mode == Delete) kind = 0x40;
    if (mode == Sizes) kind = 0xc0;
    return 0x80110300u | kind | static_cast<uint32_t>(problem);
}

std::string fixed_string(GuestMemory& mem, uint32_t addr, uint32_t size) {
    const auto* text = reinterpret_cast<const char*>(mem.host_ptr(addr, size));
    return {text, std::find(text, text + size, '\0')};
}

void write_fixed(GuestMemory& mem, uint32_t addr, const std::string& text, uint32_t size) {
    std::vector<uint8_t> bytes(size);
    std::copy_n(text.begin(), std::min<size_t>(text.size(), size - 1), bytes.begin());
    mem.write_block(addr, bytes.data(), size);
}

/// True for names that stand for one entry of the save folder and nothing else.
bool safe_name(const std::string& name) {
    if (name.empty() || name.back() == '.' || name.back() == ' ') return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return c >= ' ' && c < 0x7f && std::string_view("/\\:*?\"<>|").find(c) == std::string_view::npos;
    });
}

fs::path save_root() {
    const fs::path system = vfs_system_folder();
    if (system.empty()) throw Problem::NoMemoryStick;
    return system / "ms0" / "PSP" / "SAVEDATA";
}

std::vector<uint8_t> read_host_file(const fs::path& path, Problem missing) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw missing;
    std::vector<uint8_t> data(std::istreambuf_iterator<char>(file), {});
    if (file.bad()) throw Problem::Access;
    return data;
}

void write_host_file(const fs::path& path, std::span<const uint8_t> data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    file.close();
    if (!file) throw Problem::Access;
}

bool is_folder(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec);
}

bool is_file(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

/// The program's request, with the fields of older SDKs filled in.
struct Request {
    GuestMemory& mem;
    uint32_t param;
    uint32_t mode;
    std::string game;
    std::string save;
    std::string file;
    uint32_t buffer;
    uint32_t data_size;
    uint32_t version = 1; // how protected files are stored
    std::array<uint8_t, 16> key{};
    bool full;
    bool has_free;

    Request(GuestMemory& memory, uint32_t addr) : mem(memory), param(addr) {
        const uint32_t size = mem.read_u32(addr);
        full = size >= kFullSize;
        has_free = size >= kSizeWithFree;
        mode = mem.read_u32(addr + kMode);
        game = fixed_string(mem, addr + kGameName, 13);
        save = fixed_string(mem, addr + kSaveName, kSaveNameSize);
        file = fixed_string(mem, addr + kFileName, 13);
        buffer = mem.read_u32(addr + kBuffer);
        data_size = mem.read_u32(addr + kDataSize);
        if (full) {
            mem.read_block(addr + kKey, key.data(), key.size());
            version = mem.read_u32(addr + kSecureVersion);
        }
    }

    uint32_t pointer(uint32_t offset) const {
        const bool present = offset < kKey ? has_free : full;
        return present ? mem.read_u32(param + offset) : 0u;
    }
    fs::path folder() const {
        const std::string name = game + save;
        return safe_name(name) ? save_root() / name : fs::path();
    }
    fs::path existing_folder() const {
        const fs::path path = folder();
        if (path.empty() || !is_folder(path)) throw Problem::NoData;
        return path;
    }
    fs::path data_file(const fs::path& in_folder) const {
        if (!safe_name(file) || file == kSfoName) throw Problem::Parameter;
        return in_folder / file;
    }

    /// First byte of SAVEDATA_PARAMS. What the version means changed with SDK 3.00.
    uint8_t protection() const {
        const bool recent = compiled_sdk_version() >= 0x03000000u;
        if (version > 3) throw Problem::Parameter;
        const bool no_key = std::all_of(key.begin(), key.end(), [](uint8_t b) { return b == 0; });
        if (version != 1 && no_key) throw Problem::Parameter;
        if (version == 1 || (version == 3 && !recent)) return 0x01;
        return version == 2 || !recent ? 0x21 : 0x41;
    }
};

std::array<uint8_t, kDigestSize> checksum(const Request& request, uint8_t protection, std::span<const uint8_t> data) {
    std::vector<uint8_t> bytes{protection};
    if (protection != 0x01) bytes.insert(bytes.end(), request.key.begin(), request.key.end());
    bytes.insert(bytes.end(), data.begin(), data.end());
    const auto hash = nid::sha1(std::span<const uint8_t>(bytes));
    std::array<uint8_t, kDigestSize> result{};
    std::copy_n(hash.begin(), result.size(), result.begin());
    return result;
}

/// PARAM.SFO of a save with its list of protected files.
struct SaveInfo {
    struct Protected {
        std::string name;
        std::array<uint8_t, kDigestSize> digest{};
    };
    ParamSfo sfo;
    std::vector<Protected> files;
    uint8_t protection = 0;

    static SaveInfo read(const fs::path& folder) {
        auto sfo = ParamSfo::parse(read_host_file(folder / kSfoName, Problem::Broken));
        if (!sfo) throw Problem::Broken;
        SaveInfo info;
        info.sfo = std::move(*sfo);
        const auto params = info.sfo.binary("SAVEDATA_PARAMS");
        if (!params.empty()) info.protection = params[0];
        const auto list = info.sfo.binary("SAVEDATA_FILE_LIST");
        for (size_t at = 0; at + kListEntry <= list.size() && list[at] != 0; at += kListEntry) {
            const auto name = list.begin() + static_cast<ptrdiff_t>(at);
            const auto end = name + static_cast<ptrdiff_t>(kListName);
            Protected entry{{name, std::find(name, end, uint8_t{0})}, {}};
            std::copy_n(end, kDigestSize, entry.digest.begin());
            info.files.push_back(std::move(entry));
        }
        return info;
    }

    void write(const fs::path& folder) {
        std::vector<uint8_t> list(kListEntry * kListEntries);
        for (size_t i = 0; i < files.size(); ++i) {
            const auto at = list.begin() + static_cast<ptrdiff_t>(i * kListEntry);
            std::copy_n(files[i].name.begin(), std::min(files[i].name.size(), kListName), at);
            std::copy(files[i].digest.begin(), files[i].digest.end(), at + static_cast<ptrdiff_t>(kListName));
        }
        std::vector<uint8_t> params(128);
        params[0] = protection;
        sfo.set_binary("SAVEDATA_FILE_LIST", std::move(list));
        sfo.set_binary("SAVEDATA_PARAMS", std::move(params));
        write_host_file(folder / kSfoName, sfo.serialize());
    }

    const Protected* find(const std::string& name) const {
        const auto it = std::find_if(files.begin(), files.end(), [&](const auto& f) { return f.name == name; });
        return it == files.end() ? nullptr : &*it;
    }
    void forget(const std::string& name) {
        std::erase_if(files, [&](const Protected& f) { return f.name == name; });
    }
};

void save(const Request& request, bool secure, bool create) {
    GuestMemory& mem = request.mem;
    const uint8_t protection = secure ? request.protection() : uint8_t{0};
    const fs::path folder = create ? request.folder() : request.existing_folder();
    if (folder.empty()) throw Problem::Parameter;
    const fs::path data_file = request.file.empty() ? fs::path() : request.data_file(folder);
    std::span<const uint8_t> data;
    if (!data_file.empty() && request.data_size != 0) {
        data = {mem.host_ptr(request.buffer, request.data_size), request.data_size};
    }

    SaveInfo info;
    if (!create || is_file(folder / kSfoName)) {
        try {
            info = SaveInfo::read(folder);
        } catch (const Problem& problem) {
            if (!create || problem != Problem::Broken) throw; // a new save replaces a damaged one
        }
    }
    if (secure && !data_file.empty()) {
        info.forget(request.file);
        if (info.files.size() == kListEntries) throw Problem::Parameter;
        info.files.push_back({request.file, checksum(request, protection, data)});
        info.protection = protection;
    } else {
        info.forget(request.file);
    }

    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) throw Problem::Access;
    if (create) {
        info.sfo.set_text("CATEGORY", "MS", 4);
        info.sfo.set_text("TITLE", fixed_string(mem, request.param + kTitle, 128), 128);
        info.sfo.set_text("SAVEDATA_TITLE", fixed_string(mem, request.param + kSaveTitle, 128), 128);
        info.sfo.set_text("SAVEDATA_DETAIL", fixed_string(mem, request.param + kDetail, 1024), 1024);
        info.sfo.set_text("SAVEDATA_DIRECTORY", request.game + request.save, 64);
        info.sfo.set_number("PARENTAL_LEVEL", mem.read_u8(request.param + kParentalLevel));
        for (uint32_t i = 0; i < kPictureNames.size(); ++i) {
            const uint32_t picture = request.param + kPictures + i * 16;
            const uint32_t buffer = mem.read_u32(picture), size = mem.read_u32(picture + 8);
            if (buffer != 0 && size != 0) write_host_file(folder / kPictureNames[i], {mem.host_ptr(buffer, size), size});
        }
    }
    if (!data_file.empty()) write_host_file(data_file, data);
    info.write(folder);
}

/// Gives the program the pictures and the sound of a save that it has room for.
void load_pictures(const Request& request, const fs::path& folder) {
    for (uint32_t i = 0; i < kPictureNames.size(); ++i) {
        const uint32_t picture = request.param + kPictures + i * 16;
        const uint32_t buffer = request.mem.read_u32(picture), room = request.mem.read_u32(picture + 4);
        if (buffer == 0 || !is_file(folder / kPictureNames[i])) continue;
        const auto data = read_host_file(folder / kPictureNames[i], Problem::NoFile);
        const auto size = static_cast<uint32_t>(std::min<size_t>(data.size(), room));
        if (size != 0) request.mem.write_block(buffer, data.data(), size);
        request.mem.write_u32(picture + 8, size);
    }
}

/// What a program gets besides the data, and that data which does not fit counts as broken, is as in PPSSPP.
void load(const Request& request) {
    GuestMemory& mem = request.mem;
    const bool secure = request.mode != ReadData;
    const uint8_t protection = secure ? request.protection() : uint8_t{0};
    const fs::path folder = request.existing_folder();
    const SaveInfo info = SaveInfo::read(folder);
    if (!request.file.empty()) {
        const auto data = read_host_file(request.data_file(folder), Problem::NoFile);
        mem.write_u32(request.param + kDataSize, 0); // when it cannot be loaded
        if (const auto* entry = info.find(request.file)) {
            if (!secure || info.protection != protection || entry->digest != checksum(request, protection, data)) {
                throw Problem::Broken;
            }
        } else if (request.mode == ReadDataSecure) {
            throw Problem::Broken;
        }
        if (request.buffer != 0) {
            if (data.size() > mem.read_u32(request.param + kBufferSize)) throw Problem::Broken;
            if (!data.empty()) mem.write_block(request.buffer, data.data(), data.size());
        }
        mem.write_u32(request.param + kDataSize, static_cast<uint32_t>(data.size()));
    }
    mem.write_u32(request.param + kBind, kBound);
    load_pictures(request, folder);
    write_fixed(mem, request.param + kTitle, info.sfo.text("TITLE"), 128);
    write_fixed(mem, request.param + kSaveTitle, info.sfo.text("SAVEDATA_TITLE"), 128);
    write_fixed(mem, request.param + kDetail, info.sfo.text("SAVEDATA_DETAIL"), 1024);
}

void erase(const Request& request) {
    const fs::path folder = request.existing_folder();
    SaveInfo info = SaveInfo::read(folder);
    if (request.file.empty()) return;
    const fs::path path = request.data_file(folder);
    if (!is_file(path)) throw Problem::NoFile;
    std::error_code ec;
    fs::remove(path, ec);
    if (ec) throw Problem::Access;
    info.forget(request.file);
    info.write(folder);
}

/// Deletes the files of a save and its folder. A save has no folders of its own.
void delete_folder(const fs::path& folder) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file()) throw Problem::Access;
        files.push_back(it->path());
    }
    for (const auto& file : files) {
        if (!ec) fs::remove(file, ec);
    }
    if (!ec) fs::remove(folder, ec);
    if (ec) throw Problem::Access;
}

bool matches(std::string_view pattern, std::string_view name) {
    if (pattern.empty()) return name.empty();
    if (pattern[0] == '*') return matches(pattern.substr(1), name) || (!name.empty() && matches(pattern, name.substr(1)));
    return !name.empty() && (pattern[0] == '?' || pattern[0] == name[0]) && matches(pattern.substr(1), name.substr(1));
}

/// Fills a SceIoStat for a save: the PSP takes the times from its PARAM.SFO.
std::array<uint8_t, 88> save_stat(const fs::path& folder) {
    std::array<uint8_t, 88> stat{};
    if (!vfs_memory_stick_stat(folder / kSfoName, stat)) vfs_memory_stick_stat(folder, stat);
    return stat;
}

void list_saves(const Request& request) {
    const uint32_t list = request.pointer(kIdList);
    if (list == 0) throw Problem::Parameter;
    GuestMemory& mem = request.mem;
    std::vector<std::string> names;
    std::error_code ec;
    const std::string pattern = request.save == "<>" ? "*" : request.save;
    for (fs::directory_iterator it(save_root(), ec), end; !ec && it != end; it.increment(ec)) {
        const auto utf8 = it->path().filename().u8string();
        const std::string name(utf8.begin(), utf8.end());
        if (!name.starts_with(request.game) || !is_folder(it->path())) continue;
        const std::string save = name.substr(request.game.size());
        if (save.size() < kSaveNameSize && matches(pattern, save)) names.push_back(save);
    }
    std::sort(names.begin(), names.end());
    const uint32_t room = mem.read_u32(list), entries = mem.read_u32(list + 8);
    const auto count = static_cast<uint32_t>(std::min<size_t>(names.size(), room));
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t entry = entries + i * 72;
        const auto stat = save_stat(save_root() / (request.game + names[i]));
        mem.write_u32(entry, 0x11ffu);
        mem.write_block(entry + 4, stat.data() + 16, 48);
        write_fixed(mem, entry + 52, names[i], kSaveNameSize);
    }
    mem.write_u32(list + 4, count);
}

void list_files(const Request& request) {
    const uint32_t list = request.pointer(kFileList);
    if (list == 0) throw Problem::Parameter;
    GuestMemory& mem = request.mem;
    const fs::path folder = request.existing_folder();
    const SaveInfo info = SaveInfo::read(folder);
    std::array<std::vector<std::string>, 3> names; // protected, normal, system
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const auto utf8 = it->path().filename().u8string();
        const std::string name(utf8.begin(), utf8.end());
        if (name.size() > 12 || !is_file(it->path())) continue;
        const bool system = name == kSfoName || std::count(kPictureNames.begin(), kPictureNames.end(), name) != 0;
        names[system ? 2 : (info.find(name) ? 0 : 1)].push_back(name);
    }
    for (uint32_t kind = 0; kind < names.size(); ++kind) {
        std::sort(names[kind].begin(), names[kind].end());
        const uint32_t room = mem.read_u32(list + kind * 4), entries = mem.read_u32(list + 24 + kind * 4);
        const auto count = entries == 0 ? 0u : static_cast<uint32_t>(std::min<size_t>(names[kind].size(), room));
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t entry = entries + i * 80;
            std::array<uint8_t, 88> stat{};
            vfs_memory_stick_stat(folder / names[kind][i], stat);
            mem.write_u32(entry, 0x21ffu); // the PSP leaves st_attr alone
            mem.write_block(entry + 8, stat.data() + 8, 56);
            write_fixed(mem, entry + 64, names[kind][i], 16);
        }
        mem.write_u32(list + 12 + kind * 4, count);
    }
    mem.write_u32(request.param + kBind, kBound);
}

uint64_t clusters(uint64_t bytes) { return (bytes + kClusterSize - 1) / kClusterSize; }

std::string size_text(uint64_t kb) {
    char text[16];
    if (kb >= 1024 * 1024) std::snprintf(text, sizeof(text), "%u GB", static_cast<unsigned>(kb / (1024 * 1024)));
    else if (kb >= 1024) std::snprintf(text, sizeof(text), "%u MB", static_cast<unsigned>(kb / 1024));
    else std::snprintf(text, sizeof(text), "%u KB", static_cast<unsigned>(kb));
    return text;
}

void write_size(GuestMemory& mem, uint32_t addr, uint64_t kb) {
    mem.write_u32(addr, static_cast<uint32_t>(kb));
    write_fixed(mem, addr + 4, size_text(kb), 8);
}

/// Writes the free space: cluster size, free clusters, KB and text. Returns the free clusters.
uint64_t write_free_space(GuestMemory& mem, uint32_t addr) {
    std::error_code ec;
    const auto space = fs::space(vfs_system_folder(), ec);
    if (ec) throw Problem::NoMemoryStick;
    const uint64_t free = std::min<uint64_t>(space.available / kClusterSize, kMaxFreeClusters);
    mem.write_u32(addr, kClusterSize);
    mem.write_u32(addr + 4, static_cast<uint32_t>(free));
    write_size(mem, addr + 8, std::min<uint64_t>(space.available / 1024, kMaxFreeKb));
    return free;
}

void write_used_space(GuestMemory& mem, uint32_t addr, uint64_t used) {
    mem.write_u32(addr, static_cast<uint32_t>(used));
    write_size(mem, addr + 4, used * kClusterSize / 1024);
    write_size(mem, addr + 16, used * kClusterSize / 1024);
}

/// Clusters that a save takes up, with one for its folder.
uint64_t used_clusters(const fs::path& folder) {
    uint64_t used = 1;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code size_error;
        const uint64_t size = it->file_size(size_error);
        if (!size_error) used += clusters(size);
    }
    return used;
}

void report_sizes(const Request& request) {
    GuestMemory& mem = request.mem;
    if (const uint32_t free = request.pointer(kMsFree)) write_free_space(mem, free);
    if (const uint32_t utility = request.pointer(kUtilityData)) {
        uint64_t needed = 2; // the folder and PARAM.SFO
        if (!request.file.empty()) needed += clusters(request.data_size);
        for (uint32_t i = 0; i < kPictureNames.size(); ++i) {
            needed += clusters(mem.read_u32(request.param + kPictures + i * 16 + 8));
        }
        write_used_space(mem, utility, needed);
    }
    if (const uint32_t existing = request.pointer(kMsData)) {
        const std::string name = fixed_string(mem, existing, 13) + fixed_string(mem, existing + 16, kSaveNameSize);
        if (!safe_name(name) || !is_folder(save_root() / name)) throw Problem::NoData;
        write_used_space(mem, existing + 36, used_clusters(save_root() / name));
    }
}

void report_needed_size(const Request& request) {
    const uint32_t info = request.pointer(kSizeInfo);
    if (info == 0) throw Problem::Parameter;
    GuestMemory& mem = request.mem;
    uint64_t needed = 2;
    for (uint32_t kind = 0; kind < 2; ++kind) {
        const uint32_t count = std::min(mem.read_u32(info + kind * 4), 1000u), entries = mem.read_u32(info + 8 + kind * 4);
        for (uint32_t i = 0; entries != 0 && i < count; ++i) needed += clusters(mem.read_u32(entries + i * 24));
    }
    const uint64_t free = write_free_space(mem, info + 16);
    const fs::path folder = request.folder();
    const bool exists = !folder.empty() && is_folder(folder);
    const uint64_t reusable = exists ? used_clusters(folder) : 0;
    if (needed > free) write_size(mem, info + 36, (needed - free) * kClusterSize / 1024);
    if (needed > free + reusable) write_size(mem, info + 48, (needed - free - reusable) * kClusterSize / 1024);
    if (!exists) throw Problem::NoData;
}

// Numbers of the messages in savedata_utility.rco.
enum Words : size_t {
    AskDelete = 9, DeleteDone = 10, DeleteFailed = 11, NothingThere = 15, LoadDamaged = 26, LoadFailed = 31, SaveFailed = 32,
    AskLoad = 40, LoadWorks = 41, LoadDone = 42, AskSave = 43, SaveWorks = 44, SaveDone = 45, AskOverwrite = 46, DeleteWorks = 83,
};

bool loads(uint32_t mode) { return mode == Load || mode == ListLoad; }
bool saves(uint32_t mode) { return mode == Save || mode == ListSave; }

/// A time as the system settings want it.
std::u16string time_text(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute) {
    char text[64];
    switch (system_date_format()) {
    case 1: std::snprintf(text, sizeof(text), "%u/%u/%u", month, day, year); break;
    case 2: std::snprintf(text, sizeof(text), "%u/%u/%u", day, month, year); break;
    default: std::snprintf(text, sizeof(text), "%u/%u/%u", year, month, day); break;
    }
    std::string result = text;
    const bool half = system_clock_has_12_hours();
    std::snprintf(text, sizeof(text), "  %u:%02u%s", half ? (hour + 11) % 12 + 1 : hour, minute, !half ? "" : hour < 12 ? " AM" : " PM");
    return utf16_of(result + text);
}

std::shared_ptr<const media::ResourceFile::Picture> picture_of(gpu::TextureImage&& image) {
    return std::make_shared<media::ResourceFile::Picture>(media::ResourceFile::Picture{image.width, image.height, std::move(image.rgba)});
}

} // namespace

SavedataDialog::SavedataDialog(CpuContext* ctx, uint32_t param, Unattended unattended)
    : param_(param), unattended_(unattended) {
    mode_ = ctx->mem->read_u32(param + kMode);
    cross_confirms_ = screen_.cross_confirms = ctx->mem->read_u32(param + 8) != 0;
    screen_.language = ctx->mem->read_u32(param + 4);
}

bool SavedataDialog::visible() const { return (mode_ >= Load && mode_ <= ListAllDelete) || mode_ == Delete; }

uint32_t SavedataDialog::run(CpuContext* ctx) {
    try {
        const Request request(*ctx->mem, param_);
        switch (mode_) {
        case AutoLoad: case Load: case ListLoad: case ReadDataSecure: case ReadData: load(request); break;
        case AutoSave: case Save: case ListSave: case MakeDataSecure: save(request, true, true); break;
        case MakeData: save(request, false, true); break;
        case WriteDataSecure: save(request, true, false); break;
        case WriteData: save(request, false, false); break;
        case ListDelete: case AutoDelete: case Delete: case DeleteData:
            delete_folder(request.existing_folder());
            break;
        case ListAllDelete:
            for (const Slot& slot : slots_) delete_folder(save_root() / (request.game + slot.save));
            return kCancelled; // what the PSP reports when the list is empty afterwards
        case EraseSecure: case Erase: erase(request); break;
        case List: list_saves(request); break;
        case Files: list_files(request); break;
        case Sizes: report_sizes(request); break;
        case GetSize: report_needed_size(request); break;
        default: throw Problem::Parameter;
        }
        return 0;
    } catch (const Problem& problem) {
        return error_code(mode_, problem);
    } catch (const MemoryAccessError&) {
        return error_code(mode_, Problem::Parameter);
    } catch (const fs::filesystem_error&) {
        return error_code(mode_, Problem::Access);
    }
}

/// Fills in what the dialog shows about a save: what is on the memory stick, or what the program is about to write.
void SavedataDialog::describe(CpuContext* ctx, Slot& slot) {
    const Request request(*ctx->mem, param_);
    slot.entry = {};
    slot.entry.exists = slot.exists;
    if (slot.exists) {
        const fs::path folder = save_root() / (request.game + slot.save);
        std::string title = "damaged";
        try {
            const ParamSfo sfo = SaveInfo::read(folder).sfo;
            title = sfo.text("SAVEDATA_TITLE");
            slot.entry.title = utf16_of(sfo.text("TITLE"));
            slot.entry.save_title = utf16_of(title);
            slot.entry.detail = utf16_of(sfo.text("SAVEDATA_DETAIL"));
        } catch (const Problem&) {
            slot.entry.broken = true;
        }
        const auto stat = save_stat(folder);
        const auto number = [&](size_t at) { return static_cast<unsigned>(stat[at] | (stat[at + 1] << 8)); };
        char time[40];
        std::snprintf(time, sizeof(time), "%04u-%02u-%02u %02u:%02u", number(48), number(50), number(52), number(54), number(56));
        slot.modified = time;
        slot.label = slot.modified + "  " + title + "  (" + slot.save + ")";
        slot.entry.time = time_text(number(48), number(50), number(52), number(54), number(56));
        slot.entry.size = utf16_of(std::to_string(used_clusters(folder) * kClusterSize / 1024) + " KB");
        gpu::TextureImage image;
        if (!slot.entry.broken && gpu::read_picture(folder / kPictureNames[0], image)) slot.entry.icon = picture_of(std::move(image));
        return;
    }
    GuestMemory& mem = request.mem;
    slot.label = slot.save + "  (new)";
    const bool listed = mode_ == ListSave;
    // The list has an own picture for new saves, which the program can choose.
    const uint32_t picture = listed ? (mem.read_u32(param_) > kNewData ? mem.read_u32(param_ + kNewData) : 0u) : param_ + kPictures;
    if (picture != 0) {
        const uint32_t buffer = mem.read_u32(picture), size = mem.read_u32(picture + 8);
        gpu::TextureImage image;
        if (buffer != 0 && size != 0 && gpu::read_png(std::span<const uint8_t>(mem.host_ptr(buffer, size), size), image)) {
            slot.entry.icon = picture_of(std::move(image));
        }
    }
    slot.entry.save_title = utf16_of(fixed_string(mem, param_ + kSaveTitle, 128));
    const std::time_t now = std::time(nullptr);
    if (const std::tm* time = std::localtime(&now)) {
        slot.entry.time = time_text(static_cast<unsigned>(time->tm_year + 1900), static_cast<unsigned>(time->tm_mon + 1),
                                    static_cast<unsigned>(time->tm_mday), static_cast<unsigned>(time->tm_hour), static_cast<unsigned>(time->tm_min));
    }
    uint64_t needed = 2 + clusters(request.data_size);
    for (uint32_t i = 0; i < kPictureNames.size(); ++i) needed += clusters(mem.read_u32(param_ + kPictures + i * 16 + 8));
    slot.entry.size = utf16_of(std::to_string(needed * kClusterSize / 1024) + " KB");
}

/// Collects the saves that the program offers, or all that exist for a name "<>".
void SavedataDialog::find_slots(CpuContext* ctx) {
    const Request request(*ctx->mem, param_);
    std::vector<std::string> names;
    if (const uint32_t list = ctx->mem->read_u32(param_ + kSaveNameList); list != 0) {
        for (uint32_t i = 0; i < 1000; ++i) {
            std::string name = fixed_string(*ctx->mem, list + i * kSaveNameSize, kSaveNameSize);
            if (name.empty()) break;
            names.push_back(std::move(name));
        }
    }
    if (names.empty()) names.push_back(request.save);
    slots_.clear();
    for (const std::string& name : names) {
        const std::string folder = request.game + name;
        if (!safe_name(folder)) continue;
        Slot slot;
        slot.save = name;
        slot.exists = is_folder(save_root() / folder);
        if (slot.exists || mode_ == ListSave) describe(ctx, slot);
        if (slot.exists || mode_ == ListSave) slots_.push_back(std::move(slot));
    }
}

/// Shows the list of saves. Returns false when it is empty.
bool SavedataDialog::ask_list(CpuContext* ctx) {
    find_slots(ctx);
    if (slots_.empty()) return false;
    const Request request(*ctx->mem, param_);
    const uint32_t focus = ctx->mem->read_u32(param_) > kFocus ? ctx->mem->read_u32(param_ + kFocus) : 0u;
    const auto position = [&](auto predicate) {
        const auto it = std::find_if(slots_.begin(), slots_.end(), predicate);
        return it == slots_.end() ? size_t{0} : static_cast<size_t>(it - slots_.begin());
    };
    const auto by_time = [&](const Slot& a, const Slot& b) {
        return a.exists != b.exists ? a.exists : a.exists && a.modified < b.modified;
    };
    const auto last_existing = [&] {
        size_t best = position([](const Slot& s) { return s.exists; });
        for (size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i].exists && by_time(slots_[best], slots_[i])) best = i;
        }
        return best;
    };
    size_t selected = position([&](const Slot& s) { return s.save == request.save; });
    switch (focus) {
    case 1: selected = 0; break;
    case 2: selected = slots_.size() - 1; break;
    case 3: selected = last_existing(); break;
    case 4: selected = static_cast<size_t>(std::min_element(slots_.begin(), slots_.end(), by_time) - slots_.begin()); break;
    case 7: selected = position([](const Slot& s) { return !s.exists; }); break;
    case 8:
        for (size_t i = 0; i < slots_.size(); ++i) {
            if (!slots_[i].exists) selected = i;
        }
        break;
    default: break;
    }
    show_list(selected);
    return true;
}

void SavedataDialog::show(SaveScreen::Part part, size_t words) {
    auto save = std::make_shared<SaveScreen>();
    save->action = loads(mode_) ? SaveScreen::Action::Load : saves(mode_) ? SaveScreen::Action::Save : SaveScreen::Action::Delete;
    save->part = part;
    for (const Slot& slot : slots_) save->entries.push_back(slot.entry);
    save->chosen = chosen_;
    save->words = words;
    screen_.save = std::move(save);
    screen_.title = loads(mode_) ? "Load" : saves(mode_) ? "Save" : "Delete";
    screen_.choices.clear();
    screen_.selected = 0;
}

void SavedataDialog::show_list(size_t selected) {
    stage_ = Stage::List;
    show(SaveScreen::Part::List, 0);
    screen_.text = mode_ == ListSave ? "Where should the game be saved?" : "Which save?";
    for (const Slot& slot : slots_) screen_.choices.push_back(slot.label);
    screen_.selected = selected;
}

void SavedataDialog::ask(const std::string& question, size_t words) {
    stage_ = Stage::Question;
    show(SaveScreen::Part::Question, words);
    screen_.text = question;
    screen_.choices = {"Yes", "No"};
    // "No" is chosen at first when something would be lost.
    screen_.selected = words == AskOverwrite || words == AskDelete ? 1 : 0;
}

/// Does what was asked for. A user sees that it is being done.
std::optional<uint32_t> SavedataDialog::work(CpuContext* ctx) {
    if (unattended_ != Unattended::Wait) return run(ctx);
    stage_ = Stage::Working;
    working_ = display_vblanks() + kWorkingVblanks;
    show(SaveScreen::Part::Working, loads(mode_) ? LoadWorks : saves(mode_) ? SaveWorks : DeleteWorks);
    screen_.text = "Please wait...";
    return std::nullopt;
}

/// Acts on a confirmed choice. Returns nothing when another question follows.
std::optional<uint32_t> SavedataDialog::confirmed(CpuContext* ctx) {
    if (stage_ == Stage::List) {
        chosen_ = screen_.selected;
        const Slot& slot = slots_[chosen_];
        write_fixed(*ctx->mem, param_ + kSaveName, slot.save, kSaveNameSize);
        if (mode_ == ListSave && slot.exists) {
            ask("Overwrite this save?\n\n" + slot.label, AskOverwrite);
            return std::nullopt;
        }
        if (mode_ == ListDelete) {
            ask("Delete this save?\n\n" + slot.label, AskDelete);
            return std::nullopt;
        }
        return work(ctx);
    }
    return screen_.selected == 0 ? work(ctx) : refused();
}

/// After "No": back to the list, if there was one.
std::optional<uint32_t> SavedataDialog::refused() {
    if (mode_ != ListSave && mode_ != ListDelete) return kCancelled;
    show_list(chosen_);
    return std::nullopt;
}

/// The first question. Returns a result when there is nothing to ask.
std::optional<uint32_t> SavedataDialog::begin(CpuContext* ctx) {
    const Request request(*ctx->mem, param_);
    const fs::path folder = request.folder();
    const bool exists = !folder.empty() && is_folder(folder);
    screen_.hint = std::string(cross_confirms_ ? "X" : "O") + ": confirm    " + (cross_confirms_ ? "O" : "X") + ": cancel";
    if (mode_ == ListLoad || mode_ == ListSave || mode_ == ListDelete) {
        if (!ask_list(ctx)) return error_code(mode_, Problem::NoData);
    } else if (mode_ == ListAllDelete) {
        find_slots(ctx);
        if (slots_.empty()) return error_code(mode_, Problem::NoData);
        ask("Delete all " + std::to_string(slots_.size()) + " saves of this game?", AskDelete);
    } else {
        if (mode_ != Save && !exists) return error_code(mode_, Problem::NoData);
        Slot slot;
        slot.save = request.save;
        slot.exists = exists;
        describe(ctx, slot);
        slots_ = {std::move(slot)};
        chosen_ = 0;
        if (mode_ == Load) ask("Load this save?", AskLoad);
        else if (mode_ == Delete) ask("Delete this save?", AskDelete);
        else if (exists) ask("Overwrite the existing save?", AskOverwrite);
        else ask("Save the game?", AskSave);
    }
    return std::nullopt;
}

/// Tells the user how it went. As on a PSP only the button for going back closes this.
void SavedataDialog::tell(CpuContext* ctx, uint32_t result) {
    stage_ = Stage::Message;
    result_ = result;
    const bool deletes = !loads(mode_) && !saves(mode_);
    if (deletes || result == error_code(mode_, Problem::NoData)) {
        slots_.clear();
    } else if (result == 0 && chosen_ < slots_.size()) {
        slots_[chosen_].exists = true;
        describe(ctx, slots_[chosen_]);
    }
    size_t words = loads(mode_) ? LoadFailed : saves(mode_) ? SaveFailed : DeleteFailed;
    if (result == 0) words = loads(mode_) ? LoadDone : saves(mode_) ? SaveDone : DeleteDone;
    else if (result == error_code(mode_, Problem::NoData)) words = NothingThere;
    else if (loads(mode_) && result == error_code(mode_, Problem::Broken)) words = LoadDamaged;
    show(SaveScreen::Part::Message, words);
    if (result == 0) screen_.text = screen_.title + " completed";
    else if (words == NothingThere) screen_.text = "There is no data";
    else screen_.text = loads(mode_) ? "Load failed" : (saves(mode_) ? "Unable to save data." : "Unable to delete data.");
    screen_.hint = std::string(cross_confirms_ ? "O" : "X") + ": back";
}

/// The result after a message, or nothing when the list of saves comes back.
std::optional<uint32_t> SavedataDialog::told(CpuContext* ctx) {
    const bool failed = result_ != 0 && result_ != error_code(mode_, Problem::NoData);
    const bool tries_again = failed && unattended_ == Unattended::Wait && (mode_ == ListLoad || mode_ == ListSave || mode_ == ListDelete);
    if (!tries_again && (mode_ != ListDelete || result_ != 0)) return result_;
    // The user can delete more until leaving the list or until nothing is left, and choose another save when one fails.
    if (const auto result = begin(ctx)) tell(ctx, *result);
    return std::nullopt;
}

std::optional<uint32_t> SavedataDialog::update(CpuContext* ctx, uint32_t pressed) {
    if (!visible()) return run(ctx);
    std::optional<uint32_t> result;
    try {
        if (stage_ == Stage::Start) result = begin(ctx);
        if (!result) {
            auto answer = answer_dialog(screen_, pressed, cross_confirms_);
            if (stage_ == Stage::Message && answer == DialogAnswer::Confirm) answer = DialogAnswer::Pending;
            if (unattended_ != Unattended::Wait && ++updates_ >= kAutomaticUpdates) {
                updates_ = 0;
                const bool deletes = mode_ == ListDelete || mode_ == ListAllDelete || mode_ == Delete;
                const bool refuses = deletes && unattended_ != Unattended::ConfirmDeletes;
                answer = stage_ == Stage::Message || refuses ? DialogAnswer::Cancel : DialogAnswer::Confirm;
                if (stage_ == Stage::Question) screen_.selected = 0;
            }
            if (stage_ == Stage::Working) {
                if (static_cast<int32_t>(display_vblanks() - working_) >= 0) result = run(ctx);
            } else if (stage_ == Stage::Message) {
                if (answer == DialogAnswer::Cancel) result = told(ctx);
                if (result) {
                    hide_dialog();
                    return result;
                }
            } else {
                if (answer == DialogAnswer::Cancel && stage_ == Stage::Question && unattended_ == Unattended::Wait) result = refused();
                else if (answer == DialogAnswer::Cancel) result = kCancelled;
                if (answer == DialogAnswer::Confirm) result = confirmed(ctx);
            }
        }
    } catch (const Problem& problem) {
        result = error_code(mode_, problem);
    } catch (const MemoryAccessError&) {
        hide_dialog();
        return error_code(mode_, Problem::Parameter);
    }
    if (result == kCancelled) {
        hide_dialog();
        return result;
    }
    if (result) tell(ctx, *result);
    show_dialog(screen_);
    return std::nullopt;
}

namespace {

// Offsets in SceUtilityGamedataInstallParams.
constexpr uint32_t kInstallGame = 52, kInstallData = 68, kInstallTitle = 88, kInstallSaveTitle = 216, kInstallDetail = 344;
constexpr uint32_t kInstallParentalLevel = 1368, kInstallProgress = 1372, kInstallRemaining = 1376;
constexpr uint32_t kInstallMissing = 1384, kInstallMissingText = 1392, kInstallFree = 1400, kInstallFreeText = 1408;
constexpr uint32_t kErrNoFreeSpace = 0x80111902u; // JPCSP
// What a PSP gives when a file cannot be written is not known: the sources name 0x80111901 (memory stick removed) and
// 0x80111903 (write protected), but show no case for them. So it ends as if the user had left it.
constexpr uint32_t kCannotWrite = kCancelled;
constexpr size_t kInstallPart = 4u << 20u; // copied at each update, so that the program goes on meanwhile

void write_number64(GuestMemory& mem, uint32_t addr, uint64_t value) {
    mem.write_u32(addr, static_cast<uint32_t>(value));
    mem.write_u32(addr + 4, static_cast<uint32_t>(value >> 32u));
}

} // namespace

DataInstall::DataInstall(uint32_t param, std::vector<File> files) : param_(param), files_(std::move(files)) {
    std::erase_if(files_, [](const File& file) { return !safe_name(file.name); });
    for (const File& file : files_) total_ += file.size;
}

/// Makes the folder, or throws the result when the files cannot be copied.
void DataInstall::start(CpuContext* ctx) {
    GuestMemory& mem = *ctx->mem;
    if (vfs_system_folder().empty()) throw kCannotWrite;
    const std::string name = fixed_string(mem, param_ + kInstallGame, 13) + fixed_string(mem, param_ + kInstallData, kSaveNameSize);
    if (!safe_name(name)) throw kCannotWrite;
    std::error_code ec;
    const auto space = fs::space(vfs_system_folder(), ec);
    if (ec) throw kCannotWrite;
    const uint64_t missing = total_ > space.available ? total_ - space.available : 0u;
    write_number64(mem, param_ + kInstallMissing, missing);
    write_fixed(mem, param_ + kInstallMissingText, size_text(missing / 1024), 8);
    write_number64(mem, param_ + kInstallFree, space.available);
    write_fixed(mem, param_ + kInstallFreeText, size_text(space.available / 1024), 8);
    if (missing != 0) throw kErrNoFreeSpace;
    folder_ = save_root() / name;
    fs::create_directories(folder_, ec);
    if (ec) throw kCannotWrite;
}

void DataInstall::copy_part() {
    const File& file = files_[file_];
    if (!out_.is_open()) {
        written_ = 0;
        // One that cannot be read stays empty.
        if (vfs_read_file(std::string(kFolder) + "/" + file.name, data_) != 0) data_.clear();
        out_.open(folder_ / file.name, std::ios::binary | std::ios::trunc);
    }
    const size_t part = std::min(kInstallPart, data_.size() - written_);
    out_.write(reinterpret_cast<const char*>(data_.data() + written_), static_cast<std::streamsize>(part));
    if (!out_) throw kCannotWrite;
    written_ += part;
    copied_ = std::min(total_, copied_ + part);
    if (written_ < data_.size()) return;
    out_.close();
    if (!out_) throw kCannotWrite;
    data_ = {};
    ++file_;
}

void DataInstall::finish(CpuContext* ctx) {
    GuestMemory& mem = *ctx->mem;
    const fs::path path = folder_ / kSfoName;
    ParamSfo sfo; // entries that are there already stay
    if (is_file(path)) sfo = ParamSfo::parse(read_host_file(path, Problem::NoFile)).value_or(ParamSfo{});
    sfo.set_text("TITLE", fixed_string(mem, param_ + kInstallTitle, 128), 128);
    sfo.set_text("SAVEDATA_TITLE", fixed_string(mem, param_ + kInstallSaveTitle, 128), 128);
    sfo.set_text("SAVEDATA_DETAIL", fixed_string(mem, param_ + kInstallDetail, 1024), 1024);
    sfo.set_number("PARENTAL_LEVEL", mem.read_u32(param_ + kInstallParentalLevel));
    sfo.set_text("CATEGORY", "MS", 4);
    sfo.set_text("SAVEDATA_DIRECTORY", folder_.filename().string(), 64);
    write_host_file(path, sfo.serialize());
    copied_ = total_;
}

std::optional<uint32_t> DataInstall::update(CpuContext* ctx) {
    try {
        if (folder_.empty()) start(ctx);
        if (file_ < files_.size()) copy_part();
        const bool over = file_ >= files_.size();
        if (over) finish(ctx);
        ctx->mem->write_u32(param_ + kInstallProgress, percent());
        write_number64(*ctx->mem, param_ + kInstallRemaining, total_ - copied_);
        return over ? std::optional<uint32_t>(0u) : std::nullopt;
    } catch (const uint32_t error) {
        return error;
    } catch (const Problem&) { // of PARAM.SFO
        return kCannotWrite;
    }
}

bool save_screenshot(CpuContext* ctx, uint32_t param) {
    GuestMemory& mem = *ctx->mem;
    constexpr uint32_t kPng = 1, kNumbered = 1, kMostPictures = 9999;
    const auto field = [&](uint32_t offset) { return mem.read_u32(param + offset); };
    const uint32_t picture = field(64), stride = field(68), format = field(72), width = field(84), height = field(88);
    const std::string folder_name = fixed_string(mem, param + 92, 12), name = fixed_string(mem, param + 104, 192);
    if (field(56) != kPng || width == 0 || width > 512 || height == 0 || height > 512 || stride < width || stride > 1024 ||
        format > 3 || !safe_name(folder_name) || !safe_name(name) || vfs_system_folder().empty()) {
        return false;
    }
    gpu::TextureImage image{width, height, std::vector<uint32_t>(size_t{width} * height)};
    const auto wide = [](uint32_t value, uint32_t bits) { // to 8 bits
        value &= (1u << bits) - 1u;
        return value * 255u / ((1u << bits) - 1u);
    };
    try {
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t at = y * stride + x;
                const uint32_t c = format == 3 ? mem.read_u32(picture + at * 4) : mem.read_u16(picture + at * 2);
                uint32_t color = c;
                if (format == 0) color = wide(c, 5) | wide(c >> 5u, 6) << 8u | wide(c >> 11u, 5) << 16u;
                if (format == 1) color = wide(c, 5) | wide(c >> 5u, 5) << 8u | wide(c >> 10u, 5) << 16u;
                if (format == 2) color = wide(c, 4) | wide(c >> 4u, 4) << 8u | wide(c >> 8u, 4) << 16u;
                image.rgba[size_t{y} * width + x] = color | 0xff000000u;
            }
        }
    } catch (const MemoryAccessError&) {
        return false;
    }
    const fs::path folder = vfs_system_folder() / "ms0" / "PSP" / "SCREENSHOT" / folder_name;
    std::error_code ec;
    fs::create_directories(folder, ec);
    fs::path path = folder / (name + ".png");
    if (field(296) == kNumbered) {
        uint32_t number = 1;
        do {
            char end[16];
            std::snprintf(end, sizeof(end), "_%04u.png", number);
            path = folder / (name + end);
        } while (fs::exists(path, ec) && ++number <= kMostPictures);
        if (number > kMostPictures) return false;
    }
    return gpu::write_png(path, image);
}

} // namespace anypsp::prx
