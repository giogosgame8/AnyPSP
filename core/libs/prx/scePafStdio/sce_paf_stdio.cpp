// The C library functions of scePaf that need formatting, files, or calls back
// into guest code. Memory, string and math functions are in scePafStdlib.
#include "libs/prx/guest_call.hpp"
#include "libs/prx/guest_printf.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>

namespace anypsp::prx {
namespace {

constexpr uint32_t kIoOpen = 0x109F50BCu;
constexpr uint32_t kIoClose = 0x810C4BC3u;
constexpr uint32_t kIoRead = 0x6A638D83u;
constexpr uint32_t kIoWrite = 0x42EC03ACu;
constexpr uint32_t kIoLseek32 = 0x68963324u;
constexpr uint32_t kPafMalloc = 0x5FAC9869u;
constexpr uint32_t kPafFree = 0x545FE2DAu;

constexpr uint32_t kEof = 0xFFFFFFFFu;

// --- printf ------------------------------------------------------------------

template <typename Char>
void store(CpuContext* ctx, uint32_t dst, std::basic_string<Char> text, uint32_t limit) {
    ctx->r[2] = static_cast<uint32_t>(text.size());
    if (!dst || !limit) return;
    if (text.size() >= limit) text.resize(limit - 1u);
    ctx->mem->write_block(dst, text.c_str(), (text.size() + 1u) * sizeof(Char));
}
template <typename Char>
std::basic_string<Char> formatted(CpuContext* ctx, uint32_t format, GuestVarArgs args) {
    return format_guest<Char>(ctx, read_guest_string<Char>(ctx, format), args, true);
}

void paf_sprintf(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5]) store(ctx, ctx->r[4], formatted<char>(ctx, ctx->r[5], GuestVarArgs(ctx, 2)), UINT32_MAX);
}
void paf_snprintf(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6]) store(ctx, ctx->r[4], formatted<char>(ctx, ctx->r[6], GuestVarArgs(ctx, 3)), ctx->r[5]);
}
void paf_vsprintf(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5])
        store(ctx, ctx->r[4], formatted<char>(ctx, ctx->r[5], GuestVarArgs::from_va_list(ctx, ctx->r[6])), UINT32_MAX);
}
void paf_vsnprintf(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6])
        store(ctx, ctx->r[4], formatted<char>(ctx, ctx->r[6], GuestVarArgs::from_va_list(ctx, ctx->r[7])), ctx->r[5]);
}
void paf_swprintf(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[6]) return;
    const uint32_t limit = ctx->r[5];
    store(ctx, ctx->r[4], formatted<char16_t>(ctx, ctx->r[6], GuestVarArgs(ctx, 3)), limit);
    if (ctx->r[2] >= limit) ctx->r[2] = kEof; // unlike snprintf, C reports truncation as a failure
}
void paf_printf(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) return;
    const std::string text = formatted<char>(ctx, ctx->r[4], GuestVarArgs(ctx, 1));
    std::fwrite(text.data(), 1, text.size(), stdout);
    ctx->r[2] = static_cast<uint32_t>(text.size());
}
void paf_wprintf(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) return;
    const std::u16string text = formatted<char16_t>(ctx, ctx->r[4], GuestVarArgs(ctx, 1));
    for (const char16_t c : text) std::fputc(c < 0x80 ? static_cast<int>(c) : '?', stdout);
    ctx->r[2] = static_cast<uint32_t>(text.size());
}

// --- FILE --------------------------------------------------------------------

struct File {
    uint32_t fd;
    bool eof = false;
    bool error = false;
};
std::map<uint32_t, File> g_files; // guest FILE* -> state

File* file(uint32_t pointer) {
    const auto it = g_files.find(pointer);
    return it == g_files.end() ? nullptr : &it->second;
}

void paf_fopen(CpuContext* ctx) {
    const uint32_t path = ctx->r[4], mode_addr = ctx->r[5];
    ctx->r[2] = 0;
    if (!ctx->mem || !path || !mode_addr) return;
    const std::string mode = ctx->mem->read_cstr(mode_addr, 8);
    const bool update = mode.find('+') != std::string::npos;
    // PSP open flags: read 1, write 2, append 0x100, create 0x200, truncate 0x400
    uint32_t flags = 0;
    switch (mode.empty() ? '\0' : mode[0]) {
    case 'r': flags = update ? 3u : 1u; break;
    case 'w': flags = (update ? 3u : 2u) | 0x600u; break;
    case 'a': flags = (update ? 3u : 2u) | 0x300u; break;
    default: return;
    }
    const uint32_t fd = call_export(ctx, "IoFileMgrForUser", kIoOpen, {path, flags, 0777});
    if (static_cast<int32_t>(fd) < 0) { ctx->r[2] = 0; return; }
    const uint32_t pointer = call_export(ctx, "scePaf", kPafMalloc, {16});
    if (!pointer || static_cast<int32_t>(pointer) < 0) {
        call_export(ctx, "IoFileMgrForUser", kIoClose, {fd});
        ctx->r[2] = 0;
        return;
    }
    g_files[pointer] = File{fd};
    ctx->r[2] = pointer;
}
void paf_fclose(CpuContext* ctx) {
    const uint32_t pointer = ctx->r[4];
    const File* f = file(pointer);
    if (!f) { ctx->r[2] = kEof; return; }
    const uint32_t res = call_export(ctx, "IoFileMgrForUser", kIoClose, {f->fd});
    call_export(ctx, "scePaf", kPafFree, {pointer});
    g_files.erase(pointer);
    ctx->r[2] = static_cast<int32_t>(res) < 0 ? kEof : 0;
}

/// Moves whole elements between guest memory and a file; returns how many.
uint32_t transfer(CpuContext* ctx, uint32_t nid) {
    const uint32_t buffer = ctx->r[4], size = ctx->r[5], count = ctx->r[6];
    File* f = file(ctx->r[7]);
    const uint64_t bytes = uint64_t{size} * count;
    if (!f || !buffer || bytes == 0 || bytes > USER_RAM_SIZE) return 0;
    const uint32_t done = call_export(ctx, "IoFileMgrForUser", nid, {f->fd, buffer, static_cast<uint32_t>(bytes)});
    if (static_cast<int32_t>(done) < 0) { f->error = true; return 0; }
    if (done < bytes) (nid == kIoRead ? f->eof : f->error) = true;
    return done / size;
}
void paf_fread(CpuContext* ctx) { ctx->r[2] = transfer(ctx, kIoRead); }
void paf_fwrite(CpuContext* ctx) { ctx->r[2] = transfer(ctx, kIoWrite); }

/// One byte through a word below the guest stack pointer.
void paf_fgetc(CpuContext* ctx) {
    const uint32_t scratch = ctx->r[29] - 16u, stream = ctx->r[4];
    ctx->r[4] = scratch; ctx->r[5] = 1; ctx->r[6] = 1; ctx->r[7] = stream;
    ctx->r[2] = transfer(ctx, kIoRead) == 1 ? ctx->mem->read_u8(scratch) : kEof;
}
void paf_fputc(CpuContext* ctx) {
    const uint32_t scratch = ctx->r[29] - 16u, c = ctx->r[4] & 255u, stream = ctx->r[5];
    ctx->mem->write_u8(scratch, static_cast<uint8_t>(c));
    ctx->r[4] = scratch; ctx->r[5] = 1; ctx->r[6] = 1; ctx->r[7] = stream;
    ctx->r[2] = transfer(ctx, kIoWrite) == 1 ? c : kEof;
}
void paf_fseek(CpuContext* ctx) {
    File* f = file(ctx->r[4]);
    if (!f) { ctx->r[2] = kEof; return; }
    const uint32_t offset = ctx->r[5], whence = ctx->r[6];
    const uint32_t res = call_export(ctx, "IoFileMgrForUser", kIoLseek32, {f->fd, offset, whence});
    if (static_cast<int32_t>(res) >= 0) f->eof = false;
    ctx->r[2] = static_cast<int32_t>(res) < 0 ? kEof : 0;
}
void paf_ftell(CpuContext* ctx) {
    const File* f = file(ctx->r[4]);
    if (!f) { ctx->r[2] = kEof; return; }
    const uint32_t res = call_export(ctx, "IoFileMgrForUser", kIoLseek32, {f->fd, 0, 1});
    ctx->r[2] = static_cast<int32_t>(res) < 0 ? kEof : res;
}
void paf_feof(CpuContext* ctx) { const File* f = file(ctx->r[4]); ctx->r[2] = f && f->eof; }
void paf_ferror(CpuContext* ctx) { const File* f = file(ctx->r[4]); ctx->r[2] = f && f->error; }
void paf_fflush(CpuContext* ctx) {
    // Writes are never buffered here, so there is only the stream to validate.
    ctx->r[2] = ctx->r[4] == 0 || file(ctx->r[4]) ? 0 : kEof;
}

// --- algorithms with guest comparison functions --------------------------------

int32_t compare(CpuContext* ctx, uint32_t func, uint32_t a, uint32_t b) {
    return static_cast<int32_t>(call_guest_interrupt(ctx, func, a, b));
}

/// In-place heap sort: the comparison function only ever sees addresses inside
/// the caller's array, and a contradictory one cannot make it leave the array.
void paf_qsort(CpuContext* ctx) {
    const uint32_t base = ctx->r[4], count = ctx->r[5], size = ctx->r[6], func = ctx->r[7];
    if (!ctx->mem || !base || count < 2 || !size || uint64_t{count} * size > USER_RAM_SIZE) return;
    uint8_t* data = ctx->mem->host_ptr(base, size_t{count} * size);
    const auto swap = [&](uint32_t a, uint32_t b) {
        std::swap_ranges(data + size_t{a} * size, data + (size_t{a} + 1) * size, data + size_t{b} * size);
    };
    const auto sift = [&](uint32_t root, uint32_t end) {
        for (uint32_t child; (child = root * 2 + 1) < end; root = child) {
            if (child + 1 < end && compare(ctx, func, base + child * size, base + (child + 1) * size) < 0) ++child;
            if (compare(ctx, func, base + root * size, base + child * size) >= 0) return;
            swap(root, child);
        }
    };
    for (uint32_t i = count / 2; i-- > 0;) sift(i, count);
    for (uint32_t end = count - 1; end > 0; --end) {
        swap(0, end);
        sift(0, end);
    }
}
void paf_bsearch(CpuContext* ctx) {
    const uint32_t key = ctx->r[4], base = ctx->r[5], size = ctx->r[7], func = ctx->r[8];
    uint32_t low = 0, high = ctx->r[6];
    ctx->r[2] = 0;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2, item = base + middle * size;
        const int32_t order = compare(ctx, func, key, item);
        if (order == 0) { ctx->r[2] = item; return; }
        if (order < 0) high = middle;
        else low = middle + 1;
    }
}

void paf_strtok(CpuContext* ctx) {
    static uint32_t g_next = 0;
    uint32_t at = ctx->r[4] ? ctx->r[4] : g_next;
    ctx->r[2] = 0;
    if (!ctx->mem || !at || !ctx->r[5]) return;
    const std::string separators = read_guest_string<char>(ctx, ctx->r[5]);
    const auto separator = [&](uint8_t c) { return separators.find(static_cast<char>(c)) != std::string::npos; };
    while (ctx->mem->read_u8(at) != 0 && separator(ctx->mem->read_u8(at))) ++at;
    if (ctx->mem->read_u8(at) == 0) { g_next = 0; return; }
    ctx->r[2] = at;
    while (ctx->mem->read_u8(at) != 0 && !separator(ctx->mem->read_u8(at))) ++at;
    if (ctx->mem->read_u8(at) == 0) { g_next = 0; return; }
    ctx->mem->write_u8(at, 0);
    g_next = at + 1;
}

/// vec4& operator*=(vec4&, float)
void paf_vec4_scale(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) return;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t at = ctx->r[4] + i * 4;
        ctx->mem->write_u32(at, std::bit_cast<uint32_t>(std::bit_cast<float>(ctx->mem->read_u32(at)) * ctx->f[12]));
    }
    ctx->r[2] = ctx->r[4];
}

} // namespace

void register_sce_paf_stdio(nid::NidRegistry& reg) {
    reg.register_handler("scePaf", 0x11EFC5FDu, "sce_paf_private_sprintf", &paf_sprintf);
    reg.register_handler("scePaf", 0x15AFC8D3u, "sce_paf_private_snprintf", &paf_snprintf);
    reg.register_handler("scePaf", 0x07144CA5u, "sce_paf_private_vsprintf", &paf_vsprintf);
    reg.register_handler("scePaf", 0x0A179A04u, "sce_paf_private_vsnprintf", &paf_vsnprintf);
    reg.register_handler("scePaf", 0x07916302u, "sce_paf_private_swprintf", &paf_swprintf);
    reg.register_handler("scePaf", 0x3D54A851u, "sce_paf_private_printf", &paf_printf);
    reg.register_handler("scePaf", 0x04662EC0u, "sce_paf_private_wprintf", &paf_wprintf);
    reg.register_handler("scePaf", 0x04DF80C9u, "printf", &paf_printf);
    reg.register_handler("scePaf", 0x0C664E5Du, "sce_paf_private_fopen", &paf_fopen);
    reg.register_handler("scePaf", 0x02A60EBDu, "sce_paf_private_fclose", &paf_fclose);
    reg.register_handler("scePaf", 0x2D7A7961u, "sce_paf_private_fread", &paf_fread);
    reg.register_handler("scePaf", 0x181332DEu, "sce_paf_private_fwrite", &paf_fwrite);
    reg.register_handler("scePaf", 0x1EA7D29Fu, "fwrite", &paf_fwrite);
    reg.register_handler("scePaf", 0x075ADB1Fu, "sce_paf_private_fgetc", &paf_fgetc);
    reg.register_handler("scePaf", 0x07A5F495u, "sce_paf_private_fputc", &paf_fputc);
    reg.register_handler("scePaf", 0x090AE53Cu, "sce_paf_private_fseek", &paf_fseek);
    reg.register_handler("scePaf", 0x0396BA13u, "sce_paf_private_ftell", &paf_ftell);
    reg.register_handler("scePaf", 0x00DD7291u, "sce_paf_private_feof", &paf_feof);
    reg.register_handler("scePaf", 0x024B2C09u, "sce_paf_private_ferror", &paf_ferror);
    reg.register_handler("scePaf", 0x0CAB87F7u, "sce_paf_private_fflush", &paf_fflush);
    reg.register_handler("scePaf", 0x04C83944u, "sce_paf_private_qsort", &paf_qsort);
    reg.register_handler("scePaf", 0x27C046E8u, "sce_paf_private_bsearch", &paf_bsearch);
    reg.register_handler("scePaf", 0x2B5461A8u, "sce_paf_private_strtok", &paf_strtok);
    reg.register_handler("scePaf", 0x247B5640u, "_ZmLR4vec4f", &paf_vec4_scale);
}

} // namespace anypsp::prx
