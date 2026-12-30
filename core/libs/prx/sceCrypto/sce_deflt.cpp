#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#include "zlib.h"

namespace anypsp::prx {
namespace {

constexpr uint32_t kPointerError = 0x80000103u;
constexpr uint32_t kSizeError = 0x80000104u;
constexpr uint32_t kFormatError = 0x80000108u;

size_t available(GuestMemory* mem, uint32_t addr) {
    if (!mem || !addr) return 0;
    const uint32_t masked = GuestMemory::mask_addr(addr);
    for (const auto& range : {std::pair{USER_RAM_BASE, mem->main_memory_size()},
                              std::pair{VRAM_BASE, VRAM_SIZE},
                              std::pair{SCRATCHPAD_BASE, SCRATCHPAD_SIZE}}) {
        if (masked >= range.first && masked - range.first < range.second)
            return range.second - (masked - range.first);
    }
    return 0;
}

bool valid_output(GuestMemory* mem, uint32_t addr, size_t size) {
    if (!addr || !mem) return false;
    try { (void)mem->host_ptr(addr, std::max<size_t>(size, 1)); return true; }
    catch (const MemoryAccessError&) { return false; }
}

struct Header {
    size_t data = 0, name = 0, comment = 0, extra = 0, hcrc = 0;
};

bool gzip_header(const uint8_t* p, size_t n, Header& h) {
    if (n < 10 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8 || (p[3] & 0xe0)) return false;
    const uint8_t flags = p[3];
    size_t pos = 10;
    if (flags & 4) {
        if (n - pos < 2) return false;
        const size_t extra = p[pos] | (size_t{p[pos + 1]} << 8);
        pos += 2;
        if (extra > n - pos) return false;
        h.extra = pos; // payload follows the 16-bit length prefix
        pos += extra;
    }
    auto string_field = [&](size_t& offset) {
        if (pos >= n) return false;
        const void* end = std::memchr(p + pos, 0, n - pos);
        if (!end) return false;
        offset = pos;
        pos = static_cast<const uint8_t*>(end) - p + 1;
        return true;
    };
    if ((flags & 8) && !string_field(h.name)) return false;
    if ((flags & 16) && !string_field(h.comment)) return false;
    if (flags & 2) {
        if (n - pos < 2) return false;
        h.hcrc = pos; // header CRC16 sits just before the compressed data
        pos += 2;
    }
    if (pos >= n) return false;
    h.data = pos;
    return true;
}

bool zlib_header(const uint8_t* p, size_t n, Header& h) {
    if (n < 2 || (p[0] & 15) != 8 || (p[0] >> 4) > 7 || ((unsigned{p[0]} << 8) | p[1]) % 31) return false;
    h.data = (p[1] & 0x20) ? 6 : 2;
    return n > h.data;
}

void header_query(CpuContext* ctx, bool gzip, int field) {
    const uint32_t addr = ctx->r[4];
    const size_t n = available(ctx->mem, addr);
    Header header;
    if (!n) { ctx->r[2] = 0; return; }
    const uint8_t* p = ctx->mem->host_ptr(addr, n);
    const bool valid = gzip ? gzip_header(p, n, header) : zlib_header(p, n, header);
    if (field == 0) { ctx->r[2] = valid ? 1 : 0; return; }
    const size_t offset = field == 1 ? header.data : (field == 2 ? header.name : header.comment);
    ctx->r[2] = valid && offset ? addr + static_cast<uint32_t>(offset) : 0;
}

// sceGzipGetInfo(src, **extra, **name, **comment, *crc16, **data).
// Signature and success/error convention from the public Vita kernel header
// (vita-headers include/psp2kern/kernel/utils.h), which documents the same
// Sony gzip utility API family; PSP sceDeflt itself has no public signature
// dump, so pointer targets are documented assumptions: every out-pointer
// aims into the caller's source buffer, absent optional fields are zeroed,
// NULL out-pointers are skipped, and nothing is written when the header is
// invalid. The public docs say errors are < 0; AnyPSP reports its internal
// 0x800001xx codes instead, consistent with the rest of this codebase.
void gzip_get_info(CpuContext* ctx) {
    const uint32_t src = ctx->r[4];
    const uint32_t out_extra = ctx->r[5], out_name = ctx->r[6], out_comment = ctx->r[7];
    const uint32_t out_crc = ctx->r[8], out_data = ctx->r[9]; // $t0-$t1 (PSP EABI)
    const size_t n = available(ctx->mem, src);
    if (!n) { ctx->r[2] = kPointerError; return; }
    if ((out_extra && !valid_output(ctx->mem, out_extra, 4)) ||
        (out_name && !valid_output(ctx->mem, out_name, 4)) ||
        (out_comment && !valid_output(ctx->mem, out_comment, 4)) ||
        (out_crc && !valid_output(ctx->mem, out_crc, 2)) ||
        (out_data && !valid_output(ctx->mem, out_data, 4))) {
        ctx->r[2] = kPointerError; return;
    }
    Header header;
    const uint8_t* p = ctx->mem->host_ptr(src, n);
    if (!gzip_header(p, n, header)) { ctx->r[2] = kFormatError; return; }
    const auto put32 = [&](uint32_t addr, size_t offset) {
        if (addr) ctx->mem->write_u32(addr, offset ? src + static_cast<uint32_t>(offset) : 0u);
    };
    const auto put16 = [&](uint32_t addr, size_t offset) {
        if (addr) ctx->mem->write_u16(addr, offset ? static_cast<uint16_t>(p[offset] | (p[offset + 1] << 8)) : 0u);
    };
    put32(out_extra, header.extra);
    put32(out_name, header.name);
    put32(out_comment, header.comment);
    put16(out_crc, header.hcrc);
    put32(out_data, header.data);
    ctx->r[2] = 0;
}

// sceKernelGzipGetInfo() of the kernel, as documented by uOFW (utils.c): it also clears what it was asked for when
// there is an error, and gives the place of the extra field's length, not of the field. uOFW does not skip the two bytes
// of that length afterwards; the format needs it.
void kernel_gzip_get_info(CpuContext* ctx) {
    for (const uint32_t out : {ctx->r[5], ctx->r[6], ctx->r[7], ctx->r[9]}) {
        if (out != 0u && valid_output(ctx->mem, out, 4)) ctx->mem->write_u32(out, 0u);
    }
    if (ctx->r[8] != 0u && valid_output(ctx->mem, ctx->r[8], 2)) ctx->mem->write_u16(ctx->r[8], 0u);
    const uint32_t extra = ctx->r[5];
    gzip_get_info(ctx);
    if (ctx->r[2] != 0u || extra == 0u) return;
    if (const uint32_t field = ctx->mem->read_u32(extra); field != 0u) ctx->mem->write_u32(extra, field - 2u);
}

// sceZlibGetInfo(src, *cmf, *flg, *dictid, **data). Same public-source
// caveat as sceGzipGetInfo: the Vita kernel header documents the signature
// (0 on success, < 0 on error); AnyPSP uses its internal error codes.
// NULL out-pointers are skipped. dictid is the big-endian 32-bit field after
// a 2-byte zlib header when the FDICT flag (0x20) is set, else zero; data
// points at the first compressed byte inside the source buffer.
void zlib_get_info(CpuContext* ctx) {
    const uint32_t src = ctx->r[4];
    const uint32_t out_cmf = ctx->r[5], out_flg = ctx->r[6], out_dictid = ctx->r[7];
    const uint32_t out_data = ctx->r[8]; // $t0 (PSP EABI)
    const size_t n = available(ctx->mem, src);
    if (!n) { ctx->r[2] = kPointerError; return; }
    if ((out_cmf && !valid_output(ctx->mem, out_cmf, 1)) ||
        (out_flg && !valid_output(ctx->mem, out_flg, 1)) ||
        (out_dictid && !valid_output(ctx->mem, out_dictid, 4)) ||
        (out_data && !valid_output(ctx->mem, out_data, 4))) {
        ctx->r[2] = kPointerError; return;
    }
    Header header;
    const uint8_t* p = ctx->mem->host_ptr(src, n);
    if (!zlib_header(p, n, header)) { ctx->r[2] = kFormatError; return; }
    if (out_cmf) ctx->mem->write_u8(out_cmf, p[0]);
    if (out_flg) ctx->mem->write_u8(out_flg, p[1]);
    const bool has_dict = (p[1] & 0x20) != 0;
    if (out_dictid) ctx->mem->write_u32(out_dictid, has_dict
        ? (static_cast<uint32_t>(p[2]) << 24) | (static_cast<uint32_t>(p[3]) << 16) |
          (static_cast<uint32_t>(p[4]) << 8) | p[5]
        : 0u);
    if (out_data) ctx->mem->write_u32(out_data, src + static_cast<uint32_t>(header.data));
    ctx->r[2] = 0;
}

/// `kernel_api` selects the UtilsForKernel form, whose fourth argument receives
/// the address after the consumed input (PSPSDK psputilsforkernel.h).
void decompress(CpuContext* ctx, int window_bits, bool kernel_api = false) {
    // PPSSPP's sceDeflt HLE (the only public implementation with the real
    // NIDs) writes CRC32 of the decompressed data through the fourth
    // argument for all three window-bit variants, which this mirrors. The
    // Vita kernel header documents Adler-32 for its separate
    // ksceZlibDecompress kernel API; that convention is not applied here.
    const uint32_t dest = ctx->r[4], capacity = ctx->r[5], src = ctx->r[6], checksum = ctx->r[7];
    if (capacity > 0x7fffffffu) { ctx->r[2] = kSizeError; return; }
    const size_t input_size = available(ctx->mem, src);
    if (!input_size || !valid_output(ctx->mem, dest, capacity) ||
        (checksum && !valid_output(ctx->mem, checksum, 4))) {
        ctx->r[2] = kPointerError; return;
    }
    const uint8_t* input = ctx->mem->host_ptr(src, input_size);
    std::vector<uint8_t> output(std::max<uint32_t>(capacity, 1));
    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(input);
    stream.avail_in = static_cast<uInt>(input_size);
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    if (inflateInit2(&stream, window_bits) != Z_OK) { ctx->r[2] = kFormatError; return; }
    const int status = inflate(&stream, Z_FINISH);
    const size_t produced = stream.total_out;
    const size_t consumed = stream.total_in;
    const bool too_large = produced > capacity ||
        ((status == Z_BUF_ERROR || status == Z_OK) && stream.avail_out == 0);
    inflateEnd(&stream);
    if (status != Z_STREAM_END || too_large) {
        ctx->r[2] = too_large ? kSizeError : kFormatError;
        return;
    }
    if (produced) ctx->mem->write_block(dest, output.data(), produced);
    if (checksum && kernel_api) ctx->mem->write_u32(checksum, src + static_cast<uint32_t>(consumed));
    else if (checksum) ctx->mem->write_u32(checksum, static_cast<uint32_t>(crc32(0, output.data(), static_cast<uInt>(produced))));
    ctx->r[2] = static_cast<uint32_t>(produced);
}

void raw_decompress(CpuContext* ctx) { decompress(ctx, -15); }
void zlib_decompress(CpuContext* ctx) { decompress(ctx, 15); }
void gzip_decompress(CpuContext* ctx) { decompress(ctx, 31); }
void kernel_deflate_decompress(CpuContext* ctx) { decompress(ctx, -15, true); }
void kernel_gzip_decompress(CpuContext* ctx) { decompress(ctx, 31, true); }
void gzip_valid(CpuContext* ctx) { header_query(ctx, true, 0); }
void zlib_valid(CpuContext* ctx) { header_query(ctx, false, 0); }
void gzip_data(CpuContext* ctx) { header_query(ctx, true, 1); }
void zlib_data(CpuContext* ctx) { header_query(ctx, false, 1); }
void gzip_name(CpuContext* ctx) { header_query(ctx, true, 2); }
void gzip_comment(CpuContext* ctx) { header_query(ctx, true, 3); }

} // namespace

void register_sce_deflt(nid::NidRegistry& reg) {
    reg.register_by_name("sceDeflt", "sceDeflateDecompress", &raw_decompress, true);
    reg.register_by_name("sceDeflt", "sceZlibDecompress", &zlib_decompress, true);
    reg.register_by_name("sceDeflt", "sceGzipDecompress", &gzip_decompress, true);
    reg.register_by_name("sceDeflt", "sceGzipIsValid", &gzip_valid, true);
    reg.register_by_name("sceDeflt", "sceZlibIsValid", &zlib_valid, true);
    reg.register_by_name("sceDeflt", "sceGzipGetCompressedData", &gzip_data, true);
    reg.register_by_name("sceDeflt", "sceZlibGetCompressedData", &zlib_data, true);
    reg.register_by_name("sceDeflt", "sceGzipGetName", &gzip_name, true);
    reg.register_by_name("sceDeflt", "sceGzipGetComment", &gzip_comment, true);
    reg.register_by_name("sceDeflt", "sceGzipGetInfo", &gzip_get_info, true);
    reg.register_by_name("sceDeflt", "sceZlibGetInfo", &zlib_get_info, true);
    reg.register_by_name("UtilsForKernel", "sceKernelDeflateDecompress", &kernel_deflate_decompress, true);
    reg.register_by_name("UtilsForKernel", "sceKernelGzipDecompress", &kernel_gzip_decompress, true);
    reg.register_by_name("UtilsForKernel", "sceKernelGzipIsValid", &gzip_valid, true);
    reg.register_handler("UtilsForKernel", 0xB0E9C31Fu, "sceKernelGzipGetInfo", &kernel_gzip_get_info, true);
    reg.register_by_name("UtilsForKernel", "sceKernelGzipGetCompressedData", &gzip_data, true);
    reg.register_by_name("UtilsForKernel", "sceKernelGzipGetName", &gzip_name, true);
    reg.register_by_name("UtilsForKernel", "sceKernelGzipGetComment", &gzip_comment, true);
}

} // namespace anypsp::prx
