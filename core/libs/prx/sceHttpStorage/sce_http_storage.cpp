// sceHttpStorage: the two files in which the PSP's own web functions keep passwords (0) and cookies (1) of web pages.
// Documented by uOFW (http_storage.c). Its text checks the first file when either is opened; that is taken as a slip.
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrNotOpen = 0x80000001u, kErrAlreadyOpen = 0x80000020u, kErrNoSuchFile = 0x80000100u;
constexpr uint32_t kErrInvalidArgument = 0x800001FFu;
constexpr uint32_t kClosed = 0xFFFFFFFFu, kEndOfFile = 2u, kCreate = 0x200u;
constexpr std::array<const char*, 2> kPaths{"flash1:/net/http/auth.dat", "flash1:/net/http/cookie.dat"};

std::array<uint32_t, 2> g_files{kClosed, kClosed};

/// Whether there is such a file. A new program starts with both closed.
bool file_exists(uint32_t file) {
    static uint32_t known = 0;
    if (program_number() != known) g_files.fill(kClosed);
    known = program_number();
    return file < g_files.size();
}

uint32_t file_function(CpuContext* ctx, const char* name, std::initializer_list<uint32_t> arguments) {
    uint32_t reg = 4;
    for (const uint32_t value : arguments) ctx->r[reg++] = value;
    ctx->nids->lookup("IoFileMgrForKernel", nid::compute_nid(name))->handler(ctx);
    return ctx->r[2];
}
/// The same for functions that want a path first, which lies on the stack meanwhile.
uint32_t path_function(CpuContext* ctx, const char* name, const std::string& path, uint32_t second, uint32_t third) {
    const uint32_t stack = ctx->r[29];
    ctx->r[29] -= 64u;
    ctx->mem->write_block(ctx->r[29], path.c_str(), path.size() + 1u);
    const uint32_t result = file_function(ctx, name, {ctx->r[29], second, third});
    ctx->r[29] = stack;
    return result;
}

bool allowed(CpuContext* ctx, uint32_t address, uint32_t size) {
    return ((address | size | (address + size)) & 0x80000000u) == 0u || sysmem::called_from_kernel(ctx);
}

void sceHttpStorageOpen(CpuContext* ctx) {
    const uint32_t file = ctx->r[4], flags = ctx->r[5], mode = ctx->r[6];
    if (!file_exists(file) || g_files[file] != kClosed) {
        ctx->r[2] = !file_exists(file) ? kErrNoSuchFile : kErrAlreadyOpen;
        return;
    }
    if ((flags & kCreate) != 0u) { // every PSP has these folders
        path_function(ctx, "sceIoMkdir", "flash1:/net", 0x1FFu, 0u);
        path_function(ctx, "sceIoMkdir", "flash1:/net/http", 0x1FFu, 0u);
    }
    const uint32_t opened = path_function(ctx, "sceIoOpen", kPaths[file], (flags & 0x02000603u) | 0x04000000u, mode & 0x1A4u);
    if (static_cast<int32_t>(opened) > 0) g_files[file] = opened;
    ctx->r[2] = static_cast<int32_t>(opened) > 0 ? 0u : opened;
}
void sceHttpStorageClose(CpuContext* ctx) {
    const uint32_t file = ctx->r[4];
    ctx->r[2] = file_exists(file) ? 0u : kErrNoSuchFile;
    if (ctx->r[2] != 0u || g_files[file] == kClosed) return;
    ctx->r[2] = file_function(ctx, "sceIoClose", {g_files[file]});
    g_files[file] = kClosed;
}
void read_or_write(CpuContext* ctx, const char* function) {
    const uint32_t file = ctx->r[4], data = ctx->r[5], size = ctx->r[6];
    if (!allowed(ctx, data, size)) ctx->r[2] = kErrInvalidArgument;
    else if (!file_exists(file)) ctx->r[2] = kErrNoSuchFile;
    else if (g_files[file] == kClosed) ctx->r[2] = kErrNotOpen;
    else ctx->r[2] = file_function(ctx, function, {g_files[file], data, size});
}
void sceHttpStorageRead(CpuContext* ctx) { read_or_write(ctx, "sceIoRead"); }
void sceHttpStorageWrite(CpuContext* ctx) { read_or_write(ctx, "sceIoWrite"); }
/// Always goes to the end, and so tells the size.
void sceHttpStorageLseek(CpuContext* ctx) {
    const uint32_t file = ctx->r[4];
    if (!file_exists(file)) ctx->r[2] = kErrNoSuchFile;
    else if (g_files[file] == kClosed) ctx->r[2] = kErrNotOpen;
    else ctx->r[2] = file_function(ctx, "sceIoLseek32", {g_files[file], 0u, kEndOfFile});
}
void sceHttpStorageGetstat(CpuContext* ctx) {
    const uint32_t file = ctx->r[4], out = ctx->r[5];
    if (!allowed(ctx, out, 0u)) ctx->r[2] = kErrInvalidArgument;
    else if (!file_exists(file)) ctx->r[2] = kErrNoSuchFile;
    else ctx->r[2] = path_function(ctx, "sceIoGetstat", kPaths[file], out, 0u);
}
void sceHttpStorageEnd(CpuContext* ctx) {
    for (uint32_t& file : g_files) {
        if (file != kClosed) file_function(ctx, "sceIoClose", {file});
        file = kClosed;
    }
    ctx->r[2] = 0u;
}

} // namespace

void register_sce_http_storage(nid::NidRegistry& reg) {
    reg.register_handler("sceHttpStorage", 0x24AA94F4u, "sceHttpStorageWrite", &sceHttpStorageWrite, true);
    reg.register_handler("sceHttpStorage", 0x2D8DAE58u, "sceHttpStorageGetstat", &sceHttpStorageGetstat, true);
    reg.register_handler("sceHttpStorage", 0x700AAD44u, "sceHttpStorageOpen", &sceHttpStorageOpen, true);
    reg.register_handler("sceHttpStorage", 0xB33389CEu, "sceHttpStorageLseek", &sceHttpStorageLseek, true);
    reg.register_handler("sceHttpStorage", 0xCDA3D8F6u, "sceHttpStorageClose", &sceHttpStorageClose, true);
    reg.register_handler("sceHttpStorage", 0xCDDF1103u, "sceHttpStorageRead", &sceHttpStorageRead, true);
    reg.register_handler("sceHttpStorage_driver", 0x24AA94F4u, "sceHttpStorageWrite", &sceHttpStorageWrite, true);
    reg.register_handler("sceHttpStorage_driver", 0x2D8DAE58u, "sceHttpStorageGetstat", &sceHttpStorageGetstat, true);
    reg.register_handler("sceHttpStorage_driver", 0x700AAD44u, "sceHttpStorageOpen", &sceHttpStorageOpen, true);
    reg.register_handler("sceHttpStorage_driver", 0xB33389CEu, "sceHttpStorageLseek", &sceHttpStorageLseek, true);
    reg.register_handler("sceHttpStorage_driver", 0xCDA3D8F6u, "sceHttpStorageClose", &sceHttpStorageClose, true);
    reg.register_handler("sceHttpStorage_driver", 0xCDDF1103u, "sceHttpStorageRead", &sceHttpStorageRead, true);
    reg.register_handler("sceHttpStorage_driver", 0xC59AC98Au, "sceHttpStorageEnd", &sceHttpStorageEnd, true);
}

} // namespace anypsp::prx
