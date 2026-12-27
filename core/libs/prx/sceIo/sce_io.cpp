#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace anypsp::prx {
namespace {

constexpr int32_t PSP_O_RDONLY = 0x0001;
constexpr int32_t PSP_O_WRONLY = 0x0002;
constexpr int32_t PSP_O_RDWR = 0x0003;
constexpr int32_t PSP_O_CREAT = 0x0200;
constexpr int32_t PSP_O_TRUNC = 0x0400;

constexpr int32_t PSP_SEEK_SET = 0;
constexpr int32_t PSP_SEEK_CUR = 1;
constexpr int32_t PSP_SEEK_END = 2;

constexpr uint32_t SCE_ERRNO_ENOENT = 0x80020321u;
constexpr uint32_t SCE_ERRNO_EBADF = 0x80020323u;
constexpr uint32_t SCE_ERRNO_EACCES = 0x8002032Du;

struct OpenFile {
    std::fstream stream;
    bool readable = false;
    bool writable = false;
};

std::string g_vfs_root;
int32_t g_next_fd = 3;
std::unordered_map<int32_t, std::unique_ptr<OpenFile>> g_files;

bool resolve_guest_path(const std::string& guest_path, fs::path& out_path) {
    if (g_vfs_root.empty()) {
        return false;
    }
    std::string sub;
    std::string device;
    if (guest_path.rfind("ms0:/", 0) == 0) {
        device = "ms0";
        sub = guest_path.substr(5);
    } else if (guest_path.rfind("disc0:/", 0) == 0) {
        device = "disc0";
        sub = guest_path.substr(7);
    } else {
        device = "ms0";
        sub = guest_path;
    }

    const fs::path root = fs::weakly_canonical(fs::path(g_vfs_root) / device);
    fs::path candidate = fs::weakly_canonical(root / fs::path(sub));

    // Prevent directory traversal outside sandbox root (and sibling prefix bypass like ms0_evil).
    const auto root_str = root.generic_string();
    const auto cand_str = candidate.generic_string();
    if (cand_str != root_str &&
        (cand_str.size() <= root_str.size() ||
         cand_str.compare(0, root_str.size(), root_str) != 0 ||
         cand_str[root_str.size()] != '/')) {
        return false;
    }
    out_path = candidate;
    return true;
}

void sceIoOpen(CpuContext* ctx) {
    if (!ctx->mem) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    const std::string guest_path = ctx->mem->read_cstr(ctx->r[4]);
    const int32_t flags = static_cast<int32_t>(ctx->r[5]);

    fs::path host_path;
    if (!resolve_guest_path(guest_path, host_path)) {
        ctx->r[2] = SCE_ERRNO_EACCES;
        return;
    }

    std::ios::openmode mode = std::ios::binary;
    const bool r = (flags & PSP_O_RDWR) == PSP_O_RDWR || (flags & PSP_O_RDONLY) == PSP_O_RDONLY;
    const bool w = (flags & PSP_O_WRONLY) == PSP_O_WRONLY || (flags & PSP_O_RDWR) == PSP_O_RDWR;
    if (r) mode |= std::ios::in;
    if (w) mode |= std::ios::out;
    if (flags & PSP_O_TRUNC) mode |= std::ios::trunc;
    if ((flags & PSP_O_CREAT) && !fs::exists(host_path)) {
        fs::create_directories(host_path.parent_path());
        std::ofstream create_file(host_path, std::ios::binary);
    }

    auto f = std::make_unique<OpenFile>();
    f->readable = r;
    f->writable = w;
    f->stream.open(host_path, mode);
    if (!f->stream.is_open()) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    const int32_t fd = g_next_fd++;
    g_files[fd] = std::move(f);
    ctx->r[2] = static_cast<uint32_t>(fd);
}

void sceIoClose(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    auto it = g_files.find(fd);
    if (it != g_files.end()) {
        g_files.erase(it);
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = (fd >= 0 && fd <= 2) ? 0u : SCE_ERRNO_EBADF;
}

void sceIoRead(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const uint32_t buf_addr = ctx->r[5];
    const uint32_t size = ctx->r[6];

    auto it = g_files.find(fd);
    if (it == g_files.end() || !it->second->readable || !ctx->mem) {
        ctx->r[2] = SCE_ERRNO_EBADF;
        return;
    }
    if (size == 0) {
        ctx->r[2] = 0;
        return;
    }
    std::vector<char> host_buf(size);
    it->second->stream.read(host_buf.data(), static_cast<std::streamsize>(size));
    const auto got = static_cast<uint32_t>(it->second->stream.gcount());
    if (got > 0) {
        ctx->mem->write_block(buf_addr, host_buf.data(), got);
    }
    ctx->r[2] = got;
}

void sceIoWrite(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const uint32_t buf_addr = ctx->r[5];
    const uint32_t size = ctx->r[6];

    if ((fd == 1 || fd == 2) && ctx->mem != nullptr && size > 0) {
        std::vector<char> host_buf(size);
        ctx->mem->read_block(buf_addr, host_buf.data(), size);
        auto& stream = (fd == 1) ? std::cout : std::cerr;
        stream.write(host_buf.data(), static_cast<std::streamsize>(size));
        stream.flush();
        ctx->r[2] = size;
        return;
    }

    auto it = g_files.find(fd);
    if (it == g_files.end() || !it->second->writable || !ctx->mem) {
        ctx->r[2] = SCE_ERRNO_EBADF;
        return;
    }
    std::vector<char> host_buf(size);
    ctx->mem->read_block(buf_addr, host_buf.data(), size);
    it->second->stream.write(host_buf.data(), static_cast<std::streamsize>(size));
    it->second->stream.flush();
    ctx->r[2] = size;
}

void sceIoLseek(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const int64_t offset = static_cast<int64_t>(ctx->r[6]) |
                           (static_cast<int64_t>(static_cast<int32_t>(ctx->r[7])) << 32);
    const int32_t whence = static_cast<int32_t>(ctx->mem ? ctx->mem->read_u32(ctx->r[29] + 16) : PSP_SEEK_SET);

    auto it = g_files.find(fd);
    if (it == g_files.end()) {
        ctx->r[2] = SCE_ERRNO_EBADF;
        return;
    }
    std::ios::seekdir dir = std::ios::beg;
    if (whence == PSP_SEEK_CUR) dir = std::ios::cur;
    else if (whence == PSP_SEEK_END) dir = std::ios::end;

    it->second->stream.clear();
    it->second->stream.seekg(offset, dir);
    it->second->stream.seekp(offset, dir);
    const auto pos = static_cast<int64_t>(it->second->stream.tellg());
    ctx->r[2] = static_cast<uint32_t>(pos & 0xFFFFFFFF);
    ctx->r[3] = static_cast<uint32_t>((pos >> 32) & 0xFFFFFFFF);
}

void sceIoGetstat(CpuContext* ctx) {
    if (!ctx->mem) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    const std::string guest_path = ctx->mem->read_cstr(ctx->r[4]);
    const uint32_t stat_addr = ctx->r[5];
    fs::path host_path;
    if (!resolve_guest_path(guest_path, host_path) || !fs::exists(host_path)) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    const uint64_t sz = fs::is_directory(host_path) ? 0u : fs::file_size(host_path);
    const uint32_t attr = fs::is_directory(host_path) ? 0x10u : 0x20u;
    ctx->mem->write_u32(stat_addr + 0, 0x1FFu); // st_mode placeholder
    ctx->mem->write_u32(stat_addr + 4, attr);   // st_attr
    ctx->mem->write_u32(stat_addr + 8, static_cast<uint32_t>(sz & 0xFFFFFFFFu));
    ctx->mem->write_u32(stat_addr + 12, static_cast<uint32_t>((sz >> 32) & 0xFFFFFFFFu));
    ctx->r[2] = 0;
}

void sceIoRemove(CpuContext* ctx) {
    if (!ctx->mem) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    fs::path host_path;
    if (!resolve_guest_path(ctx->mem->read_cstr(ctx->r[4]), host_path)) {
        ctx->r[2] = SCE_ERRNO_EACCES;
        return;
    }
    std::error_code ec;
    ctx->r[2] = fs::remove(host_path, ec) ? 0u : SCE_ERRNO_ENOENT;
}

void sceIoMkdir(CpuContext* ctx) {
    if (!ctx->mem) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    fs::path host_path;
    if (!resolve_guest_path(ctx->mem->read_cstr(ctx->r[4]), host_path)) {
        ctx->r[2] = SCE_ERRNO_EACCES;
        return;
    }
    std::error_code ec;
    fs::create_directories(host_path, ec);
    ctx->r[2] = ec ? SCE_ERRNO_EACCES : 0u;
}

void sceIoRmdir(CpuContext* ctx) {
    if (!ctx->mem) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    fs::path host_path;
    if (!resolve_guest_path(ctx->mem->read_cstr(ctx->r[4]), host_path)) {
        ctx->r[2] = SCE_ERRNO_EACCES;
        return;
    }
    std::error_code ec;
    ctx->r[2] = fs::remove(host_path, ec) ? 0u : SCE_ERRNO_ENOENT;
}

void sceIoRename(CpuContext* ctx) {
    if (!ctx->mem) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    fs::path old_path, new_path;
    if (!resolve_guest_path(ctx->mem->read_cstr(ctx->r[4]), old_path) ||
        !resolve_guest_path(ctx->mem->read_cstr(ctx->r[5]), new_path)) {
        ctx->r[2] = SCE_ERRNO_EACCES;
        return;
    }
    std::error_code ec;
    fs::rename(old_path, new_path, ec);
    ctx->r[2] = ec ? SCE_ERRNO_ENOENT : 0u;
}

struct OpenDir {
    std::vector<fs::directory_entry> entries;
    size_t cursor = 0;
};
int32_t g_next_dfd = 1;
std::unordered_map<int32_t, OpenDir> g_dirs;

void sceIoDopen(CpuContext* ctx) {
    if (!ctx->mem) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    fs::path host_path;
    if (!resolve_guest_path(ctx->mem->read_cstr(ctx->r[4]), host_path) ||
        !fs::is_directory(host_path)) {
        ctx->r[2] = SCE_ERRNO_ENOENT;
        return;
    }
    OpenDir d;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(host_path, ec)) {
        d.entries.push_back(entry);
    }
    const int32_t dfd = g_next_dfd++;
    g_dirs[dfd] = std::move(d);
    ctx->r[2] = static_cast<uint32_t>(dfd);
}

void sceIoDread(CpuContext* ctx) {
    const int32_t dfd = static_cast<int32_t>(ctx->r[4]);
    const uint32_t dirent_addr = ctx->r[5];
    auto it = g_dirs.find(dfd);
    if (it == g_dirs.end() || !ctx->mem) {
        ctx->r[2] = SCE_ERRNO_EBADF;
        return;
    }
    if (it->second.cursor >= it->second.entries.size()) {
        ctx->r[2] = 0; // End of directory
        return;
    }
    const auto& ent = it->second.entries[it->second.cursor++];
    const bool is_dir = ent.is_directory();
    const uint64_t sz = is_dir ? 0u : ent.file_size();
    ctx->mem->write_u32(dirent_addr + 0, 0x1FFu);
    ctx->mem->write_u32(dirent_addr + 4, is_dir ? 0x10u : 0x20u);
    ctx->mem->write_u32(dirent_addr + 8, static_cast<uint32_t>(sz & 0xFFFFFFFFu));
    ctx->mem->write_u32(dirent_addr + 12, static_cast<uint32_t>((sz >> 32) & 0xFFFFFFFFu));
    // SceIoDirent.d_name starts at offset 0x58 (88 bytes)
    const std::string name = ent.path().filename().string();
    const size_t n = std::min<size_t>(name.size(), 255);
    ctx->mem->write_block(dirent_addr + 0x58u, name.data(), n);
    ctx->mem->write_u8(dirent_addr + 0x58u + static_cast<uint32_t>(n), 0);
    ctx->r[2] = 1;
}

void sceIoDclose(CpuContext* ctx) {
    const int32_t dfd = static_cast<int32_t>(ctx->r[4]);
    g_dirs.erase(dfd);
    ctx->r[2] = 0;
}

void sceIoChdir(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoAssign(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoUnassign(CpuContext* ctx) { ctx->r[2] = 0; }

void sceIoLseek32(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const int32_t offset = static_cast<int32_t>(ctx->r[5]);
    const int32_t whence = static_cast<int32_t>(ctx->r[6]);
    auto it = g_files.find(fd);
    if (it == g_files.end()) {
        ctx->r[2] = SCE_ERRNO_EBADF;
        return;
    }
    std::ios::seekdir dir = std::ios::beg;
    if (whence == PSP_SEEK_CUR) dir = std::ios::cur;
    else if (whence == PSP_SEEK_END) dir = std::ios::end;
    it->second->stream.clear();
    it->second->stream.seekg(offset, dir);
    it->second->stream.seekp(offset, dir);
    ctx->r[2] = static_cast<uint32_t>(static_cast<int32_t>(it->second->stream.tellg()));
}

// Async I/O backed by immediate synchronous completion
std::unordered_map<int32_t, int64_t> g_async_results;

void sceIoReadAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    sceIoRead(ctx);
    g_async_results[fd] = static_cast<int64_t>(static_cast<int32_t>(ctx->r[2]));
    ctx->r[2] = 0;
}

void sceIoPollAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    const uint32_t res_addr = ctx->r[5];
    auto it = g_async_results.find(fd);
    const int64_t val = (it != g_async_results.end()) ? it->second : 0;
    if (ctx->mem && res_addr != 0) {
        ctx->mem->write_u32(res_addr + 0, static_cast<uint32_t>(val & 0xFFFFFFFF));
        ctx->mem->write_u32(res_addr + 4, static_cast<uint32_t>((val >> 32) & 0xFFFFFFFF));
    }
    ctx->r[2] = 0; // Completed
}

void sceIoWaitAsync(CpuContext* ctx) { sceIoPollAsync(ctx); }
void sceIoChangeAsyncPriority(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoOpenAsync(CpuContext* ctx) { sceIoOpen(ctx); }
void sceIoWriteAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    sceIoWrite(ctx);
    g_async_results[fd] = static_cast<int64_t>(static_cast<int32_t>(ctx->r[2]));
    ctx->r[2] = 0;
}
void sceIoCloseAsync(CpuContext* ctx) { sceIoClose(ctx); }
void sceIoIoctl(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoDevctl(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoSync(CpuContext* ctx) { ctx->r[2] = 0; }
void sceIoChstat(CpuContext* ctx) { ctx->r[2] = 0; }

std::unordered_map<int32_t, int32_t> g_async_callbacks;

void sceIoCancel(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    g_async_results.erase(fd);
    ctx->r[2] = 0;
}
void sceIoGetAsyncStat(CpuContext* ctx) {
    sceIoPollAsync(ctx);
}
void sceIoGetDevType(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = (g_files.find(fd) != g_files.end() || (fd >= 0 && fd <= 2)) ? 0x10u : SCE_ERRNO_EBADF;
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
    sceIoLseek32(ctx);
    g_async_results[fd] = static_cast<int64_t>(static_cast<int32_t>(ctx->r[2]));
    ctx->r[2] = 0;
}
void sceIoLseekAsync(CpuContext* ctx) {
    const int32_t fd = static_cast<int32_t>(ctx->r[4]);
    sceIoLseek(ctx);
    const int64_t pos = static_cast<int64_t>(ctx->r[2]) |
                        (static_cast<int64_t>(ctx->r[3]) << 32);
    g_async_results[fd] = pos;
    ctx->r[2] = 0;
}
void sceIoSetAsyncCallback(CpuContext* ctx) {
    g_async_callbacks[static_cast<int32_t>(ctx->r[4])] = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}
void sceIoWaitAsyncCB(CpuContext* ctx) { sceIoPollAsync(ctx); }

} // namespace

void set_vfs_root(const std::string& host_dir) { g_vfs_root = host_dir; }
std::string get_vfs_root() { return g_vfs_root; }
void reset_vfs_handles() {
    g_files.clear();
    g_dirs.clear();
    g_async_results.clear();
    g_async_callbacks.clear();
    g_next_fd = 3;
    g_next_dfd = 1;
}

bool vfs_is_valid_fd(int32_t fd) {
    if (fd >= 0 && fd <= 2) return true;
    return g_files.find(fd) != g_files.end();
}

bool vfs_close_fd(int32_t fd) {
    auto it = g_files.find(fd);
    if (it == g_files.end()) return false;
    g_files.erase(it);
    return true;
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
