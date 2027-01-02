#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/added_drives.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "loader/disc_image.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace anypsp::prx {
namespace {

constexpr int32_t PSP_O_RDONLY = 0x0001;
constexpr int32_t PSP_O_WRONLY = 0x0002;
constexpr int32_t PSP_O_RDWR = 0x0003;
constexpr int32_t PSP_O_APPEND = 0x0100;
constexpr int32_t PSP_O_CREAT = 0x0200;
constexpr int32_t PSP_O_TRUNC = 0x0400;
constexpr int32_t PSP_O_EXCL = 0x0800;

constexpr int32_t PSP_SEEK_SET = 0;
constexpr int32_t PSP_SEEK_CUR = 1;
constexpr int32_t PSP_SEEK_END = 2;

constexpr uint32_t SCE_ERRNO_ENOENT = 0x80010002u;
constexpr uint32_t SCE_KERNEL_ERROR_BADF = 0x80020323u;
constexpr uint32_t SCE_ERRNO_EACCES = 0x8001000Du;
constexpr uint32_t SCE_ERRNO_EINVAL = 0x80010016u;
constexpr uint32_t SCE_ERRNO_EEXIST = 0x80010011u;
constexpr uint32_t SCE_ERRNO_ENOTDIR = 0x80010014u;
constexpr uint32_t SCE_ERRNO_ENOTEMPTY = 0x8001005Au;
constexpr uint32_t SCE_ERRNO_EIO = 0x80010005u;
constexpr uint32_t SCE_ERRNO_EFAULT = 0x8001000Eu;
constexpr uint32_t SCE_KERNEL_ERROR_ASYNC_BUSY = 0x80020329u;
constexpr uint32_t SCE_KERNEL_ERROR_NOASYNC = 0x8002032Au;
constexpr uint32_t SCE_KERNEL_ERROR_UNSUP = 0x80020325u;
constexpr uint32_t SCE_KERNEL_ERROR_ALIAS_USED = 0x80020326u;
constexpr uint32_t SCE_KERNEL_ERROR_NOCWD = 0x8002032Cu;
constexpr uint32_t SCE_KERNEL_ERROR_NAMETOOLONG = 0x8002032Du;
constexpr uint32_t SCE_KERNEL_ERROR_NO_MEMORY = 0x80020190u;
constexpr uint32_t SCE_KERNEL_ERROR_MFILE = 0x80020320u;

constexpr uint32_t SCE_ERRNO_EROFS = 0x8001001Eu;
constexpr uint32_t SCE_KERNEL_ERROR_UNKNOWN_SEMID = 0x80020199u;
constexpr uint32_t SCE_KERNEL_ERROR_XDEV = 0x80020322u;
constexpr uint32_t SCE_KERNEL_ERROR_NODEV = 0x80020321u;
constexpr uint32_t SCE_KERNEL_ERROR_INVALID_WHENCE = 0x80020324u;
constexpr uint32_t SCE_KERNEL_ERROR_ILLEGAL_ADDR = 0x800200D3u;
constexpr uint32_t SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT = 0x800200D2u;
constexpr uint32_t SCE_KERNEL_ERROR_PRIV_REQUIRED = 0x800200D1u;
constexpr uint32_t SCE_KERNEL_ERROR_ILLEGAL_PRIORITY = 0x80020193u;
constexpr uint32_t SCE_KERNEL_ERROR_ILLEGAL_CONTEXT = 0x80020064u;

/// An operation that runs on a thread of its own while the program goes on.
struct AsyncOperation {
    std::function<int64_t(CpuContext*)> work;
    uint64_t duration_us = 0;
    int32_t fd = -1;
    uint32_t flag = 0; // event flag that is set at the end
    bool started = false;
    bool done = false;
    bool closes = false; // the descriptor is free once the result is collected
    int64_t result = 0;
};

struct OpenFile {
    enum class Kind { Host, Disc, Sectors, Terminal, Storage, Added, None };
    Kind kind = Kind::None;
    std::fstream stream; // Host
    fs::path path;
    bool readable = false;
    bool writable = false;
    bool append = false;
    bool in_flash = false;     // on flash0: or flash1:
    bool debug_link = false;   // host0: the development cable, writes to it do not wait
    std::shared_ptr<loader::DiscImage> disc; // Disc and Sectors: the one it was opened on
    uint32_t first_sector = 0; // Disc
    uint64_t size = 0;         // Disc: bytes, Sectors: sectors
    int64_t position = 0;
    std::shared_ptr<added_drives::Handle> added; // on a drive of the program
    std::shared_ptr<AsyncOperation> operation;
    int32_t async_priority = -1;  // set by the program, -1 = follow the caller
    int32_t first_priority = 0;   // of the thread that started the first operation
    uint32_t callback = 0, callback_argument = 0;
};

using loader::DiscImage;

constexpr const char* kProgramFolder = "PSP/GAME/HOMEBREW";
std::string g_vfs_root;
std::string g_system_folder; // instead of the root, for what all programs share
std::shared_ptr<DiscImage> g_disc;
std::string g_disc_file; // the image it reads
std::set<std::string> g_removed_devices; // names without numbers
std::unordered_map<uint32_t, std::string> g_thread_folders; // with the device; a thread has none until it chooses one
std::map<int32_t, std::unique_ptr<OpenFile>> g_files;
std::unordered_map<uint32_t, std::shared_ptr<AsyncOperation>> g_operations;
int32_t g_default_async_priority = -1;

/// What programs told the drivers of the memory stick.
struct StickState {
    std::vector<uint32_t> driver_callbacks, folder_callbacks; // of mscmhc0: and of fatms0:
    std::array<uint32_t, 4> counters{};
    uint32_t assigned = 1; // whether the file system of the stick is in use
    uint32_t oem_value = 0;
};
StickState g_stick;

OpenFile* find_file(int32_t fd) {
    const auto it = g_files.find(fd);
    return it == g_files.end() ? nullptr : it->second.get();
}

int32_t available_fd() {
    for (int32_t fd = 3; fd < 64; ++fd) {
        if (!g_files.contains(fd)) return fd;
    }
    return -1;
}

bool read_guest_path(CpuContext* ctx, uint32_t addr, std::string& path) {
    if (!ctx->mem || !addr) { ctx->r[2] = SCE_ERRNO_EFAULT; return false; }
    try { path = ctx->mem->read_cstr(addr); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return false; }
    if (path.empty()) { ctx->r[2] = SCE_ERRNO_ENOENT; return false; }
    if (path.size() == 256) { ctx->r[2] = SCE_ERRNO_EINVAL; return false; }
    return true;
}

bool within_path(const fs::path& root, const fs::path& path) {
    auto r = root.begin(), p = path.begin();
    for (; r != root.end(); ++r, ++p) {
        if (p == path.end() || *r != *p) return false;
    }
    return true;
}

/// What a guest path stands for.
struct Location {
    enum class Kind { Host, Disc, RawDisc, Terminal, Storage, Added };
    Kind kind = Kind::Host;
    std::string device;
    std::string inside; // path below the device's root, without . and .., or all of it on an added drive
    fs::path host;      // Kind::Host
    std::shared_ptr<added_drives::Drive> drive; // Kind::Added
    bool is_root() const { return inside.empty(); }
};

/// Some games write the names of devices in capitals.
std::string lower_case(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return text;
}

/// "UMD0000" is "umd0": the digits at the end are a number.
std::string plain_device_name(const std::string& written_name) {
    std::string name = lower_case(written_name);
    const size_t digits = name.find_last_not_of("0123456789") + 1;
    while (digits + 1 < name.size() && name[digits] == '0') name.erase(digits, 1);
    return name;
}

/// The names that the system gives to its devices before a program starts.
const std::map<std::string, std::string>& first_drive_names() {
    static const std::map<std::string, std::string> kNames{
        {"ms0", "fatms0"}, {"disc0", "isofs0"}, {"flash0", "flashfat0"}, {"flash1", "flashfat1"}};
    return kNames;
}
std::map<std::string, std::string> g_drive_names = first_drive_names(); // as they are now

std::string without_number(const std::string& name) { return name.substr(0, name.find_last_not_of("0123456789") + 1); }

/// The device behind a name, or nothing when the PSP has no such device.
std::optional<Location> find_device(const std::string& written_name) {
    std::string name = plain_device_name(written_name);
    if (g_removed_devices.contains(without_number(name)) && !added_drives::find(name)) return std::nullopt;
    if (const auto given = g_drive_names.find(name); given != g_drive_names.end()) {
        name = given->second;
    } else if (first_drive_names().contains(name)) {
        return std::nullopt; // the program has taken this name away
    }
    Location location;
    location.device = name;
    if ((location.drive = added_drives::find(name))) {
        location.kind = Location::Kind::Added;
        return location;
    }
    if (g_removed_devices.contains(without_number(name))) return std::nullopt;
    if (name == "host0") return location;
    if (name == "fatms0" || name == "fatms") {
        location.device = "ms0";
    } else if (name == "flashfat0" || name == "flashfat1") {
        location.device = "flash" + name.substr(8);
    } else if (name == "isofs0" || name == "isofs") {
        location.device = "disc0";
        if (g_disc) location.kind = Location::Kind::Disc;
    } else if (name == "umd" || name == "umd0" || name == "umd1") {
        location.device = "disc0";
        if (g_disc) location.kind = Location::Kind::RawDisc;
    } else if (name.starts_with("tty")) {
        location.kind = Location::Kind::Terminal;
    } else if (name.starts_with("msstor")) {
        location.kind = Location::Kind::Storage;
    } else {
        return std::nullopt;
    }
    return location;
}

/// The name of 8 + 3 characters that the FAT file system of a memory stick gives to a file.
/// `number` tells apart files whose names begin alike.
std::string short_name(const std::string& name, uint32_t number) {
    if (name == "." || name == "..") return name;
    constexpr size_t kBase = 8, kExtension = 3;
    const auto dot = name.rfind('.');
    const bool has_extension = dot != std::string::npos && dot != 0;
    bool changed = false;
    const auto convert = [&](const std::string& text) {
        std::string out;
        for (const char c : text) {
            const bool lower = c >= 'a' && c <= 'z';
            if (c == ' ' || c == '.') { changed = true; continue; }
            const bool allowed = std::string_view("+,;=[]").find(c) == std::string_view::npos;
            changed = changed || !allowed || (lower && has_extension);
            out += !allowed ? '_' : lower ? static_cast<char>(c - 32) : c;
        }
        return out;
    };
    std::string base = convert(has_extension ? name.substr(0, dot) : name);
    std::string extension = has_extension ? convert(name.substr(dot + 1)) : "";
    if (base.size() > kBase || extension.size() > kExtension) changed = true;
    if (changed) {
        const std::string tail = "~" + std::to_string(number);
        base = base.substr(0, std::min(base.size(), kBase - tail.size())) + tail;
    }
    return base + (extension.empty() ? "" : "." + extension.substr(0, kExtension));
}

struct NamedEntry {
    std::string name, short_name;
    fs::path path;
};

/// The files of a host directory by name, with their short names.
std::vector<NamedEntry> named_entries(const fs::path& directory, std::error_code& ec) {
    std::vector<NamedEntry> entries;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().u8string();
        entries.push_back({std::string(name.begin(), name.end()), "", it->path()});
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    std::set<std::string> used;
    for (auto& entry : entries) {
        uint32_t number = 1;
        do {
            entry.short_name = short_name(entry.name, number++);
        } while (!used.insert(entry.short_name).second && number < 100000);
    }
    return entries;
}

/// The path of a file in a directory. The PSP ignores case and also knows files by short names.
fs::path find_entry(const fs::path& directory, const std::string& name) {
    fs::path exact = directory;
    try {
        exact /= fs::path(std::u8string(name.begin(), name.end()));
    } catch (const std::runtime_error&) { // compilers differ in the type, but all derive from this
        exact /= "?"; // not text, so there is no such file
    }
    std::error_code ec;
    if (fs::exists(exact, ec) || !fs::is_directory(directory, ec)) return exact;
    const auto same = [&](const std::string& other) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
        return std::equal(name.begin(), name.end(), other.begin(), other.end(),
                          [&](char a, char b) { return lower(a) == lower(b); });
    };
    const auto entries = named_entries(directory, ec);
    for (const auto& entry : entries) {
        if (same(entry.name)) return entry.path;
    }
    for (const auto& entry : entries) {
        if (same(entry.short_name)) return entry.path;
    }
    return exact;
}

/// The folder of the host that has a device. The program's own folder is not shared with other programs.
fs::path device_folder(const Location& location) {
    const auto is_own = [&] {
        const std::string_view own = kProgramFolder, inside = location.inside;
        return inside.size() >= own.size() && (inside.size() == own.size() || inside[own.size()] == '/') &&
               std::equal(own.begin(), own.end(), inside.begin(), [](char a, char b) { return a == (b >= 'a' && b <= 'z' ? b - 32 : b); });
    };
    const bool shared = location.device.starts_with("flash") || (location.device == "ms0" && !is_own());
    return (shared ? vfs_system_folder() : fs::path(g_vfs_root)) / location.device;
}

/// Gives a path its device. Without one it starts from the folder of the calling thread, even when it begins
/// with a slash: the C library of programs adds the device itself. Returns 0 or an error.
uint32_t complete_path(std::string& path) {
    path.erase(0, path.find_first_not_of(' '));
    if (path.find(':') == std::string::npos) {
        const auto folder = g_thread_folders.find(current_thread_id());
        if (folder == g_thread_folders.end()) return SCE_KERNEL_ERROR_NOCWD;
        path.insert(0, folder->second + "/");
    }
    return path.size() >= 1023u ? SCE_KERNEL_ERROR_NAMETOOLONG : 0u;
}

/// Finds out what a guest path stands for. Returns 0 or an error.
uint32_t locate(std::string guest_path, Location& location) {
    if (g_vfs_root.empty()) return SCE_ERRNO_EACCES;
    std::replace(guest_path.begin(), guest_path.end(), '\\', '/');
    if (const uint32_t error = complete_path(guest_path)) return error;
    const auto colon = guest_path.find(':');
    const std::string device = guest_path.substr(0, colon);
    guest_path.erase(0, colon + 1);
    const auto found = find_device(device);
    if (!found) return SCE_KERNEL_ERROR_NODEV;
    location = *found;
    if (location.kind == Location::Kind::Added) {
        location.inside = guest_path; // as it is written: what it means is the drive's affair
        return 0;
    }
    std::vector<std::string> parts;
    for (size_t at = 0; at < guest_path.size();) {
        const size_t end = std::min(guest_path.find('/', at), guest_path.size());
        const std::string part = guest_path.substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == ".") continue;
        if (part != "..") {
            parts.push_back(part);
        } else if (parts.empty()) {
            return SCE_ERRNO_EACCES; // above the root
        } else {
            parts.pop_back();
        }
    }
    for (const auto& part : parts) location.inside += (location.inside.empty() ? "" : "/") + part;
    if (location.kind != Location::Kind::Host) return 0;

    // The path must stay in the device's folder, also when there are links.
    std::error_code ec;
    const auto root = fs::weakly_canonical(device_folder(location), ec);
    if (ec) return SCE_ERRNO_EACCES;
    try {
        fs::path path = root;
        for (const auto& part : parts) path = find_entry(path, part);
        location.host = parts.empty() ? root : fs::weakly_canonical(path, ec);
    }
    catch (const fs::filesystem_error&) { return SCE_ERRNO_EACCES; }
    return ec || !within_path(root, location.host) ? SCE_ERRNO_EACCES : 0u;
}

/// Reads the path argument at `addr`. Returns false with the error in $v0.
bool locate_argument(CpuContext* ctx, uint32_t addr, Location& location) {
    std::string guest_path;
    if (!read_guest_path(ctx, addr, guest_path)) return false;
    if (const uint32_t error = locate(guest_path, location)) { ctx->r[2] = error; return false; }
    return true;
}

/// The same for calls that change files, which only work in folders of the host.
bool locate_writable(CpuContext* ctx, uint32_t addr, Location& location) {
    if (!locate_argument(ctx, addr, location)) return false;
    if (location.kind != Location::Kind::Host) { ctx->r[2] = SCE_KERNEL_ERROR_UNSUP; return false; }
    return true;
}

bool is_open(const fs::path& path) {
    return std::any_of(g_files.begin(), g_files.end(), [&](const auto& entry) {
        return entry.second->kind == OpenFile::Kind::Host && entry.second->path == path;
    });
}

uint32_t io_error(const std::error_code& ec) {
    if (ec == std::errc::no_such_file_or_directory) return SCE_ERRNO_ENOENT;
    if (ec == std::errc::file_exists) return SCE_ERRNO_EEXIST;
    if (ec == std::errc::not_a_directory) return SCE_ERRNO_ENOTDIR;
    if (ec == std::errc::directory_not_empty) return SCE_ERRNO_ENOTEMPTY;
    if (ec == std::errc::permission_denied) return SCE_ERRNO_EACCES;
    return SCE_ERRNO_EIO;
}

// Create without truncating an existing file, including when another process
// creates it between the existence check and the open.
int create_exclusive(const fs::path& path) {
#ifdef _WIN32
    const int fd = _wopen(path.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY,
                          _S_IREAD | _S_IWRITE);
    if (fd < 0) return errno;
    _close(fd);
#else
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0666);
    if (fd < 0) return errno;
    ::close(fd);
#endif
    return 0;
}

using StatBytes = std::array<uint8_t, 88>;
void put16(StatBytes& b, size_t p, uint16_t v) {
    b[p] = static_cast<uint8_t>(v);
    b[p + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(StatBytes& b, size_t p, uint32_t v) {
    put16(b, p, static_cast<uint16_t>(v));
    put16(b, p + 2, static_cast<uint16_t>(v >> 16));
}
void put_date(StatBytes& b, size_t p, int year, int month, int day,
              int hour, int minute, int second, uint32_t usec) {
    put16(b, p, static_cast<uint16_t>(year));
    put16(b, p + 2, static_cast<uint16_t>(month));
    put16(b, p + 4, static_cast<uint16_t>(day));
    put16(b, p + 6, static_cast<uint16_t>(hour));
    put16(b, p + 8, static_cast<uint16_t>(minute));
    put16(b, p + 10, static_cast<uint16_t>(second));
    put32(b, p + 12, usec);
}
#ifdef _WIN32
void put_filetime(StatBytes& b, size_t p, FILETIME ft) {
    SYSTEMTIME t{};
    if (!FileTimeToSystemTime(&ft, &t)) return;
    const uint64_t ticks = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    put_date(b, p, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
             static_cast<uint32_t>((ticks % 10000000ULL) / 10));
}
#else
void put_timespec(StatBytes& b, size_t p, const timespec& ts) {
    std::tm t{};
    if (!gmtime_r(&ts.tv_sec, &t)) return;
    put_date(b, p, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour,
             t.tm_min, t.tm_sec, static_cast<uint32_t>(ts.tv_nsec / 1000));
}
#endif

// SceIoStat contains three 16-byte ScePspDateTime values and six
// device-specific words. Host-private fields have no portable meaning.
bool file_stat(const fs::path& path, StatBytes& b) {
    b.fill(0);
    uint32_t type, perms;
    uint64_t size;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA s{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &s)) return false;
    const bool dir = (s.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool link = (s.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    type = link ? 0x4000u : (dir ? 0x1000u : 0x2000u);
    perms = (s.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0555u : 0777u; // FAT knows no others
    size = dir ? 0 : (static_cast<uint64_t>(s.nFileSizeHigh) << 32) | s.nFileSizeLow;
    put_filetime(b, 16, s.ftCreationTime);
    put_filetime(b, 32, s.ftLastAccessTime);
    put_filetime(b, 48, s.ftLastWriteTime);
#else
    struct stat s{};
    if (::lstat(path.c_str(), &s) != 0) return false;
    type = S_ISLNK(s.st_mode) ? 0x4000u : (S_ISDIR(s.st_mode) ? 0x1000u : 0x2000u);
    perms = (s.st_mode & 0222u) ? 0777u : 0555u; // FAT knows no others
    size = S_ISDIR(s.st_mode) ? 0 : static_cast<uint64_t>(s.st_size);
#ifdef __APPLE__
    put_timespec(b, 16, s.st_birthtimespec);
    put_timespec(b, 32, s.st_atimespec);
    put_timespec(b, 48, s.st_mtimespec);
#else
    // POSIX ctime is an inode change time, not a creation time.
    put_timespec(b, 32, s.st_atim);
    put_timespec(b, 48, s.st_mtim);
#endif
#endif
    put32(b, 0, type | perms);
    const uint32_t attr = type == 0x1000u ? 0x10u : (type == 0x4000u ? 0x08u : 0x20u);
    put32(b, 4, attr | ((perms & 0222u) ? 0u : 1u));
    put32(b, 8, static_cast<uint32_t>(size));
    put32(b, 12, static_cast<uint32_t>(size >> 32));
    return true;
}

/// FAT keeps the last access as a date and the last change in steps of two seconds.
bool stick_stat(const fs::path& path, StatBytes& b) {
    if (!file_stat(path, b)) return false;
    put32(b, 28, 0); // microseconds
    put32(b, 60, 0);
    std::fill(b.begin() + 38, b.begin() + 48, uint8_t{0});
    b[58] &= 0xfeu;
    return true;
}

void disc_stat(const DiscImage::Entry& entry, StatBytes& b) {
    b.fill(0);
    put32(b, 0, entry.is_directory ? 0x116Du : 0x216Du);
    put32(b, 4, entry.is_directory ? 0x10u : 0x20u);
    put32(b, 8, entry.size);
    const auto& t = entry.recorded;
    for (const size_t p : {16, 32, 48}) put_date(b, p, 1900 + t[0], t[1], t[2], t[3], t[4], t[5], 0);
    put32(b, 64, entry.sector); // programs use it to open files by sector
}

/// Time a device needs for an operation. The numbers are of the order of a memory stick's; the
/// disc is quicker here than a real one.
uint64_t device_time(uint64_t bytes) { return 50u + bytes / 10u; }

/// Lets other threads run while the device works.
void device_wait(CpuContext* ctx, uint64_t bytes = 0) {
    if (guest_runtime_active() && guest_wait_error() == 0) guest_delay_us(ctx, device_time(bytes));
}

/// Checks a buffer argument. Returns 0 or an error.
uint32_t buffer_error(CpuContext* ctx, uint32_t addr, uint32_t size) {
    if (addr == 0) return SCE_ERRNO_EINVAL;
    if (addr >= 0x80000000u || size >= 0x80000000u) return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
    try { ctx->mem->host_ptr(addr, std::max(size, 1u)); }
    catch (const MemoryAccessError&) { return SCE_KERNEL_ERROR_ILLEGAL_ADDR; }
    return 0;
}

int64_t as_result(uint32_t error) { return static_cast<int32_t>(error); }

using DriveFunction = added_drives::Function;

uint64_t file_size(OpenFile& file) {
    if (file.kind != OpenFile::Kind::Host) return file.size;
    file.stream.clear();
    file.stream.seekg(0, std::ios::end);
    return static_cast<uint64_t>(static_cast<std::streamoff>(file.stream.tellg()));
}

int64_t read_file(CpuContext* ctx, OpenFile& file, uint32_t addr, uint32_t size) {
    if (const auto added = file.added) return added->call(ctx, DriveFunction::Read, {addr, size});
    if (file.kind == OpenFile::Kind::Terminal || file.kind == OpenFile::Kind::Storage) return 0;
    const uint64_t unit = file.kind == OpenFile::Kind::Sectors ? DiscImage::kSectorSize : 1u;
    const uint64_t total = file_size(file);
    const uint64_t position = static_cast<uint64_t>(file.position);
    const uint64_t count = position >= total ? 0u : std::min<uint64_t>(size, total - position);
    if (count == 0) return 0;
    uint8_t* out;
    try { out = ctx->mem->host_ptr(addr, static_cast<size_t>(count * unit)); }
    catch (const MemoryAccessError&) { return as_result(SCE_KERNEL_ERROR_ILLEGAL_ADDR); }
    if (file.kind == OpenFile::Kind::Host) {
        file.stream.seekg(static_cast<std::streamoff>(position));
        file.stream.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(count));
        if (file.stream.bad()) return as_result(SCE_ERRNO_EIO);
    } else {
        const uint64_t start = static_cast<uint64_t>(file.first_sector) * DiscImage::kSectorSize;
        if (file.disc != g_disc) return as_result(SCE_ERRNO_EIO); // that disc is no longer in the drive
        try { g_disc->read(start + position * unit, out, static_cast<size_t>(count * unit)); }
        catch (const std::runtime_error&) { return as_result(SCE_ERRNO_EIO); }
    }
    file.position += static_cast<int64_t>(count);
    return static_cast<int64_t>(count);
}

uint32_t read_rest(OpenFile& file, std::vector<uint8_t>& data) {
    if (file.kind != OpenFile::Kind::Host && file.kind != OpenFile::Kind::Disc) return SCE_KERNEL_ERROR_UNSUP;
    const uint64_t total = file_size(file), position = static_cast<uint64_t>(file.position);
    data.resize(position < total ? static_cast<size_t>(total - position) : 0u);
    if (file.kind == OpenFile::Kind::Host) {
        file.stream.seekg(static_cast<std::streamoff>(position));
        file.stream.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!file.stream) return SCE_ERRNO_EIO;
    } else {
        if (file.disc != g_disc) return SCE_ERRNO_EIO;
        try { g_disc->read(uint64_t{file.first_sector} * DiscImage::kSectorSize + position, data.data(), data.size()); }
        catch (const std::runtime_error&) { return SCE_ERRNO_EIO; }
    }
    file.position += static_cast<int64_t>(data.size());
    return 0;
}

int64_t write_file(CpuContext* ctx, OpenFile& file, uint32_t addr, uint32_t size) {
    if (const auto added = file.added) return added->call(ctx, DriveFunction::Write, {addr, size});
    const char* data = reinterpret_cast<const char*>(ctx->mem->host_ptr(addr, std::max(size, 1u)));
    if (file.kind == OpenFile::Kind::Terminal) {
        std::cout.write(data, size).flush();
        return size;
    }
    if (size == 0) return 0;
    if (file.append) file.position = static_cast<int64_t>(file_size(file));
    file.stream.clear();
    file.stream.seekp(static_cast<std::streamoff>(file.position));
    if (!file.stream.write(data, size).flush()) return as_result(SCE_ERRNO_EIO);
    file.position += size;
    return size;
}

int64_t seek_file(CpuContext* ctx, OpenFile& file, int64_t offset, int32_t whence) {
    if (whence < PSP_SEEK_SET || whence > PSP_SEEK_END) return as_result(SCE_KERNEL_ERROR_INVALID_WHENCE);
    if (const auto added = file.added) {
        const auto bits = static_cast<uint64_t>(offset);
        return added->call(ctx, DriveFunction::Seek, {static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32),
                                                      static_cast<uint32_t>(whence)});
    }
    constexpr int64_t kLargest = 0xFFFFFFFF;
    if (offset > kLargest || offset < -kLargest) return as_result(SCE_ERRNO_EINVAL);
    const int64_t base = whence == PSP_SEEK_SET   ? 0
                         : whence == PSP_SEEK_CUR ? file.position
                                                  : static_cast<int64_t>(file_size(file));
    if (base + offset < 0 || base + offset > kLargest) return as_result(SCE_ERRNO_EINVAL);
    return file.position = base + offset;
}

/// Files of the disc can be named by their place: sce_lbn0x<sector>_size0x<bytes>.
bool parse_sector_name(const std::string& name, uint32_t& sector, uint32_t& size) {
    constexpr std::string_view kStart = "sce_lbn", kSize = "_size";
    const auto middle = name.find(kSize);
    if (!name.starts_with(kStart) || middle == std::string::npos) return false;
    sector = static_cast<uint32_t>(std::strtoul(name.c_str() + kStart.size(), nullptr, 0));
    size = static_cast<uint32_t>(std::strtoul(name.c_str() + middle + kSize.size(), nullptr, 0));
    return true;
}

uint32_t open_disc_file(const Location& location, bool write, OpenFile& file) {
    if (write) return SCE_ERRNO_EROFS;
    file.kind = OpenFile::Kind::Disc;
    file.disc = g_disc;
    if (location.kind == Location::Kind::RawDisc) {
        // The device itself is read in sectors, a file name on it in bytes.
        if (location.is_root()) file.kind = OpenFile::Kind::Sectors;
        file.size = location.is_root() ? g_disc->sector_count() : g_disc->size();
        return 0;
    }
    uint32_t sector = 0, size = 0;
    if (parse_sector_name(location.inside, sector, size)) {
        if (sector >= g_disc->sector_count()) return SCE_ERRNO_ENOENT;
        file.first_sector = sector;
        file.size = size;
        return 0;
    }
    try {
        const auto entry = g_disc->find(location.inside);
        if (!entry) return SCE_ERRNO_ENOENT;
        if (entry->is_directory) return SCE_ERRNO_EACCES;
        file.first_sector = entry->sector;
        file.size = entry->size;
    } catch (const std::runtime_error&) {
        return SCE_ERRNO_EIO;
    }
    return 0;
}

/// Opens a file. Returns 0 or an error.
uint32_t open_file(const Location& location, int32_t flags, OpenFile& file) {
    const int32_t access = flags & PSP_O_RDWR;
    const bool r = (access & PSP_O_RDONLY) != 0, w = (access & PSP_O_WRONLY) != 0;
    file.readable = r;
    file.writable = w;
    if (location.kind == Location::Kind::Terminal || location.kind == Location::Kind::Storage) {
        file.kind = location.kind == Location::Kind::Terminal ? OpenFile::Kind::Terminal : OpenFile::Kind::Storage;
        return 0;
    }
    if ((!r && !w) || ((flags & (PSP_O_TRUNC | PSP_O_APPEND)) && !w)) return SCE_ERRNO_EINVAL;
    if (location.kind != Location::Kind::Host) return open_disc_file(location, w, file);
    if (location.device == "disc0" && w) return SCE_ERRNO_EROFS;
    if (location.device == "ms0" && location.inside.find_first_of("*?") != std::string::npos) return SCE_ERRNO_EINVAL;
    if (flags & PSP_O_CREAT) {
        const int error = create_exclusive(location.host);
        if (error && (error != EEXIST || (flags & PSP_O_EXCL))) {
            return io_error(std::error_code(error, std::generic_category()));
        }
    }
    std::error_code ec;
    if (!fs::is_regular_file(location.host, ec)) return ec ? io_error(ec) : SCE_ERRNO_EACCES;
    if (flags & PSP_O_TRUNC) {
        fs::resize_file(location.host, 0, ec);
        if (ec) return io_error(ec);
    }
    // Opening an ostream alone truncates the file, so writers open it for reading as well and
    // guest access is checked separately.
    const auto mode = std::ios::binary | std::ios::in | (w ? std::ios::out : std::ios::openmode{});
    file.stream.open(location.host, mode);
    if (!file.stream.is_open()) return SCE_ERRNO_EACCES;
    file.kind = OpenFile::Kind::Host;
    file.path = location.host;
    file.in_flash = location.device.starts_with("flash");
    file.append = (flags & PSP_O_APPEND) != 0;
    file.debug_link = location.device == "host0";
    return 0;
}

uint32_t open_location(CpuContext* ctx, const Location& location, int32_t flags, uint32_t mode, OpenFile& file) {
    if (location.kind != Location::Kind::Added) return open_file(location, flags, file);
    const auto bits = static_cast<uint32_t>(flags);
    auto handle = std::make_shared<added_drives::Handle>(ctx, location.drive, added_drives::number_of(location.device), bits);
    const int64_t result = handle->call_with_path(ctx, DriveFunction::Open, location.inside, {bits, mode});
    if (result < 0) return static_cast<uint32_t>(result);
    file.kind = OpenFile::Kind::Added;
    file.added = std::move(handle);
    file.readable = (flags & PSP_O_RDONLY) != 0;
    file.writable = (flags & PSP_O_WRONLY) != 0;
    return 0;
}

/// Carries out a call with a path in $a0 when that path is on a drive of the program.
bool call_added_drive(CpuContext* ctx, DriveFunction function, uint32_t second = 0, uint32_t third = 0) {
    const auto registers = ctx->r;
    std::string path;
    Location location;
    if (!read_guest_path(ctx, ctx->r[4], path) || locate(path, location) != 0u || location.kind != Location::Kind::Added) {
        ctx->r = registers;
        return false;
    }
    constexpr uint32_t kNotAFile = 0x01000000u;
    const added_drives::Handle handle(ctx, location.drive, added_drives::number_of(location.device), kNotAFile);
    ctx->r[2] = static_cast<uint32_t>(handle.call_with_path(ctx, function, location.inside, {second, third}));
    return true;
}

/// Errors of calls that are not possible in interrupt handlers.
bool in_handler(CpuContext* ctx) {
    if (!guest_in_interrupt()) return false;
    ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;
    return true;
}

/// Calls that block refuse to do so in handlers and with interrupts or dispatching disabled.
bool cannot_wait(CpuContext* ctx) {
    const uint32_t error = guest_wait_error();
    if (error) ctx->r[2] = error;
    return error != 0;
}

/// Finds an open file with no operation under way, or sets the error.
OpenFile* idle_file(CpuContext* ctx, int32_t fd) {
    OpenFile* file = find_file(fd);
    if (file && !file->operation) return file;
    ctx->r[2] = file ? SCE_KERNEL_ERROR_ASYNC_BUSY : SCE_KERNEL_ERROR_BADF;
    return nullptr;
}

/// Opens a file under this number.
void open_as(CpuContext* ctx, int32_t fd) {
    std::string guest_path;
    Location location;
    if (!read_guest_path(ctx, ctx->r[4], guest_path)) return;
    if (fd < 0) { ctx->r[2] = SCE_KERNEL_ERROR_MFILE; return; }
    uint32_t error = locate(guest_path, location);
    auto file = std::make_unique<OpenFile>();
    if (!error) error = open_location(ctx, location, static_cast<int32_t>(ctx->r[5]), ctx->r[6], *file);
    if (!error) g_files[fd] = std::move(file);
    if (location.kind != Location::Kind::Terminal && location.kind != Location::Kind::Storage &&
        location.kind != Location::Kind::Added) {
        device_wait(ctx);
    }
    ctx->r[2] = error ? error : static_cast<uint32_t>(fd);
}
void sceIoOpen(CpuContext* ctx) {
    if (!cannot_wait(ctx)) open_as(ctx, available_fd());
}

/// True for programs that set an SDK version for which closing and result pointers are checked.
bool strict_async() { return compiled_sdk_version() > 0x02060010u; }

void sceIoClose(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (in_handler(ctx)) return;
    OpenFile* file = find_file(fd);
    if (!file && fd >= 0 && fd <= 2) { ctx->r[2] = 0; return; }
    if (!file) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (file->operation && strict_async()) { ctx->r[2] = SCE_KERNEL_ERROR_ASYNC_BUSY; return; }
    if (cannot_wait(ctx)) return;
    // Older programs may close a file in the middle of an operation. One that has not begun is
    // dropped, otherwise closing waits for its end.
    while (file && file->operation && file->operation->started && !file->operation->done) {
        guest_delay_us(ctx, 50);
        file = find_file(fd);
    }
    if (file && file->operation) {
        const uint32_t flag = file->operation->flag;
        std::erase_if(g_operations, [&](const auto& entry) { return entry.second == file->operation; });
        g_files.erase(fd);
        delete_kernel_flag(ctx, flag);
    } else {
        if (const auto added = file ? file->added : nullptr) {
            const int64_t result = added->call(ctx, DriveFunction::Close);
            if (result < 0) { ctx->r[2] = static_cast<uint32_t>(result); return; }
            file = nullptr;
        }
        const bool waits = file && (file->kind == OpenFile::Kind::Host || file->kind == OpenFile::Kind::Disc);
        g_files.erase(fd);
        if (waits) device_wait(ctx);
    }
    ctx->r[2] = 0;
}

/// sceIoReopen(file, flags, mode, fd): another file under the same number. Also for the console's three.
void sceIoReopen(CpuContext* ctx) {
    const uint32_t path = ctx->r[4], fd = ctx->r[7];
    if ((path & 0x80000000u) != 0u && !sysmem::called_from_kernel(ctx)) { ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_ADDR; return; }
    ctx->r[4] = fd;
    sceIoClose(ctx);
    ctx->r[4] = path;
    if (static_cast<int32_t>(ctx->r[2]) >= 0) open_as(ctx, static_cast<int32_t>(fd));
}
template <uint32_t Fd> void reopen_console(CpuContext* ctx) {
    ctx->r[7] = Fd;
    sceIoReopen(ctx);
}

/// sceIoCloseAll() gives nothing back.
void sceIoCloseAll(CpuContext* ctx) {
    std::vector<int32_t> open;
    for (const auto& [fd, file] : g_files) open.push_back(fd);
    for (const int32_t fd : open) {
        ctx->r[4] = static_cast<uint32_t>(fd);
        sceIoClose(ctx);
    }
}

void sceIoRead(CpuContext* ctx) {
    OpenFile* file = idle_file(ctx, static_cast<int32_t>(ctx->r[4]));
    if (!file) return;
    if (!file->readable) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (cannot_wait(ctx)) return;
    if (const uint32_t error = buffer_error(ctx, ctx->r[5], ctx->r[6])) {
        if (ctx->r[5] == 0u) device_wait(ctx, 0u); // only the driver notices this one
        ctx->r[2] = error;
        return;
    }
    const int64_t result = read_file(ctx, *file, ctx->r[5], ctx->r[6]);
    file = find_file(static_cast<int32_t>(ctx->r[4]));
    if (!file || !file->added) device_wait(ctx, result > 0 ? static_cast<uint64_t>(result) : 0u);
    ctx->r[2] = static_cast<uint32_t>(result);
}

void sceIoWrite(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const uint32_t size = ctx->r[6];
    if ((fd == 1 || fd == 2) && !find_file(fd)) {
        ctx->r[2] = size ? buffer_error(ctx, ctx->r[5], size) : 0u;
        if (ctx->r[2] != 0 || size == 0) return;
        std::ostream& stream = fd == 1 ? std::cout : std::cerr;
        stream.write(reinterpret_cast<const char*>(ctx->mem->host_ptr(ctx->r[5], size)), size).flush();
        ctx->r[2] = size;
        return;
    }
    OpenFile* file = idle_file(ctx, fd);
    if (!file) return;
    if (!file->writable) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (cannot_wait(ctx)) return;
    // The settings store creates its file by writing nothing from nowhere, so on flash1: this has to work.
    // On the memory stick a PSP gives an error.
    const bool nothing = size == 0u && ctx->r[5] == 0u && file->in_flash;
    if (const uint32_t error = nothing ? 0u : buffer_error(ctx, ctx->r[5], size)) { ctx->r[2] = error; return; }
    const int64_t result = nothing ? 0 : write_file(ctx, *file, ctx->r[5], size);
    file = find_file(fd);
    if (file && file->kind == OpenFile::Kind::Host && !file->debug_link) device_wait(ctx, size);
    ctx->r[2] = static_cast<uint32_t>(result);
}

/// The PSP's EABI passes arguments 5-8 in $t0-$t3; the 64-bit offset takes $a2:$a3.
int64_t offset_argument(const CpuContext* ctx) {
    return std::bit_cast<int64_t>(static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32));
}

void sceIoLseek(CpuContext* ctx) {
    const OpenFile* idle = idle_file(ctx, static_cast<int32_t>(ctx->r[4]));
    const int64_t result = idle ? seek_file(ctx, *find_file(static_cast<int32_t>(ctx->r[4])), offset_argument(ctx),
                                            static_cast<int32_t>(ctx->r[8]))
                                : as_result(ctx->r[2]);
    ctx->r[2] = static_cast<uint32_t>(result);
    ctx->r[3] = static_cast<uint32_t>(static_cast<uint64_t>(result) >> 32);
}

void sceIoLseek32(CpuContext* ctx) {
    OpenFile* file = idle_file(ctx, static_cast<int32_t>(ctx->r[4]));
    if (!file) return;
    ctx->r[2] = static_cast<uint32_t>(
        seek_file(ctx, *file, static_cast<int32_t>(ctx->r[5]), static_cast<int32_t>(ctx->r[6])));
}

uint32_t disc_error(const Location& location, std::optional<DiscImage::Entry>& entry) {
    try { entry = g_disc->find(location.inside); }
    catch (const std::runtime_error&) { return SCE_ERRNO_EIO; }
    return entry ? 0u : SCE_ERRNO_ENOENT;
}

void sceIoGetstat(CpuContext* ctx) {
    if (call_added_drive(ctx, DriveFunction::GetStat, ctx->r[5])) return;
    Location location;
    if (!locate_argument(ctx, ctx->r[4], location)) return;
    device_wait(ctx);
    StatBytes stat;
    // The memory stick's driver leaves the private words alone.
    size_t written = 64;
    if (location.kind == Location::Kind::Host) {
        if (location.is_root() && location.device == "ms0") { ctx->r[2] = SCE_ERRNO_EINVAL; return; }
        if (!(location.device == "ms0" ? stick_stat : file_stat)(location.host, stat)) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    } else if (location.kind == Location::Kind::Disc) {
        std::optional<DiscImage::Entry> entry;
        if (const uint32_t error = disc_error(location, entry)) { ctx->r[2] = error; return; }
        disc_stat(*entry, stat);
        written = 68;
    } else {
        ctx->r[2] = SCE_KERNEL_ERROR_UNSUP;
        return;
    }
    try { ctx->mem->write_block(ctx->r[5], stat.data(), written); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    ctx->r[2] = 0;
}

void sceIoRemove(CpuContext* ctx) {
    if (call_added_drive(ctx, DriveFunction::Remove)) return;
    Location location;
    if (!locate_writable(ctx, ctx->r[4], location)) return;
    device_wait(ctx);
    std::error_code ec;
    const auto status = fs::status(location.host, ec);
    if (!fs::exists(status)) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    if (fs::is_directory(status) || is_open(location.host)) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
    const bool removed = fs::remove(location.host, ec);
    ctx->r[2] = ec ? io_error(ec) : (removed ? 0u : SCE_ERRNO_ENOENT);
}

void sceIoMkdir(CpuContext* ctx) {
    if (call_added_drive(ctx, DriveFunction::MakeFolder, ctx->r[5])) return;
    Location location;
    if (!locate_writable(ctx, ctx->r[4], location)) return;
    device_wait(ctx);
    if (location.is_root()) { ctx->r[2] = SCE_ERRNO_EINVAL; return; }
    std::error_code ec;
    if (fs::exists(location.host, ec)) { ctx->r[2] = SCE_ERRNO_EEXIST; return; }
    const bool created = fs::create_directory(location.host, ec);
    ctx->r[2] = ec ? io_error(ec) : (created ? 0u : SCE_ERRNO_EEXIST);
}

void sceIoRmdir(CpuContext* ctx) {
    if (call_added_drive(ctx, DriveFunction::RemoveFolder)) return;
    Location location;
    if (!locate_writable(ctx, ctx->r[4], location)) return;
    device_wait(ctx);
    std::error_code ec;
    const auto status = fs::status(location.host, ec);
    if (!fs::exists(status)) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    if (!fs::is_directory(status) || location.is_root() || !fs::is_empty(location.host, ec) || ec) {
        ctx->r[2] = SCE_ERRNO_EACCES;
        return;
    }
    const bool removed = fs::remove(location.host, ec);
    ctx->r[2] = ec ? io_error(ec) : (removed ? 0u : SCE_ERRNO_ENOENT);
}

uint32_t move_file(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (!fs::exists(from, ec)) return SCE_ERRNO_ENOENT;
    if (fs::exists(to, ec)) return SCE_ERRNO_EEXIST;
    if (is_open(from)) return SCE_ERRNO_EACCES;
    fs::rename(from, to, ec);
    return ec ? io_error(ec) : 0u;
}

/// Gives a file a new name in its directory. Any directory in the new name is ignored.
void sceIoRename(CpuContext* ctx) {
    Location from, to;
    std::string new_name;
    if (!read_guest_path(ctx, ctx->r[5], new_name)) return;
    if (new_name.find(':') == std::string::npos) { // the drive gets the new name as it is written
        if (call_added_drive(ctx, DriveFunction::Rename, ctx->r[5])) return;
    } else if (locate(new_name, to) == 0u && to.kind == Location::Kind::Added) {
        if (!locate_argument(ctx, ctx->r[4], from)) return;
        if (from.device != to.device) ctx->r[2] = SCE_KERNEL_ERROR_XDEV;
        else call_added_drive(ctx, DriveFunction::Rename, ctx->r[5]);
        return;
    }
    if (!locate_writable(ctx, ctx->r[4], from) || !locate_writable(ctx, ctx->r[5], to)) return;
    if (from.is_root() || to.is_root()) { ctx->r[2] = SCE_ERRNO_EINVAL; return; }
    if (from.device != to.device) { ctx->r[2] = SCE_KERNEL_ERROR_XDEV; return; }
    device_wait(ctx);
    const bool wildcard = (from.inside + to.inside).find_first_of("*?") != std::string::npos;
    ctx->r[2] = wildcard ? SCE_ERRNO_EINVAL : move_file(from.host, from.host.parent_path() / to.host.filename());
}

struct OpenDir {
    struct Entry {
        std::string name, short_name; // only the memory stick has short names
        StatBytes stat{};
    };
    std::vector<Entry> entries;
    size_t cursor = 0;
    std::shared_ptr<added_drives::Handle> added;
};
int32_t g_next_dfd = 1;
std::unordered_map<int32_t, OpenDir> g_dirs;

uint32_t list_directory(const Location& location, OpenDir& dir) {
    StatBytes stat;
    if (location.kind == Location::Kind::Disc) {
        std::optional<DiscImage::Entry> entry;
        if (const uint32_t error = disc_error(location, entry)) return error;
        if (!entry->is_directory) return SCE_ERRNO_ENOTDIR;
        try {
            for (const auto& child : g_disc->list(*entry)) {
                disc_stat(child, stat);
                dir.entries.push_back({child.name, "", stat});
            }
        } catch (const std::runtime_error&) {
            return SCE_ERRNO_EIO;
        }
        return 0;
    }
    if (location.kind != Location::Kind::Host) return SCE_KERNEL_ERROR_UNSUP;
    std::error_code ec;
    const bool memory_stick = location.device == "ms0";
    const auto add = [&](const std::string& name, const std::string& short_name, const fs::path& path) {
        if ((memory_stick ? stick_stat : file_stat)(path, stat)) dir.entries.push_back({name, memory_stick ? short_name : "", stat});
    };
    if (location.is_root() && !fs::exists(location.host, ec)) return 0; // nothing stored there
    if (!fs::is_directory(location.host, ec)) return ec ? io_error(ec) : SCE_ERRNO_ENOTDIR;
    if (!location.is_root() && location.device != "disc0") {
        add(".", ".", location.host);
        add("..", "..", location.host.parent_path());
    }
    for (const auto& entry : named_entries(location.host, ec)) add(entry.name, entry.short_name, entry.path);
    return ec ? io_error(ec) : 0u;
}

/// Writes both names of a file to the block that the program's d_private points to.
void put_private_names(CpuContext* ctx, uint32_t block, const OpenDir::Entry& entry) {
    if (block == 0 || entry.short_name.empty()) return;
    // From SDK 3.08 the block starts with its size and has more room for the short name.
    const bool sized = compiled_sdk_version() >= 0x03080000u;
    const uint32_t first = block + (sized ? 4u : 0u);
    try {
        ctx->mem->write_block(first, entry.short_name.c_str(), entry.short_name.size() + 1);
        ctx->mem->write_block(first + (sized ? 16u : 13u), entry.name.c_str(), entry.name.size() + 1);
    } catch (const MemoryAccessError&) {
        // Many programs leave the pointer uninitialised.
    }
}

void sceIoDopen(CpuContext* ctx) {
    Location location;
    if (!locate_argument(ctx, ctx->r[4], location)) return;
    OpenDir dir;
    if (location.kind == Location::Kind::Added) {
        constexpr uint32_t kFolder = 0x01000008u;
        dir.added = std::make_shared<added_drives::Handle>(ctx, location.drive, added_drives::number_of(location.device), kFolder);
        const int64_t result = dir.added->call_with_path(ctx, DriveFunction::OpenFolder, location.inside);
        if (result < 0) { ctx->r[2] = static_cast<uint32_t>(result); return; }
    } else if (const uint32_t error = list_directory(location, dir)) {
        ctx->r[2] = error;
        return;
    }
    const int32_t dfd = g_next_dfd++;
    g_dirs[dfd] = std::move(dir);
    ctx->r[2] = static_cast<uint32_t>(dfd);
}

void sceIoDread(CpuContext* ctx) {
    const auto it = g_dirs.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_dirs.end()) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (const auto added = it->second.added) {
        ctx->r[2] = static_cast<uint32_t>(added->call(ctx, DriveFunction::ReadFolder, {ctx->r[5]}));
        return;
    }
    uint8_t* dest;
    try { dest = ctx->mem->host_ptr(ctx->r[5], 344); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    OpenDir& dir = it->second;
    std::memset(dest + 88, 0, 256);
    if (dir.cursor >= dir.entries.size()) { ctx->r[2] = 0; return; }
    const auto& entry = dir.entries[dir.cursor++];
    std::memcpy(dest, entry.stat.data(), entry.stat.size());
    std::memcpy(dest + 88, entry.name.data(), std::min<size_t>(entry.name.size(), 255));
    put_private_names(ctx, ctx->mem->read_u32(ctx->r[5] + 344), entry);
    ctx->r[2] = 1;
}

void sceIoDclose(CpuContext* ctx) {
    if (const auto it = g_dirs.find(static_cast<int32_t>(ctx->r[4])); it != g_dirs.end() && it->second.added) {
        const auto added = it->second.added;
        const int64_t result = added->call(ctx, DriveFunction::CloseFolder);
        if (result < 0) { ctx->r[2] = static_cast<uint32_t>(result); return; }
    }
    ctx->r[2] = g_dirs.erase(static_cast<int32_t>(ctx->r[4])) ? 0u : SCE_KERNEL_ERROR_BADF;
}

std::string folder_text(const Location& location) {
    return location.device + (location.inside.starts_with('/') ? ":" : ":/") + location.inside;
}

/// Only remembers the directory: whether it exists shows when it is used.
void sceIoChdir(CpuContext* ctx) {
    std::string guest_path;
    Location location;
    ctx->r[2] = 0;
    if (!read_guest_path(ctx, ctx->r[4], guest_path)) {
        if (ctx->r[2] == SCE_ERRNO_ENOENT) ctx->r[2] = 0; // an empty path changes nothing
        return;
    }
    if (const uint32_t error = locate(guest_path, location)) { ctx->r[2] = error; return; }
    g_thread_folders[current_thread_id()] = folder_text(location);
}

/// "ms0" of "ms0:", or nothing without a colon.
std::optional<std::string> drive_name(const std::string& text) {
    const size_t start = text.find_first_not_of(' '), colon = text.find(':');
    if (colon == std::string::npos || colon - start >= 31u) return std::nullopt;
    return plain_device_name(text.substr(start, colon - start));
}

/// sceIoAssign(name, block device, file system, mode, …) gives a device one more name (uOFW iofilemgr.c). Programs take
/// a name away first, for example to open the flash for writing. What is on the block device is not looked at here.
void sceIoAssign(CpuContext* ctx) {
    ctx->r[2] = SCE_KERNEL_ERROR_NODEV;
    std::string written, block, system;
    try {
        if (ctx->r[4] == 0u || (ctx->r[5] == 0u && ctx->r[6] != 0u)) return;
        written = ctx->mem->read_cstr(ctx->r[4]);
        if (ctx->r[5]) block = ctx->mem->read_cstr(ctx->r[5]);
        if (ctx->r[6]) system = ctx->mem->read_cstr(ctx->r[6]);
    } catch (const MemoryAccessError&) {
        ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_ADDR;
        return;
    }
    const auto name = drive_name(written), below = drive_name(block);
    if (!name) return;
    if (g_drive_names.contains(*name)) { ctx->r[2] = SCE_KERNEL_ERROR_ALIAS_USED; return; }
    auto device = system.empty() ? below : drive_name(system);
    if (!below || !device) return;
    if (const auto given = g_drive_names.find(*device); given != g_drive_names.end()) device = given->second;
    if (!find_device(*device)) return;
    // The system's own names only go to file systems on the right memory.
    const bool on_flash = name->size() == 6u && name->starts_with("flash"), on_stick = *name == "ms0";
    if (first_drive_names().contains(*name) && system.empty()) return;
    if ((on_flash && !below->starts_with("lflash")) || (on_stick && !below->starts_with("msstor"))) return;
    g_drive_names[*name] = *device;
    ctx->r[2] = 0;
}

/// sceIoUnassign(name)
void sceIoUnassign(CpuContext* ctx) {
    ctx->r[2] = SCE_KERNEL_ERROR_NODEV;
    if (ctx->r[4] == 0u) return;
    try {
        const auto name = drive_name(ctx->mem->read_cstr(ctx->r[4]));
        if (name && g_drive_names.erase(*name) != 0u) ctx->r[2] = 0;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_ADDR;
    }
}

/// Body of the thread that carries out an operation.
void run_operation(CpuContext* ctx) {
    const auto it = g_operations.find(ctx->r[4]);
    if (it != g_operations.end()) {
        const auto operation = it->second;
        g_operations.erase(it);
        operation->started = true;
        guest_delay_us(ctx, operation->duration_us);
        operation->result = operation->work(ctx);
        operation->done = true;
        const OpenFile* file = find_file(operation->fd);
        const uint32_t callback = file ? file->callback : 0u;
        const uint32_t argument = file ? file->callback_argument : 0u;
        if (!operation->closes) notify_kernel_callback(callback, argument);
        change_kernel_flag(ctx, operation->flag, 1u);
        if (operation->closes) notify_kernel_callback(callback, argument);
    }
    exit_kernel_thread(ctx);
}

/// Starts an operation on an open file. The result stays until the program collects it.
void start_operation(CpuContext* ctx, int32_t fd, uint64_t duration, std::function<int64_t(CpuContext*)> work,
                     bool closes = false) {
    OpenFile& file = *find_file(fd);
    auto operation = std::make_shared<AsyncOperation>();
    operation->work = std::move(work);
    operation->duration_us = duration;
    operation->fd = fd;
    operation->closes = closes;
    file.operation = operation;
    ctx->r[2] = 0;
    if (!guest_runtime_active()) {
        operation->result = operation->work(ctx);
        operation->done = true;
        ctx->r[2] = 0;
        return;
    }
    operation->flag = create_kernel_flag("SceIoAsync", 0u);
    const int32_t caller = current_thread_priority();
    if (file.first_priority == 0) file.first_priority = caller;
    int32_t priority = file.async_priority != -1 ? file.async_priority : g_default_async_priority;
    if (priority == -1) priority = strict_async() ? caller : file.first_priority;
    static uint32_t next = 0;
    g_operations[++next] = operation;
    start_kernel_thread(ctx, "SceIoAsync", &run_operation, next, priority);
}

/// Gives the result of a file's operation to the program and waits for it if asked to.
void collect_async(CpuContext* ctx, uint32_t addr, bool wait, bool callbacks) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (find_file(fd) && in_handler(ctx)) return; // a wrong file counts first (intr/waits of pspautotests)
    if (buffer_error(ctx, addr, 8)) { ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_ADDR; return; }
    OpenFile* file = find_file(fd);
    if (!file) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    const auto operation = file->operation;
    if (!operation) { ctx->r[2] = SCE_KERNEL_ERROR_NOASYNC; return; }
    if (!operation->done && !wait) { ctx->r[2] = 1; return; }
    if (guest_runtime_active() && (!operation->done || (callbacks && guest_wait_error() == 0))) {
        if (const uint32_t error = wait_kernel_flag(ctx, operation->flag, 1u, 0u, callbacks)) {
            ctx->r[2] = error;
            return;
        }
    }
    const uint64_t value = static_cast<uint64_t>(operation->result);
    ctx->mem->write_u32(addr, static_cast<uint32_t>(value));
    ctx->mem->write_u32(addr + 4u, static_cast<uint32_t>(value >> 32));
    file = find_file(fd);
    if (file && file->operation == operation) {
        file->operation.reset();
        if (operation->closes) g_files.erase(fd);
        if (operation->flag) delete_kernel_flag(ctx, operation->flag);
    } else if (!file) {
        ctx->r[2] = SCE_KERNEL_ERROR_UNKNOWN_SEMID; // closed meanwhile
        return;
    }
    ctx->r[2] = 0;
}

void sceIoPollAsync(CpuContext* ctx) { collect_async(ctx, ctx->r[5], false, false); }
void sceIoWaitAsync(CpuContext* ctx) { collect_async(ctx, ctx->r[5], true, false); }
void sceIoWaitAsyncCB(CpuContext* ctx) { collect_async(ctx, ctx->r[5], true, true); }
// sceIoGetAsyncStat(file, poll, result)
void sceIoGetAsyncStat(CpuContext* ctx) { collect_async(ctx, ctx->r[6], ctx->r[5] == 0, false); }

void sceIoChangeAsyncPriority(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]), priority = static_cast<int32_t>(ctx->r[5]);
    OpenFile* file = find_file(fd);
    if (fd != -1 && !file) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    const bool kernel = sysmem::called_from_kernel(ctx);
    if (priority != -1 && (priority < (kernel ? 1 : 8) || priority > (kernel ? 126 : 119))) {
        ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_PRIORITY;
        return;
    }
    if (fd == -1) {
        g_default_async_priority = priority;
    } else {
        file->async_priority = priority;
        if (priority == -1) file->first_priority = current_thread_priority();
    }
    ctx->r[2] = 0;
}

void sceIoOpenAsync(CpuContext* ctx) {
    std::string guest_path;
    Location location;
    if (in_handler(ctx) || !read_guest_path(ctx, ctx->r[4], guest_path)) return;
    const uint32_t error = locate(guest_path, location);
    if (error == SCE_KERNEL_ERROR_NODEV) { ctx->r[2] = error; return; }
    const int32_t fd = available_fd();
    if (fd < 0) { ctx->r[2] = SCE_KERNEL_ERROR_MFILE; return; }
    const int32_t flags = static_cast<int32_t>(ctx->r[5]);
    const uint32_t mode = ctx->r[6];
    g_files[fd] = std::make_unique<OpenFile>();
    start_operation(ctx, fd, device_time(0), [=](CpuContext* worker) -> int64_t {
        OpenFile* file = find_file(fd);
        if (!file) return as_result(SCE_KERNEL_ERROR_BADF);
        const uint32_t result = error ? error : open_location(worker, location, flags, mode, *file);
        if (result) file->operation->closes = true;
        return result ? as_result(result) : fd;
    });
    ctx->r[2] = static_cast<uint32_t>(fd);
}

void transfer_async(CpuContext* ctx, bool write) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const uint32_t addr = ctx->r[5], size = ctx->r[6];
    const OpenFile* file = in_handler(ctx) ? nullptr : idle_file(ctx, fd);
    if (!file) return;
    if (!(write ? file->writable : file->readable)) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (const uint32_t error = buffer_error(ctx, addr, size)) { ctx->r[2] = error; return; }
    const uint64_t bytes = file->kind == OpenFile::Kind::Sectors ? uint64_t{size} * DiscImage::kSectorSize : size;
    start_operation(ctx, fd, device_time(bytes), [=](CpuContext* worker) -> int64_t {
        OpenFile* open = find_file(fd);
        if (!open) return as_result(SCE_KERNEL_ERROR_BADF);
        return write ? write_file(worker, *open, addr, size) : read_file(worker, *open, addr, size);
    });
}
void sceIoReadAsync(CpuContext* ctx) { transfer_async(ctx, false); }
void sceIoWriteAsync(CpuContext* ctx) { transfer_async(ctx, true); }

void seek_async(CpuContext* ctx, int64_t offset, int32_t whence) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (in_handler(ctx) || !idle_file(ctx, fd)) return;
    start_operation(ctx, fd, device_time(0), [=](CpuContext* worker) -> int64_t {
        OpenFile* file = find_file(fd);
        return file ? seek_file(worker, *file, offset, whence) : as_result(SCE_KERNEL_ERROR_BADF);
    });
}
void sceIoLseekAsync(CpuContext* ctx) { seek_async(ctx, offset_argument(ctx), static_cast<int32_t>(ctx->r[8])); }
void sceIoLseek32Async(CpuContext* ctx) {
    seek_async(ctx, static_cast<int32_t>(ctx->r[5]), static_cast<int32_t>(ctx->r[6]));
}

void sceIoCloseAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (in_handler(ctx) || !idle_file(ctx, fd)) return;
    start_operation(ctx, fd, device_time(0), [fd](CpuContext* worker) -> int64_t {
        const OpenFile* file = find_file(fd);
        const auto added = file ? file->added : nullptr;
        return added ? added->call(worker, DriveFunction::Close) : 0;
    }, true);
}

void put_output(CpuContext* ctx, uint32_t addr, uint32_t value) { ctx->mem->write_u32(addr, value); }

struct ControlArguments {
    uint32_t command = 0, in = 0, in_size = 0, out = 0, out_size = 0;
};

// Commands of files on the disc. Numbers and layouts are the ones public homebrew uses.
int64_t control_file(CpuContext* ctx, int32_t fd, const ControlArguments& a) {
    OpenFile* file = find_file(fd);
    if (!file) return as_result(SCE_KERNEL_ERROR_BADF);
    if (const auto added = file->added) {
        return added->call(ctx, DriveFunction::Control, {a.command, a.in, a.in_size, a.out, a.out_size});
    }
    const auto output = [&](uint32_t value) {
        if (a.out == 0 || a.out_size < 4u) return as_result(SCE_ERRNO_EINVAL);
        put_output(ctx, a.out, value);
        return int64_t{0};
    };
    if (file->kind == OpenFile::Kind::Storage) {
        constexpr uint32_t kErrBadSize = 0x80220183u;
        constexpr uint32_t kIsInserted = 0x02125008u, kIsProtected = 0x02125009u;
        if (a.command != kIsInserted && a.command != kIsProtected) return as_result(SCE_KERNEL_ERROR_UNSUP);
        return a.out_size < 4u ? as_result(kErrBadSize) : output(a.command == kIsInserted ? 1u : 0u);
    }
    // Not described anywhere: the firmware's settings store sends it to its file on flash1: between
    // the last write and closing it, and gives up when it fails. Taken as "write it out now".
    constexpr uint32_t kWriteOut = 0x5001u;
    if (file->in_flash && a.command == kWriteOut) {
        if (file->writable) file->stream.flush();
        return file->stream.fail() ? as_result(SCE_ERRNO_EIO) : 0;
    }
    if (file->kind != OpenFile::Kind::Disc && file->kind != OpenFile::Kind::Sectors) {
        return as_result(SCE_KERNEL_ERROR_UNSUP);
    }
    struct SeekArguments {
        int64_t offset = 0;
        uint32_t reserved = 0, whence = 0;
    };
    const auto seek = [&]() -> int64_t {
        SeekArguments seek_to;
        // Games give 4 as the size, and the whole structure is read all the same (PPSSPP). Unlike with sceIoLseek
        // the end of the file is the limit.
        constexpr uint32_t kErrBadSectorPlace = 0x8001B003u;
        if (a.in_size < 4u || buffer_error(ctx, a.in, sizeof seek_to)) return as_result(SCE_ERRNO_EINVAL);
        ctx->mem->read_block(a.in, &seek_to, sizeof seek_to);
        const int64_t before = file->position;
        const int64_t result = seek_file(ctx, *file, seek_to.offset, static_cast<int32_t>(seek_to.whence));
        if (result >= 0 && static_cast<uint64_t>(result) <= file->size) return 0;
        file->position = before;
        return as_result(a.command == 0x01F100A6u ? kErrBadSectorPlace : SCE_ERRNO_EIO);
    };
    const auto read = [&](uint32_t unit) -> int64_t {
        if (a.in == 0 || a.in_size < 4u) return as_result(SCE_ERRNO_EINVAL);
        const uint32_t count = ctx->mem->read_u32(a.in);
        if (count > a.out_size) return as_result(SCE_ERRNO_EINVAL);
        if (const uint32_t error = buffer_error(ctx, a.out, count * unit)) return as_result(error);
        return read_file(ctx, *file, a.out, count);
    };
    switch (a.command) {
    case 0x01020001u: // the sector that describes the disc
        if (a.out_size < DiscImage::kSectorSize || buffer_error(ctx, a.out, DiscImage::kSectorSize)) {
            return as_result(SCE_ERRNO_EINVAL);
        }
        g_disc->read(16ull * DiscImage::kSectorSize, ctx->mem->host_ptr(a.out, DiscImage::kSectorSize),
                     DiscImage::kSectorSize);
        return 0;
    case 0x01020002u: { // the table of the folders, whose sector is in the one above
        constexpr uint64_t kTablePlace = 16ull * DiscImage::kSectorSize + 140u;
        if (a.out_size > DiscImage::kSectorSize || buffer_error(ctx, a.out, a.out_size)) return as_result(SCE_ERRNO_EINVAL);
        uint8_t place[4] = {};
        g_disc->read(kTablePlace, place, sizeof place);
        const uint64_t sector = place[0] | (place[1] << 8) | (place[2] << 16) | (uint64_t{place[3]} << 24);
        if (sector >= g_disc->sector_count()) return as_result(SCE_ERRNO_EIO);
        g_disc->read(sector * DiscImage::kSectorSize, ctx->mem->host_ptr(a.out, a.out_size), a.out_size);
        return 0;
    }
    case 0x0101000Au: // read ahead this many bytes: everything is as fast without it
        return a.in == 0 || a.in_size < 4u ? as_result(SCE_ERRNO_EINVAL) : 0;
    case 0x01020003u: return output(DiscImage::kSectorSize);
    case 0x01020004u: // position in the file
    case 0x01D20001u: // position on the disc in sectors
        return output(static_cast<uint32_t>(file->position));
    case 0x01020006u: return output(file->first_sector);
    case 0x01020007u:
        if (a.out == 0 || a.out_size < 8u) return as_result(SCE_ERRNO_EINVAL);
        put_output(ctx, a.out, static_cast<uint32_t>(file->size));
        put_output(ctx, a.out + 4u, static_cast<uint32_t>(file->size >> 32));
        return 0;
    case 0x01010005u:
    case 0x01F100A6u: return seek();
    case 0x01030008u: return read(1u);
    case 0x01F30003u: return read(file->kind == OpenFile::Kind::Sectors ? DiscImage::kSectorSize : 1u);
    default: return as_result(SCE_KERNEL_ERROR_UNSUP);
    }
}

ControlArguments control_arguments(const CpuContext* ctx) {
    return {ctx->r[5], ctx->r[6], ctx->r[7], ctx->r[8], ctx->r[9]};
}

void sceIoIoctl(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (!idle_file(ctx, fd)) return;
    ctx->r[2] = static_cast<uint32_t>(control_file(ctx, fd, control_arguments(ctx)));
}

void sceIoIoctlAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const ControlArguments arguments = control_arguments(ctx);
    if (in_handler(ctx) || !idle_file(ctx, fd)) return;
    start_operation(ctx, fd, device_time(arguments.out_size),
                    [=](CpuContext* worker) { return control_file(worker, fd, arguments); });
}

/// Moves a file or directory: {old name, new name}, both without the device.
uint32_t move_command(CpuContext* ctx, const ControlArguments& a) {
    if (a.in == 0 || a.in_size != 8u) return SCE_ERRNO_EINVAL;
    const uint32_t names[2] = {ctx->mem->read_u32(a.in), ctx->mem->read_u32(a.in + 4u)};
    Location places[2];
    for (int i = 0; i < 2; ++i) {
        if (names[i] == 0) return SCE_ERRNO_EINVAL;
        const std::string name = ctx->mem->read_cstr(names[i]);
        if (name.find(':') != std::string::npos) return SCE_ERRNO_EINVAL;
        if (const uint32_t error = locate("ms0:/" + name, places[i])) return error;
        if (places[i].is_root()) return SCE_ERRNO_EINVAL;
    }
    return move_file(places[0].host, places[1].host);
}

/// Writes the size of the memory stick to the structure the argument points to.
uint32_t free_space_command(CpuContext* ctx, const ControlArguments& a) {
    if (a.in == 0 || a.in_size < 4u) return SCE_ERRNO_EINVAL;
    const uint32_t out = ctx->mem->read_u32(a.in);
    if (buffer_error(ctx, out, 20)) return SCE_ERRNO_EINVAL;
    constexpr uint32_t kSector = 512, kSectorsPerCluster = 64;
    constexpr uint64_t kCluster = uint64_t{kSector} * kSectorsPerCluster;
    constexpr uint64_t kLargest = 0x80000000ull; // programs count bytes in 32 bits
    std::error_code ec;
    const auto space = fs::space(vfs_system_folder() / "ms0", ec);
    const uint64_t available = ec ? 0u : std::min<uint64_t>(space.available, kLargest - kCluster);
    const uint32_t free = static_cast<uint32_t>(available / kCluster);
    put_output(ctx, out, static_cast<uint32_t>(kLargest / kCluster));
    put_output(ctx, out + 4u, free);
    put_output(ctx, out + 8u, free);
    put_output(ctx, out + 12u, kSector);
    put_output(ctx, out + 16u, kSectorsPerCluster);
    return 0;
}

/// Tells a callback when the stick comes or goes, which it hears at once for the one that is there. Up to 32 of them.
uint32_t add_stick_callback(CpuContext* ctx, std::vector<uint32_t>& callbacks, const ControlArguments& a, uint32_t state) {
    constexpr size_t kMost = 32;
    const uint32_t callback = ctx->mem->read_u32(a.in);
    if (callbacks.size() >= kMost || !kernel_callback_exists(callback)) return SCE_ERRNO_EINVAL;
    callbacks.push_back(callback);
    if (state != 0) notify_kernel_callback(callback, state);
    return 0;
}

uint32_t remove_stick_callback(CpuContext* ctx, std::vector<uint32_t>& callbacks, const ControlArguments& a) {
    const auto it = std::find(callbacks.begin(), callbacks.end(), ctx->mem->read_u32(a.in));
    if (it == callbacks.end()) return SCE_ERRNO_EINVAL;
    callbacks.erase(it);
    return 0;
}

/// The stick's driver (mscmhc0:) and its file system (fatms0:, ms0:). Behaviour from the recordings io/fatmsdevctl and
/// io/xmbdevctl, and from PPSSPP. The two have different errors for a wrong argument.
uint32_t memory_stick_command(CpuContext* ctx, const std::string& device, const ControlArguments& a) {
    constexpr uint32_t kErrBadArgument = 0x80220081u, kInserted = 1u;
    const bool has_word = a.in_size >= 4u && buffer_error(ctx, a.in, 4) == 0;
    const auto output = [&](uint32_t value, uint32_t error) {
        if (a.out_size < 4u || buffer_error(ctx, a.out, 4)) return error;
        put_output(ctx, a.out, value);
        return 0u;
    };
    switch (a.command) {
    case 0x02015804u: // tell a callback when the stick is inserted or removed
        return has_word && a.out == 0 ? add_stick_callback(ctx, g_stick.driver_callbacks, a, kInserted) : kErrBadArgument;
    case 0x02415821u: // the same for the file system
        return has_word ? add_stick_callback(ctx, g_stick.folder_callbacks, a, g_stick.assigned) : SCE_ERRNO_EINVAL;
    case 0x02015805u: return has_word ? remove_stick_callback(ctx, g_stick.driver_callbacks, a) : kErrBadArgument;
    case 0x02415822u: return has_word ? remove_stick_callback(ctx, g_stick.folder_callbacks, a) : SCE_ERRNO_EINVAL;
    case 0x02025801u: { constexpr uint32_t kDriverReady = 4; return output(kDriverReady, kErrBadArgument); }
    case 0x02025806u: return output(kInserted, kErrBadArgument);
    case 0x02415823u: // whether the file system is in use
        if (!has_word) return SCE_ERRNO_EINVAL;
        g_stick.assigned = ctx->mem->read_u32(a.in);
        return 0;
    case 0x02425823u: // this one does not look at the size
        if (a.out + a.out_size >= 0x80000000u || a.out + a.out_size < a.out) return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
        if (buffer_error(ctx, a.out, 4)) return SCE_ERRNO_EINVAL;
        put_output(ctx, a.out, g_stick.assigned);
        return 0;
    case 0x02425824u: { constexpr uint32_t kWritable = 0; return output(kWritable, SCE_ERRNO_EINVAL); }
    case 0x0201580Bu: { // four values that the driver keeps, and which of them to change
        if (a.in_size < 20u || buffer_error(ctx, a.in, 20)) return kErrBadArgument;
        const uint32_t which = ctx->mem->read_u32(a.in + 16u);
        for (uint32_t i = 0; i < 4; ++i) {
            if ((which >> 31) != 0 || ((which >> i) & 1u) != 0) g_stick.counters[i] = ctx->mem->read_u32(a.in + i * 4u);
        }
        return 0;
    }
    case 0x0202580Au:
        if (!device.starts_with("mscmhc")) return SCE_KERNEL_ERROR_UNSUP;
        if (a.out_size < 16u || buffer_error(ctx, a.out, 16)) return kErrBadArgument;
        ctx->mem->write_block(a.out, g_stick.counters.data(), 16);
        return 0;
    case 0x02405852u: // a value that the driver keeps
    case 0x02405853u: // and gives back in the argument
        if (!device.starts_with("fatmsoem")) return SCE_KERNEL_ERROR_UNSUP;
        if (!has_word) return SCE_ERRNO_EINVAL;
        if (a.command == 0x02405852u) g_stick.oem_value = ctx->mem->read_u32(a.in);
        else put_output(ctx, a.in, g_stick.oem_value);
        return 0;
    case 0x02425818u: return free_space_command(ctx, a);
    case 0x02415830u: return move_command(ctx, a);
    case 0x02425856u: return a.in == 0 || a.in_size != 4u ? SCE_ERRNO_EINVAL : 0u; // characters of short names: unused here
    case 0x0240D81Eu:
    case 0x0241D813u: return SCE_KERNEL_ERROR_PRIV_REQUIRED;
    default: return SCE_KERNEL_ERROR_UNSUP;
    }
}

/// Without a disc it is a game's: programs were always told so.
uint32_t disc_type() {
    const auto has_folder = [](const char* name) {
        Location location;
        if (locate(std::string("disc0:/") + name, location) != 0) return false;
        if (location.kind == Location::Kind::Disc) {
            std::optional<DiscImage::Entry> entry;
            return disc_error(location, entry) == 0 && entry->is_directory;
        }
        std::error_code ec;
        return location.kind == Location::Kind::Host && fs::is_directory(location.host, ec);
    };
    constexpr uint32_t kGame = 0x10, kVideo = 0x20, kMusic = 0x40;
    const uint32_t type = (has_folder("PSP_GAME") ? kGame : 0u) | (has_folder("UMD_VIDEO") ? kVideo : 0u) | (has_folder("UMD_AUDIO") ? kMusic : 0u);
    return type != 0 ? type : kGame;
}

uint32_t disc_command(CpuContext* ctx, const ControlArguments& a) {
    const auto output = [&](uint32_t offset, uint32_t value) {
        if (a.out == 0 || a.out_size < offset + 4u) return SCE_ERRNO_EINVAL;
        put_output(ctx, a.out + offset, value);
        return 0u;
    };
    const bool has_word = a.in != 0 && a.in_size >= 4u;
    switch (a.command) {
    case 0x01E18030u: return a.in_size >= 16u ? 1u : SCE_ERRNO_EINVAL; // whether the region fits: always
    case 0x01F20001u: return output(4, disc_type());
    case 0x01F20002u: // last sector
        return g_disc ? output(0, g_disc->sector_count() - 1u) : SCE_KERNEL_ERROR_UNSUP;
    case 0x01F20003u: // the same, for a layer that the argument names
        if (!has_word) return SCE_ERRNO_EINVAL;
        return g_disc ? output(0, g_disc->sector_count() - 1u) : SCE_KERNEL_ERROR_UNSUP;
    // Reading ahead. Files are read at once here, so a request is over as soon as it is made.
    case 0x01F100A3u:                                                     // seek
    case 0x01F100A4u: return has_word ? 0u : SCE_ERRNO_EINVAL;            // read ahead
    case 0x01F300A5u: return has_word ? output(0, 1u) : SCE_ERRNO_EINVAL; // and give an id for the request
    case 0x01F300A7u:                                                     // wait for that request, ask for it, cancel it
    case 0x01F300A8u:
    case 0x01F300A9u: return has_word ? 0u : SCE_ERRNO_EINVAL;
    default: return SCE_KERNEL_ERROR_UNSUP;
    }
}

/// Test programs print through command 2 of the "emulator:" device. The output is kept
/// only when ANYPSP_TEST_OUTPUT names a file, as tools/run_pspautotests.py does.
void sceIoDevctl(CpuContext* ctx) {
    std::string name;
    if (!read_guest_path(ctx, ctx->r[4], name)) return;
    const ControlArguments arguments = control_arguments(ctx);
    if (name.find("emulator:") != std::string::npos) {
        const char* path = std::getenv("ANYPSP_TEST_OUTPUT");
        if (path != nullptr && arguments.command == 2u && arguments.in_size != 0u) {
            std::ofstream out(path, std::ios::binary | std::ios::app);
            out.write(reinterpret_cast<const char*>(ctx->mem->host_ptr(arguments.in, arguments.in_size)),
                      arguments.in_size);
        }
        ctx->r[2] = 0;
        return;
    }
    const size_t colon = name.find(':');
    const std::string device = plain_device_name(name.substr(0, colon));
    if (const auto drive = added_drives::find(device)) {
        const added_drives::Handle handle(ctx, drive, added_drives::number_of(device), 0x01000000u);
        const std::string path = colon == std::string::npos ? "" : name.substr(colon + 1);
        ctx->r[2] = static_cast<uint32_t>(
            handle.call_with_path(ctx, DriveFunction::DeviceControl, path,
                                  {arguments.command, arguments.in, arguments.in_size, arguments.out, arguments.out_size}));
        return;
    }
    if (device.starts_with("flash")) { // flashfat1: is the drive below flash1:
        constexpr uint32_t kFlush = 0x5802u;
        ctx->r[2] = arguments.command == kFlush ? 0u : SCE_KERNEL_ERROR_UNSUP;
    } else if (device.starts_with("msstor")) {
        constexpr uint32_t kDeviceType = 0x02125802u, kMemoryStick = 0x40u, kErrBadCommand = 0x80220183u;
        const bool valid = arguments.command == kDeviceType && arguments.out != 0 && arguments.out_size >= 4u;
        if (valid) put_output(ctx, arguments.out, kMemoryStick);
        ctx->r[2] = valid ? 0u : kErrBadCommand;
    } else if (device == "ms0" || device.starts_with("fatms") || device.starts_with("mscmhc")) {
        ctx->r[2] = memory_stick_command(ctx, device, arguments);
    } else if (device == "disc0" || device.starts_with("umd")) {
        ctx->r[2] = disc_command(ctx, arguments);
    } else {
        ctx->r[2] = find_device(device) ? SCE_KERNEL_ERROR_UNSUP : SCE_KERNEL_ERROR_NODEV;
    }
}
/// sceIoSync(device, number): command 0x100 of the device (uOFW iofilemgr.c). A drive of the program hears of it. For
/// the others nothing is left to do: every write has gone to the file already.
void sceIoSync(CpuContext* ctx) {
    std::string name;
    if (!read_guest_path(ctx, ctx->r[4], name)) return;
    const uint32_t number = ctx->r[5];
    const size_t colon = name.find(':');
    const std::string device = plain_device_name(name.substr(0, colon));
    const auto drive = added_drives::find(device);
    if (!drive) {
        ctx->r[2] = find_device(device) ? 0u : SCE_KERNEL_ERROR_NODEV;
        return;
    }
    constexpr uint32_t kSync = 0x100, kRoom = 16;
    ctx->r[29] -= kRoom;
    const uint32_t argument = ctx->r[29];
    ctx->mem->write_u32(argument, number);
    const added_drives::Handle handle(ctx, drive, added_drives::number_of(device), 0x01000000u);
    const auto result = handle.call_with_path(ctx, DriveFunction::DeviceControl, colon == std::string::npos ? "" : name.substr(colon + 1),
                                              {kSync, argument, 4u, 0u, 0u});
    ctx->r[29] += kRoom;
    ctx->r[2] = static_cast<uint32_t>(result);
}

struct FileTimestamp {
    int64_t seconds = 0;
    uint32_t micros = 0;
};

bool decode_timestamp(const uint8_t* p, FileTimestamp& result) {
    const auto u16 = [](const uint8_t* v) { return static_cast<unsigned>(v[0] | (v[1] << 8)); };
    const uint32_t us = static_cast<uint32_t>(p[12]) | (static_cast<uint32_t>(p[13]) << 8) |
                        (static_cast<uint32_t>(p[14]) << 16) | (static_cast<uint32_t>(p[15]) << 24);
    const unsigned y = u16(p), m = u16(p + 2), d = u16(p + 4);
    const unsigned h = u16(p + 6), min = u16(p + 8), sec = u16(p + 10);
    const std::chrono::year_month_day date{std::chrono::year(static_cast<int>(y)),
                                          std::chrono::month(m), std::chrono::day(d)};
    if (y < 1601 || y > 9999 || !date.ok() || h > 23 || min > 59 || sec > 59 || us >= 1000000) return false;
    result.seconds = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::sys_days(date).time_since_epoch()).count() + h * 3600 + min * 60 + sec;
    result.micros = us;
    return true;
}

#ifdef _WIN32
FILETIME to_filetime(const FileTimestamp& t) {
    const uint64_t ticks = static_cast<uint64_t>(t.seconds + 11644473600LL) * 10000000ULL + t.micros * 10ULL;
    return FILETIME{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
}
#endif

void sceIoChstat(CpuContext* ctx) {
    if (call_added_drive(ctx, DriveFunction::ChangeStat, ctx->r[5], ctx->r[6])) return;
    constexpr uint32_t mode = 1, attr = 2, size = 4, ctime = 8, atime = 16, mtime = 32, private_data = 64;
    Location location;
    if (!locate_writable(ctx, ctx->r[4], location)) return;
    const fs::path& path = location.host;
    const uint32_t bits = ctx->r[6];
    if (bits & ~127u) { ctx->r[2] = SCE_ERRNO_EINVAL; return; }
    if (bits & private_data) { ctx->r[2] = SCE_KERNEL_ERROR_UNSUP; return; }
#ifndef _WIN32
    // POSIX does not provide a portable way to set file creation time.
    if (bits & ctime) { ctx->r[2] = SCE_KERNEL_ERROR_UNSUP; return; }
#endif
    if (!ctx->mem || !ctx->r[5]) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    const uint8_t* data;
    try { data = ctx->mem->host_ptr(ctx->r[5], 88); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    auto word = [&](size_t p) {
        return static_cast<uint32_t>(data[p]) | (static_cast<uint32_t>(data[p + 1]) << 8) |
               (static_cast<uint32_t>(data[p + 2]) << 16) | (static_cast<uint32_t>(data[p + 3]) << 24);
    };
    FileTimestamp ct, at, mt;
    if (((bits & ctime) && !decode_timestamp(data + 16, ct)) ||
        ((bits & atime) && !decode_timestamp(data + 32, at)) ||
        ((bits & mtime) && !decode_timestamp(data + 48, mt))) {
        ctx->r[2] = SCE_ERRNO_EINVAL; return;
    }
    const uint64_t new_size = static_cast<uint64_t>(word(8)) | (static_cast<uint64_t>(word(12)) << 32);
    if ((bits & size) && (new_size >> 63)) { ctx->r[2] = SCE_ERRNO_EINVAL; return; }
    std::error_code ec;
    const auto status = fs::status(path, ec);
    if (ec || !fs::exists(status)) { ctx->r[2] = ec ? io_error(ec) : SCE_ERRNO_ENOENT; return; }
    if ((bits & size) && !fs::is_regular_file(status)) { ctx->r[2] = SCE_ERRNO_EINVAL; return; }
    if (bits & size) {
        fs::resize_file(path, new_size, ec);
        if (ec) { ctx->r[2] = io_error(ec); return; }
    }
    if (bits & (ctime | atime | mtime)) {
#ifdef _WIN32
        const HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (file == INVALID_HANDLE_VALUE) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
        const FILETIME c = to_filetime(ct), a = to_filetime(at), m = to_filetime(mt);
        const bool ok = SetFileTime(file, (bits & ctime) ? &c : nullptr,
            (bits & atime) ? &a : nullptr, (bits & mtime) ? &m : nullptr) != 0;
        CloseHandle(file);
        if (!ok) { ctx->r[2] = SCE_ERRNO_EIO; return; }
#else
        timespec times[2] = {{0, UTIME_OMIT}, {0, UTIME_OMIT}};
        if (bits & atime) times[0] = {static_cast<time_t>(at.seconds), static_cast<long>(at.micros) * 1000};
        if (bits & mtime) times[1] = {static_cast<time_t>(mt.seconds), static_cast<long>(mt.micros) * 1000};
        if (utimensat(AT_FDCWD, path.c_str(), times, 0) != 0) {
            ctx->r[2] = io_error(std::error_code(errno, std::generic_category())); return;
        }
#endif
    }
    if (bits & (mode | attr)) {
        const bool writable = (bits & attr) ? !(word(4) & 1u) : (word(0) & 0222u) != 0;
#ifdef _WIN32
        DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
        if (writable) attributes &= ~FILE_ATTRIBUTE_READONLY;
        else attributes |= FILE_ATTRIBUTE_READONLY;
        if (!SetFileAttributesW(path.c_str(), attributes)) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
#else
        auto permissions = status.permissions();
        const auto writes = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
        if (!(bits & attr)) permissions = static_cast<fs::perms>(word(0) & 0777u);
        else if (writable) permissions |= fs::perms::owner_write;
        else permissions &= ~writes;
        fs::permissions(path, permissions, ec);
        if (ec) { ctx->r[2] = io_error(ec); return; }
#endif
    }
    ctx->r[2] = 0;
}

bool is_system_drive(const std::string& name) {
    static const std::set<std::string> kNames{"ms", "host", "flash", "flashfat", "fatms", "isofs", "disc", "umd", "tty", "msstor"};
    return kNames.contains(name) && !g_removed_devices.contains(name);
}

/// sceIoAddDrv(table)
void sceIoAddDrv(CpuContext* ctx) {
    try {
        const std::string name = lower_case(ctx->mem->read_cstr(ctx->mem->read_u32(ctx->r[4])));
        ctx->r[2] = added_drives::add(ctx, ctx->r[4], name, is_system_drive(name));
    } catch (const MemoryAccessError&) {
        ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_ADDR;
    }
}

/// sceIoDelDrv(name). Programs take one of the system's drives away to put their own in its place.
void sceIoDelDrv(CpuContext* ctx) {
    std::string name;
    if (!read_guest_path(ctx, ctx->r[4], name)) return;
    name = lower_case(name);
    const bool system = is_system_drive(name);
    if (system) g_removed_devices.insert(name);
    ctx->r[2] = system ? 0u : added_drives::remove(ctx, name);
}

/// sceIoChangeThreadCwd(thread, path). uOFW shows that a PSP keeps the path without its device here, which no later
/// path could start from; it is kept with the device, as sceIoChdir does.
void sceIoChangeThreadCwd(CpuContext* ctx) {
    const uint32_t thread = ctx->r[4] ? ctx->r[4] : current_thread_id();
    Location location;
    if (!locate_argument(ctx, ctx->r[5], location)) return;
    if (thread != current_thread_id() && !thread_exists(thread)) { ctx->r[2] = SCE_KERNEL_ERROR_NO_MEMORY; return; }
    g_thread_folders[thread] = folder_text(location);
    ctx->r[2] = 0;
}

/// sceIoGetThreadCwd(thread, text, size) returns the size of the whole text, or 0 when the thread has no folder.
void sceIoGetThreadCwd(CpuContext* ctx) {
    const auto found = g_thread_folders.find(ctx->r[4] ? ctx->r[4] : current_thread_id());
    if (found == g_thread_folders.end()) { ctx->r[2] = 0; return; }
    const std::string& folder = found->second;
    const uint32_t size = static_cast<uint32_t>(folder.size()) + 1u;
    try { ctx->mem->write_block(ctx->r[5], folder.c_str(), std::min(size, ctx->r[6])); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_ADDR; return; }
    ctx->r[2] = size;
}

/// sceIoGetIobUserLevel(block), for the functions of a drive
void sceIoGetIobUserLevel(CpuContext* ctx) { ctx->r[2] = ctx->mem->read_u32(ctx->r[4] + added_drives::kUserLevel); }

void sceIoCancel(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = g_files.contains(fd) ? 0x80020325u : SCE_KERNEL_ERROR_BADF;
}
void sceIoGetDevType(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = (g_files.find(fd) != g_files.end() || (fd >= 0 && fd <= 2)) ? 0x10u : SCE_KERNEL_ERROR_BADF;
}
void sceIoGetFdList(CpuContext* ctx) {
    const uint32_t list_addr = ctx->r[4];
    const uint32_t max_count = ctx->r[5];
    const uint32_t count_addr = ctx->r[6];
    uint32_t total = 0;
    for (const auto& kv : g_files) {
        if (ctx->mem && list_addr != 0 && total < max_count) {
            ctx->mem->write_u32(list_addr + total * 4u, static_cast<uint32_t>(kv.first));
        }
        ++total;
    }
    if (ctx->mem && count_addr != 0) {
        ctx->mem->write_u32(count_addr, total);
    }
    ctx->r[2] = static_cast<uint32_t>(std::min(total, max_count));
}
void sceIoSetAsyncCallback(CpuContext* ctx) {
    OpenFile* file = find_file(static_cast<int32_t>(ctx->r[4]));
    if (!file) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (!kernel_callback_exists(ctx->r[5])) { ctx->r[2] = SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT; return; }
    file->callback = ctx->r[5];
    file->callback_argument = ctx->r[6];
    ctx->r[2] = 0;
}

} // namespace

void set_vfs_root(const std::string& host_dir) {
    reset_vfs_handles();
    g_vfs_root = host_dir;
    g_disc.reset();
    if (host_dir.empty()) return;
    // The folders every formatted memory stick has, and the one the program starts from.
    std::error_code ec;
    fs::create_directories(vfs_system_folder() / "ms0" / "PSP" / "SAVEDATA", ec);
    fs::create_directories(fs::path(host_dir) / "ms0" / kProgramFolder, ec);
    for (const char* name : {"disc0.iso", "disc0.cso"}) {
        const auto image = fs::path(host_dir) / name;
        if (!g_disc && fs::is_regular_file(image, ec)) set_disc_image(image.string());
    }
}
std::string get_vfs_root() { return g_vfs_root; }
void set_system_folder(const std::string& host_dir) { g_system_folder = host_dir; }
fs::path vfs_system_folder() { return g_system_folder.empty() || g_vfs_root.empty() ? g_vfs_root : g_system_folder; }
std::string vfs_disc_image() { return g_disc ? g_disc_file : std::string(); }
void set_disc_image(const std::string& image) {
    // A file that is no disc throws, and the old disc stays.
    g_disc = image.empty() ? nullptr : std::make_shared<DiscImage>(fs::path(std::u8string(image.begin(), image.end())));
    g_disc_file = image;
}
void vfs_drop_empty_program_folder() {
    std::error_code ignored; // a folder with files in it stays
    if (!g_vfs_root.empty()) fs::remove(fs::path(g_vfs_root) / "ms0" / kProgramFolder, ignored);
}
bool vfs_has_disc() {
    std::error_code ec;
    return g_disc || (!g_vfs_root.empty() && fs::is_regular_file(fs::path(g_vfs_root) / "disc0" / "UMD_DATA.BIN", ec));
}
uint32_t vfs_disc_type() { return disc_type(); }
void vfs_forget_thread(uint32_t thread) { g_thread_folders.erase(thread); }
std::string vfs_full_path(const std::string& guest_path) {
    Location location;
    if (locate(guest_path, location) != 0) return guest_path;
    return location.device + ":/" + location.inside;
}
void reset_vfs_handles() {
    g_files.clear();
    g_dirs.clear();
    g_operations.clear();
    added_drives::reset();
    g_removed_devices.clear();
    g_drive_names = first_drive_names();
    g_default_async_priority = -1;
    g_next_dfd = 1;
    g_thread_folders.clear();
    g_stick = {};
}

bool vfs_is_valid_fd(int32_t fd) {
    if (fd >= 0 && fd <= 2) return true;
    return g_files.find(fd) != g_files.end();
}

bool vfs_memory_stick_stat(const fs::path& path, std::array<uint8_t, 88>& stat) { return stick_stat(path, stat); }

uint32_t vfs_read_file(const std::string& guest_path, std::vector<uint8_t>& data) {
    if (guest_path.empty()) return SCE_ERRNO_ENOENT;
    Location location;
    OpenFile file;
    if (const uint32_t error = locate(guest_path, location)) return error;
    if (const uint32_t error = open_file(location, PSP_O_RDONLY, file)) return error;
    return read_rest(file, data);
}

uint32_t vfs_read_rest(int32_t fd, std::vector<uint8_t>& data) {
    OpenFile* file = find_file(fd);
    if (!file || !file->readable) return SCE_KERNEL_ERROR_BADF;
    return file->operation ? SCE_KERNEL_ERROR_ASYNC_BUSY : read_rest(*file, data);
}

bool vfs_close_fd(int32_t fd) { return g_files.erase(fd) != 0; }

namespace {
void io_kernel_stub(CpuContext* ctx) { ctx->r[2] = 0; }
} // namespace

// IoFileMgrForKernel exports share the real IoFileMgrForUser handlers and VFS
// state. The remaining kernel-only exports have no counterpart implemented
// here and stay documented safe stubs (return 0; threads have no working
// folders of their own).
void reg_io_kernel_aliases(nid::NidRegistry& reg) {
    reg.register_by_name("IoFileMgrForKernel", "sceIoAssign", &sceIoAssign, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoChdir", &sceIoChdir, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoChstat", &sceIoChstat, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoClose", &sceIoClose, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoDclose", &sceIoDclose, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoDevctl", &sceIoDevctl, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoDopen", &sceIoDopen, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoDread", &sceIoDread, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoGetstat", &sceIoGetstat, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoIoctl", &sceIoIoctl, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoLseek", &sceIoLseek, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoLseek32", &sceIoLseek32, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoMkdir", &sceIoMkdir, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoOpen", &sceIoOpen, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoPollAsync", &sceIoPollAsync, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoRead", &sceIoRead, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoReadAsync", &sceIoReadAsync, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoRemove", &sceIoRemove, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoRename", &sceIoRename, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoRmdir", &sceIoRmdir, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoSync", &sceIoSync, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoUnassign", &sceIoUnassign, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoWaitAsync", &sceIoWaitAsync, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoWaitAsyncCB", &sceIoWaitAsyncCB, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoWrite", &sceIoWrite, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoAddDrv", &sceIoAddDrv, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoDelDrv", &sceIoDelDrv, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoCloseAll", &sceIoCloseAll, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoReopen", &sceIoReopen, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoChangeAsyncPriority", &sceIoChangeAsyncPriority, true);
    reg.register_by_name("StdioForKernel", "sceKernelStdoutReopen", &reopen_console<1>, true);
    reg.register_by_name("StdioForKernel", "sceKernelStderrReopen", &reopen_console<2>, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoGetThreadCwd", &sceIoGetThreadCwd, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoChangeThreadCwd", &sceIoChangeThreadCwd, true);
    reg.register_by_name("IoFileMgrForKernel", "sceIoGetIobUserLevel", &sceIoGetIobUserLevel, true);
}

void register_sce_io(nid::NidRegistry& reg) {
    reg.register_by_name("IoFileMgrForUser", "sceIoOpen", &sceIoOpen, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoClose", &sceIoClose, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoRead", &sceIoRead, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoWrite", &sceIoWrite, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoLseek", &sceIoLseek, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoLseek32", &sceIoLseek32, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoGetstat", &sceIoGetstat, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoRemove", &sceIoRemove, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoMkdir", &sceIoMkdir, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoRmdir", &sceIoRmdir, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoRename", &sceIoRename, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoDopen", &sceIoDopen, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoDread", &sceIoDread, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoDclose", &sceIoDclose, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoChdir", &sceIoChdir, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoAssign", &sceIoAssign, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoUnassign", &sceIoUnassign, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoOpenAsync", &sceIoOpenAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoReadAsync", &sceIoReadAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoWriteAsync", &sceIoWriteAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoCloseAsync", &sceIoCloseAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoPollAsync", &sceIoPollAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoWaitAsync", &sceIoWaitAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoChangeAsyncPriority", &sceIoChangeAsyncPriority, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoIoctl", &sceIoIoctl, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoDevctl", &sceIoDevctl, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoSync", &sceIoSync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoChstat", &sceIoChstat, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoCancel", &sceIoCancel, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoGetAsyncStat", &sceIoGetAsyncStat, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoGetDevType", &sceIoGetDevType, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoGetFdList", &sceIoGetFdList, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoIoctlAsync", &sceIoIoctlAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoLseek32Async", &sceIoLseek32Async, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoLseekAsync", &sceIoLseekAsync, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoSetAsyncCallback", &sceIoSetAsyncCallback, true);
    reg.register_by_name("IoFileMgrForUser", "sceIoWaitAsyncCB", &sceIoWaitAsyncCB, true);
}

} // namespace anypsp::prx
