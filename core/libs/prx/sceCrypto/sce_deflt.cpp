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
    for (const auto& range : {std::pair{USER_RAM_BASE, USER_RAM_SIZE},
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
    size_t data = 0, name = 0, comment = 0;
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

void decompress(CpuContext* ctx, int window_bits) {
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
    const bool too_large = produced > capacity ||
        ((status == Z_BUF_ERROR || status == Z_OK) && stream.avail_out == 0);
    inflateEnd(&stream);
    if (status != Z_STREAM_END || too_large) {
        ctx->r[2] = too_large ? kSizeError : kFormatError;
        return;
    }
    if (produced) ctx->mem->write_block(dest, output.data(), produced);
    if (checksum) ctx->mem->write_u32(checksum, static_cast<uint32_t>(crc32(0, output.data(), static_cast<uInt>(produced))));
    ctx->r[2] = static_cast<uint32_t>(produced);
}

void raw_decompress(CpuContext* ctx) { decompress(ctx, -15); }
void zlib_decompress(CpuContext* ctx) { decompress(ctx, 15); }
void gzip_decompress(CpuContext* ctx) { decompress(ctx, 31); }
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
    reg.register_by_name("sceDeflt", "sceGzipGetInfo", nullptr, false);
    reg.register_by_name("sceDeflt", "sceZlibGetInfo", nullptr, false);
}

} // namespace anypsp::prx
