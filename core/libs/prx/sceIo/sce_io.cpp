#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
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
#include <iterator>
#include <iostream>
#include <memory>
#include <unordered_set>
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
constexpr uint32_t SCE_KERNEL_ERROR_MFILE = 0x80020320u;

struct OpenFile {
    std::fstream stream;
    bool readable = false;
    bool writable = false;
};

std::string g_vfs_root;
std::string g_current_device = "ms0";
std::unordered_map<std::string, fs::path> g_working_dirs;
std::unordered_map<int32_t, std::unique_ptr<OpenFile>> g_files;
std::unordered_map<int32_t, int64_t> g_async_results;
std::unordered_set<int32_t> g_async_close;

int32_t available_fd() {
    for (int32_t fd = 3; fd < 64; ++fd) {
        if (!g_files.contains(fd) && !g_async_results.contains(fd)) return fd;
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

bool resolve_guest_path(std::string guest_path, fs::path& out_path, std::string* out_device = nullptr) {
    if (g_vfs_root.empty()) return false;
    std::replace(guest_path.begin(), guest_path.end(), '\\', '/');
    std::string device = g_current_device;
    bool explicit_device = false;
    const auto colon = guest_path.find(':');
    if (colon != std::string::npos) {
        device = guest_path.substr(0, colon);
        if (device != "ms0" && device != "disc0" && device != "host0") return false;
        guest_path.erase(0, colon + 1);
        explicit_device = true;
    }
    const bool absolute = explicit_device || (!guest_path.empty() && guest_path.front() == '/');
    while (!guest_path.empty() && guest_path.front() == '/') guest_path.erase(0, 1);
    std::error_code ec;
    const auto base = fs::weakly_canonical(fs::path(g_vfs_root), ec);
    if (ec) return false;
    const auto root = fs::weakly_canonical(base / device, ec);
    if (ec || !within_path(base, root)) return false;
    const auto cwd = g_working_dirs.find(device);
    const auto start = absolute || cwd == g_working_dirs.end() ? root : cwd->second;
    const std::u8string utf8(guest_path.begin(), guest_path.end());
    fs::path candidate;
    try { candidate = fs::weakly_canonical(start / fs::path(utf8), ec); }
    catch (const fs::filesystem_error&) { return false; }
    if (ec || !within_path(root, candidate)) return false;
    out_path = candidate;
    if (out_device) *out_device = device;
    return true;
}

bool resolve_guest_arg(CpuContext* ctx, uint32_t addr, fs::path& path, std::string* device = nullptr) {
    std::string guest_path;
    if (!read_guest_path(ctx, addr, guest_path)) return false;
    if (!resolve_guest_path(guest_path, path, device)) { ctx->r[2] = SCE_ERRNO_EACCES; return false; }
    return true;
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
    perms = (s.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? (dir ? 0555u : 0444u)
                                                          : (dir ? 0777u : 0666u);
    size = dir ? 0 : (static_cast<uint64_t>(s.nFileSizeHigh) << 32) | s.nFileSizeLow;
    put_filetime(b, 16, s.ftCreationTime);
    put_filetime(b, 32, s.ftLastAccessTime);
    put_filetime(b, 48, s.ftLastWriteTime);
#else
    struct stat s{};
    if (::lstat(path.c_str(), &s) != 0) return false;
    type = S_ISLNK(s.st_mode) ? 0x4000u : (S_ISDIR(s.st_mode) ? 0x1000u : 0x2000u);
    perms = static_cast<uint32_t>(s.st_mode) & 0777u;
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

void sceIoOpen(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    std::string guest_path;
    if (!read_guest_path(ctx, ctx->r[4], guest_path)) return;
    const int32_t fd = available_fd();
    if (fd < 0) { ctx->r[2] = SCE_KERNEL_ERROR_MFILE; return; }
    const int32_t flags = static_cast<int32_t>(ctx->r[5]);
    const int32_t access = flags & PSP_O_RDWR;
    const bool r = access == PSP_O_RDONLY || access == PSP_O_RDWR;
    const bool w = access == PSP_O_WRONLY || access == PSP_O_RDWR;
    if ((!r && !w) || ((flags & (PSP_O_TRUNC | PSP_O_APPEND)) && !w)) {
        ctx->r[2] = SCE_ERRNO_EINVAL; return;
    }
    fs::path path;
    if (!resolve_guest_path(guest_path, path)) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
    if (flags & PSP_O_CREAT) {
        const int error = create_exclusive(path);
        if (error && (error != EEXIST || (flags & PSP_O_EXCL))) {
            ctx->r[2] = io_error(std::error_code(error, std::generic_category())); return;
        }
    }
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        ctx->r[2] = ec ? io_error(ec) : SCE_ERRNO_EACCES; return;
    }
    if ((flags & PSP_O_TRUNC) && (flags & PSP_O_APPEND)) {
        fs::resize_file(path, 0, ec);
        if (ec) { ctx->r[2] = io_error(ec); return; }
    }
    // Opening an ostream alone truncates the file. Use a bidirectional host
    // stream for non-truncating writes and enforce guest access separately.
    std::ios::openmode mode = std::ios::binary;
    if (w) {
        if (flags & PSP_O_APPEND) {
            mode |= std::ios::out | std::ios::app;
            if (r) mode |= std::ios::in;
        } else if (flags & PSP_O_TRUNC) {
            mode |= std::ios::out | std::ios::trunc;
            if (r) mode |= std::ios::in;
        } else {
            mode |= std::ios::in | std::ios::out;
        }
    } else {
        mode |= std::ios::in;
    }
    auto f = std::make_unique<OpenFile>();
    f->readable = r;
    f->writable = w;
    f->stream.open(path, mode);
    if (!f->stream.is_open()) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
    g_files[fd] = std::move(f);
    ctx->r[2] = static_cast<uint32_t>(fd);
}

void sceIoClose(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (g_async_results.contains(fd)) { ctx->r[2] = SCE_KERNEL_ERROR_ASYNC_BUSY; return; }
    auto it = g_files.find(fd);
    if (it != g_files.end()) { g_files.erase(it); ctx->r[2] = 0; return; }
    ctx->r[2] = (fd >= 0 && fd <= 2) ? 0u : SCE_KERNEL_ERROR_BADF;
}

void sceIoRead(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (g_async_results.contains(fd)) { ctx->r[2] = SCE_KERNEL_ERROR_ASYNC_BUSY; return; }
    const uint32_t size = ctx->r[6];
    auto it = g_files.find(fd);
    if (it == g_files.end() || !it->second->readable) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (const uint32_t error = guest_wait_error()) { ctx->r[2] = error; return; }
    if (!size) { ctx->r[2] = 0; return; }
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    uint8_t* buf;
    try { buf = ctx->mem->host_ptr(ctx->r[5], size); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    auto& stream = it->second->stream;
    if (stream.eof()) stream.clear();
    stream.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(size));
    ctx->r[2] = stream.bad() ? SCE_ERRNO_EIO : static_cast<uint32_t>(stream.gcount());
}

void sceIoWrite(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (g_async_results.contains(fd)) { ctx->r[2] = SCE_KERNEL_ERROR_ASYNC_BUSY; return; }
    const uint32_t size = ctx->r[6];
    auto it = g_files.find(fd);
    const bool stdio = fd == 1 || fd == 2;
    if (!stdio && (it == g_files.end() || !it->second->writable)) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (const uint32_t error = stdio ? 0u : guest_wait_error()) { ctx->r[2] = error; return; }
    if (!size) { ctx->r[2] = 0; return; }
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    const uint8_t* buf;
    try { buf = ctx->mem->host_ptr(ctx->r[5], size); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    std::ostream& stream = stdio ? (fd == 1 ? std::cout : std::cerr) : it->second->stream;
    if (stream.eof()) stream.clear();
    stream.write(reinterpret_cast<const char*>(buf), static_cast<std::streamsize>(size));
    stream.flush();
    ctx->r[2] = stream ? size : SCE_ERRNO_EIO;
}

int64_t seek_file(int32_t fd, int64_t offset, int32_t whence, uint32_t& error) {
    if (g_async_results.contains(fd)) { error = SCE_KERNEL_ERROR_ASYNC_BUSY; return -1; }
    auto it = g_files.find(fd);
    if (it == g_files.end()) { error = SCE_KERNEL_ERROR_BADF; return -1; }
    if (whence < PSP_SEEK_SET || whence > PSP_SEEK_END) { error = SCE_ERRNO_EINVAL; return -1; }
    auto& f = *it->second;
    const auto dir = whence == PSP_SEEK_SET ? std::ios::beg :
                     whence == PSP_SEEK_CUR ? std::ios::cur : std::ios::end;
    f.stream.clear();
    if (f.readable) f.stream.seekg(static_cast<std::streamoff>(offset), dir);
    else f.stream.seekp(static_cast<std::streamoff>(offset), dir);
    if (!f.stream) { f.stream.clear(); error = SCE_ERRNO_EINVAL; return -1; }
    const auto pos = f.readable ? f.stream.tellg() : f.stream.tellp();
    if (pos == std::streampos(-1)) { error = SCE_ERRNO_EIO; return -1; }
    error = 0;
    return static_cast<int64_t>(static_cast<std::streamoff>(pos));
}

void sceIoLseek(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; ctx->r[3] = 0xFFFFFFFFu; return; }
    // The PSP's EABI passes arguments 5-8 in $t0-$t3; the 64-bit offset takes $a2:$a3.
    const int32_t whence = static_cast<int32_t>(ctx->r[8]);
    const uint64_t bits = static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32);
    uint32_t error;
    const int64_t pos = seek_file(static_cast<int32_t>(ctx->r[4]), std::bit_cast<int64_t>(bits), whence, error);
    const uint64_t result = error ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(error)))
                                  : static_cast<uint64_t>(pos);
    ctx->r[2] = static_cast<uint32_t>(result);
    ctx->r[3] = static_cast<uint32_t>(result >> 32);
}

void sceIoGetstat(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    fs::path path;
    if (!resolve_guest_arg(ctx, ctx->r[4], path)) return;
    StatBytes stat;
    if (!file_stat(path, stat)) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    try { ctx->mem->write_block(ctx->r[5], stat.data(), stat.size()); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    ctx->r[2] = 0;
}

void sceIoRemove(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    fs::path path;
    if (!resolve_guest_arg(ctx, ctx->r[4], path)) return;
    std::error_code ec;
    const auto status = fs::status(path, ec);
    if (ec) { ctx->r[2] = io_error(ec); return; }
    if (!fs::exists(status)) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    if (fs::is_directory(status)) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
    const bool removed = fs::remove(path, ec);
    ctx->r[2] = ec ? io_error(ec) : (removed ? 0u : SCE_ERRNO_ENOENT);
}

void sceIoMkdir(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    fs::path path;
    if (!resolve_guest_arg(ctx, ctx->r[4], path)) return;
    std::error_code ec;
    const bool created = fs::create_directory(path, ec);
    ctx->r[2] = ec ? io_error(ec) : (created ? 0u : SCE_ERRNO_EEXIST);
}

void sceIoRmdir(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    fs::path path;
    std::string device;
    if (!resolve_guest_arg(ctx, ctx->r[4], path, &device)) return;
    std::error_code ec;
    const auto status = fs::status(path, ec);
    if (ec) { ctx->r[2] = io_error(ec); return; }
    if (!fs::exists(status)) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    if (!fs::is_directory(status)) { ctx->r[2] = SCE_ERRNO_ENOTDIR; return; }
    const auto root = fs::weakly_canonical(fs::path(g_vfs_root) / device, ec);
    if (ec || path == root) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
    const bool removed = fs::remove(path, ec);
    ctx->r[2] = ec ? io_error(ec) : (removed ? 0u : SCE_ERRNO_ENOENT);
}

void sceIoRename(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    fs::path old_path, new_path;
    std::string old_device, new_device;
    if (!resolve_guest_arg(ctx, ctx->r[4], old_path, &old_device) ||
        !resolve_guest_arg(ctx, ctx->r[5], new_path, &new_device)) return;
    std::error_code ec;
    const auto old_root = fs::weakly_canonical(fs::path(g_vfs_root) / old_device, ec);
    if (ec || old_path == old_root || old_device != new_device) { ctx->r[2] = SCE_ERRNO_EACCES; return; }
    fs::rename(old_path, new_path, ec);
    ctx->r[2] = ec ? io_error(ec) : 0u;
}

struct OpenDir {
    std::vector<fs::path> entries;
    size_t cursor = 0;
};
int32_t g_next_dfd = 1;
std::unordered_map<int32_t, OpenDir> g_dirs;

void sceIoDopen(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    fs::path path;
    if (!resolve_guest_arg(ctx, ctx->r[4], path)) return;
    std::error_code ec;
    if (!fs::is_directory(path, ec)) { ctx->r[2] = ec ? io_error(ec) : SCE_ERRNO_ENOTDIR; return; }
    OpenDir d;
    for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
        d.entries.push_back(it->path());
    }
    if (ec) { ctx->r[2] = io_error(ec); return; }
    const int32_t dfd = g_next_dfd++;
    g_dirs[dfd] = std::move(d);
    ctx->r[2] = static_cast<uint32_t>(dfd);
}

void sceIoDread(CpuContext* ctx) {
    const int32_t dfd = static_cast<int32_t>(ctx->r[4]);
    auto it = g_dirs.find(dfd);
    if (it == g_dirs.end()) { ctx->r[2] = SCE_KERNEL_ERROR_BADF; return; }
    if (it->second.cursor >= it->second.entries.size()) { ctx->r[2] = 0; return; }
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    uint8_t* dest;
    try { dest = ctx->mem->host_ptr(ctx->r[5], 344); }
    catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    const auto& path = it->second.entries[it->second.cursor];
    StatBytes stat;
    if (!file_stat(path, stat)) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    const auto name = path.filename().u8string();
    const size_t n = std::min<size_t>(name.size(), 255);
    std::memcpy(dest, stat.data(), stat.size());
    std::memset(dest + 88, 0, 256);
    std::memcpy(dest + 88, name.data(), n);
    // d_private and the final dummy word belong to the caller.
    ++it->second.cursor;
    ctx->r[2] = 1;
}

void sceIoDclose(CpuContext* ctx) {
    ctx->r[2] = g_dirs.erase(static_cast<int32_t>(ctx->r[4])) ? 0u : SCE_KERNEL_ERROR_BADF;
}

void sceIoChdir(CpuContext* ctx) {
    if (!ctx->mem) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    fs::path path;
    std::string device;
    if (!resolve_guest_arg(ctx, ctx->r[4], path, &device)) return;
    std::error_code ec;
    if (!fs::is_directory(path, ec)) { ctx->r[2] = ec ? io_error(ec) : SCE_ERRNO_ENOTDIR; return; }
    g_current_device = device;
    g_working_dirs[device] = path;
    ctx->r[2] = 0;
}
void sceIoAssign(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoUnassign(CpuContext* ctx) { ctx->r[2] = 0; }

void sceIoLseek32(CpuContext* ctx) {
    uint32_t error;
    const int64_t pos = seek_file(static_cast<int32_t>(ctx->r[4]), static_cast<int32_t>(ctx->r[5]),
                                  static_cast<int32_t>(ctx->r[6]), error);
    ctx->r[2] = error ? error : static_cast<uint32_t>(pos);
}

// Operations complete synchronously on the host. Results remain pending
// until collected, matching the guest descriptor lifecycle.
bool async_ready(CpuContext* ctx, int32_t fd, bool read = false, bool write = false) {
    if (g_async_results.contains(fd)) { ctx->r[2] = SCE_KERNEL_ERROR_ASYNC_BUSY; return false; }
    const auto it = g_files.find(fd);
    if (it == g_files.end() || (read && !it->second->readable) || (write && !it->second->writable)) {
        ctx->r[2] = SCE_KERNEL_ERROR_BADF; return false;
    }
    return true;
}

void sceIoReadAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (!async_ready(ctx, fd, true)) return;
    sceIoRead(ctx);
    g_async_results[fd] = static_cast<int32_t>(ctx->r[2]);
    ctx->r[2] = 0;
}

void collect_async(CpuContext* ctx, uint32_t addr) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    auto it = g_async_results.find(fd);
    if (it == g_async_results.end()) {
        ctx->r[2] = g_files.contains(fd) ? SCE_KERNEL_ERROR_NOASYNC : SCE_KERNEL_ERROR_BADF;
        return;
    }
    if (!ctx->mem || !addr) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    const uint64_t value = static_cast<uint64_t>(it->second);
    const uint32_t words[2] = {static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)};
    // Write explicitly in guest byte order.
    try {
        uint8_t* p = ctx->mem->host_ptr(addr, 8);
        for (size_t i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(words[i / 4] >> ((i % 4) * 8));
    } catch (const MemoryAccessError&) { ctx->r[2] = SCE_ERRNO_EFAULT; return; }
    g_async_results.erase(it);
    if (g_async_close.erase(fd)) g_files.erase(fd);
    ctx->r[2] = 0;
}

void sceIoPollAsync(CpuContext* ctx) { collect_async(ctx, ctx->r[5]); }
void sceIoWaitAsync(CpuContext* ctx) { sceIoPollAsync(ctx); }
void sceIoChangeAsyncPriority(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoOpenAsync(CpuContext* ctx) {
    if (!ctx->r[4]) { ctx->r[2] = SCE_ERRNO_ENOENT; return; }
    sceIoOpen(ctx);
    const uint32_t result = ctx->r[2];
    if (result & 0x80000000u) {
        const int32_t fd = available_fd();
        if (fd < 0) { ctx->r[2] = SCE_KERNEL_ERROR_MFILE; return; }
        g_async_results[fd] = static_cast<int32_t>(result);
        g_async_close.insert(fd);
        ctx->r[2] = static_cast<uint32_t>(fd);
    } else {
        g_async_results[static_cast<int32_t>(result)] = result;
    }
}
void sceIoWriteAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (!async_ready(ctx, fd, false, true)) return;
    sceIoWrite(ctx);
    g_async_results[fd] = static_cast<int32_t>(ctx->r[2]);
    ctx->r[2] = 0;
}
void sceIoCloseAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (!async_ready(ctx, fd)) return;
    g_async_results[fd] = 0;
    g_async_close.insert(fd);
    ctx->r[2] = 0;
}
void sceIoIoctl(CpuContext* ctx) { ctx->r[2] = 0; }
/// Test programs print through command 2 of the "emulator:" device. The output is kept
/// only when ANYPSP_TEST_OUTPUT names a file, as tools/run_pspautotests.py does.
void sceIoDevctl(CpuContext* ctx) {
    const uint32_t size = ctx->r[7];
    const char* path = std::getenv("ANYPSP_TEST_OUTPUT");
    if (path != nullptr && ctx->r[5] == 2u && size != 0u &&
        ctx->mem->read_cstr(ctx->r[4]).find("emulator:") != std::string::npos) {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        out.write(reinterpret_cast<const char*>(ctx->mem->host_ptr(ctx->r[6], size)), size);
    }
    ctx->r[2] = 0;
}
void sceIoSync(CpuContext* ctx) { ctx->r[2] = 0; }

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
    constexpr uint32_t mode = 1, attr = 2, size = 4, ctime = 8, atime = 16, mtime = 32, private_data = 64;
    fs::path path;
    if (!resolve_guest_arg(ctx, ctx->r[4], path)) return;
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

std::unordered_map<int32_t, int32_t> g_async_callbacks;

void sceIoCancel(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = g_files.contains(fd) ? 0x80020325u : SCE_KERNEL_ERROR_BADF;
}
void sceIoGetAsyncStat(CpuContext* ctx) {
    collect_async(ctx, ctx->r[6]); // fd, poll, result pointer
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
void sceIoIoctlAsync(CpuContext* ctx) {
    g_async_results[static_cast<int32_t>(ctx->r[4])] = 0;
    ctx->r[2] = 0;
}
void sceIoLseek32Async(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (!async_ready(ctx, fd)) return;
    sceIoLseek32(ctx);
    g_async_results[fd] = static_cast<int64_t>(static_cast<int32_t>(ctx->r[2]));
    ctx->r[2] = 0;
}
void sceIoLseekAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    if (!async_ready(ctx, fd)) return;
    sceIoLseek(ctx);
    const uint64_t bits = static_cast<uint64_t>(ctx->r[2]) |
                          (static_cast<uint64_t>(ctx->r[3]) << 32);
    g_async_results[fd] = std::bit_cast<int64_t>(bits);
    ctx->r[2] = 0;
}
void sceIoSetAsyncCallback(CpuContext* ctx) {
    g_async_callbacks[static_cast<int32_t>(ctx->r[4])] = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}
void sceIoWaitAsyncCB(CpuContext* ctx) { sceIoPollAsync(ctx); }

} // namespace

void set_vfs_root(const std::string& host_dir) {
    reset_vfs_handles();
    g_vfs_root = host_dir;
    if (!host_dir.empty()) {
        std::error_code ec;
        fs::create_directories(fs::path(host_dir) / "ms0", ec);
    }
}
std::string get_vfs_root() { return g_vfs_root; }
void reset_vfs_handles() {
    g_files.clear();
    g_dirs.clear();
    g_async_results.clear();
    g_async_close.clear();
    g_async_callbacks.clear();
    g_next_dfd = 1;
    g_current_device = "ms0";
    g_working_dirs.clear();
}

bool vfs_is_valid_fd(int32_t fd) {
    if (fd >= 0 && fd <= 2) return true;
    return g_files.find(fd) != g_files.end();
}

uint32_t vfs_read_file(const std::string& guest_path, std::vector<uint8_t>& data) {
    fs::path path;
    if (guest_path.empty()) return SCE_ERRNO_ENOENT;
    if (!resolve_guest_path(guest_path, path)) return SCE_ERRNO_EACCES;
    std::error_code ec;
    if (!fs::exists(path, ec)) return SCE_ERRNO_ENOENT;
    std::ifstream file(path, std::ios::binary);
    if (!fs::is_regular_file(path, ec) || !file) return SCE_ERRNO_EACCES;
    data.assign(std::istreambuf_iterator<char>(file), {});
    return file.bad() ? SCE_ERRNO_EIO : 0u;
}

uint32_t vfs_read_rest(int32_t fd, std::vector<uint8_t>& data) {
    const auto it = g_files.find(fd);
    if (it == g_files.end() || !it->second->readable) return SCE_KERNEL_ERROR_BADF;
    auto& stream = it->second->stream;
    data.assign(std::istreambuf_iterator<char>(stream), {});
    const bool failed = stream.bad();
    stream.clear();
    return failed ? SCE_ERRNO_EIO : 0u;
}

bool vfs_close_fd(int32_t fd) {
    auto it = g_files.find(fd);
    if (it == g_files.end()) return false;
    g_files.erase(it);
    g_async_results.erase(fd);
    g_async_close.erase(fd);
    return true;
}

namespace {
void io_kernel_stub(CpuContext* ctx) { ctx->r[2] = 0; }
} // namespace

// IoFileMgrForKernel exports share the real IoFileMgrForUser handlers and VFS
// state. The remaining kernel-only exports have no counterpart implemented
// here and stay documented safe stubs (return 0; no async list, driver table,
// reopen, or per-thread cwd state is modelled).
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
    reg.register_by_name("IoFileMgrForKernel", "sceIoAddDrv", &io_kernel_stub, false);
    reg.register_by_name("IoFileMgrForKernel", "sceIoDelDrv", &io_kernel_stub, false);
    reg.register_by_name("IoFileMgrForKernel", "sceIoCloseAll", &io_kernel_stub, false);
    reg.register_by_name("IoFileMgrForKernel", "sceIoReopen", &io_kernel_stub, false);
    reg.register_by_name("IoFileMgrForKernel", "sceIoGetThreadCwd", &io_kernel_stub, false);
    reg.register_by_name("IoFileMgrForKernel", "sceIoChangeThreadCwd", &io_kernel_stub, false);
    reg.register_by_name("IoFileMgrForKernel", "sceIoGetIobUserLevel", &io_kernel_stub, false);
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
