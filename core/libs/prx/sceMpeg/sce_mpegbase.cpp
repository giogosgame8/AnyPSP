// Conversion of the video decoder's pictures to RGB (mpegbase.prx).
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kInvalidSize = 0x80000104u;
constexpr uint32_t kMaxMacroblocks = 64; // per direction; enough for everything the PSP can decode

using Buffers = std::array<uint32_t, 8>;

/// Sizes of the eight buffers. The first of each pair has the odd column when there is one.
Buffers decoder_plane_sizes(uint32_t width, uint32_t height) {
    const uint32_t first = (width + 1) / 2 * height * 128, second = width / 2 * height * 128;
    return {first, second, first, second, first / 2, second / 2, first / 2, second / 2};
}

/// Calls `visit(buffer, offset, row, column)` for every 16 bytes, in the order of the buffers:
/// columns of 16 bytes, whose lines alternate between two buffers.
template <typename Visit>
void for_each_strip(uint32_t width, uint32_t rows, Visit visit) {
    std::array<uint32_t, 4> offsets{};
    for (uint32_t column = 0; column < width; ++column) {
        for (uint32_t row = 0; row < rows; ++row) {
            const uint32_t buffer = column % 2 + row % 2 * 2;
            visit(buffer, offsets[buffer], row, column * 16);
            offsets[buffer] += 16;
        }
    }
}

struct Frame {
    uint32_t width = 0, height = 0; // in macroblocks
    bool one_field = false;
    media::Picture picture;
};

std::optional<Frame> read_decoder_planes(const GuestMemory& memory, uint32_t address) {
    if (!guest_range_valid(&memory, address, 48)) return std::nullopt;
    Frame frame;
    frame.height = memory.read_u32(address);
    frame.width = memory.read_u32(address + 4);
    frame.one_field = memory.read_u32(address + 8) != 0;
    if (frame.width == 0 || frame.height == 0 || frame.width > kMaxMacroblocks || frame.height > kMaxMacroblocks) {
        return std::nullopt;
    }
    Buffers parts{};
    for (uint32_t i = 0; i < parts.size(); ++i) parts[i] = memory.read_u32(address + 16 + i * 4);
    auto picture = read_decoder_parts(memory, frame.width, frame.height, parts);
    if (!picture) return std::nullopt;
    frame.picture = std::move(*picture);
    return frame;
}

/// Every second line of a picture.
media::Picture take_field(const media::Picture& picture, int first) {
    media::Picture field;
    field.width = picture.width;
    field.height = picture.height / 2;
    field.chroma_width = picture.chroma_width;
    field.chroma_height = picture.chroma_height / 2;
    const auto copy = [&](const std::vector<uint8_t>& in, std::vector<uint8_t>& out, int width, int height) {
        out.reserve(static_cast<size_t>(width) * height);
        for (int row = 0; row < height; ++row) {
            const auto line = in.begin() + static_cast<std::ptrdiff_t>(row * 2 + first) * width;
            out.insert(out.end(), line, line + width);
        }
    };
    copy(picture.y, field.y, field.width, field.height);
    copy(picture.cb, field.cb, field.chroma_width, field.chroma_height);
    copy(picture.cr, field.cr, field.chroma_width, field.chroma_height);
    return field;
}

/// With a second target, the even lines go to the first and the odd ones to the second.
bool convert(GuestMemory& memory, uint32_t target, uint32_t second, uint32_t stride, const Frame& frame,
             const PictureArea& area) {
    const uint32_t format = mpegbase_pixel_format();
    if (second == 0 && !frame.one_field) return write_picture(memory, target, stride, format, frame.picture, area);
    const PictureArea half{area.x, area.y / 2, area.width, area.height / 2};
    if (second == 0) {
        return write_picture(memory, target, stride * 2, format, take_field(frame.picture, 0), half);
    }
    // The first field ends up on top when both have the same target.
    return (frame.one_field || write_picture(memory, second, stride, format, take_field(frame.picture, 1), half)) &&
           write_picture(memory, target, stride, format, take_field(frame.picture, 0), half);
}

/// The length of a line, for calls that give none. As in PPSSPP.
constexpr uint32_t kUsualStride = 512;
uint32_t g_stride = kUsualStride;
uint32_t stride_or_default(uint32_t stride) { return stride ? stride : g_stride; }

void sceMpegBaseInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscInit(CpuContext* ctx) {
    g_stride = ctx->r[4] ? ctx->r[4] : kUsualStride;
    ctx->r[2] = 0;
}

/// The same with a table of 22 bytes that says how colors become RGB, which the PSP's video player brings along. As in
/// PPSSPP only the width counts: how the table is laid out is not known, so the usual colors are used.
void csc_init_with_table(CpuContext* ctx) {
    constexpr uint32_t kTableSize = 22;
    sceMpegBaseCscInit(ctx);
    if (!guest_range_valid(ctx->mem, ctx->r[5], kTableSize)) ctx->r[2] = kMpegInvalidValue;
}

void sceMpegBaseCscSetPixelMode(CpuContext* ctx) {
    ctx->r[2] = kMpegInvalidValue;
    if (ctx->r[4] > 3) return;
    // Unlike elsewhere, mode 0 has 32 bits (pspautotests video/mpeg/cscmirror). The 16-bit ones follow.
    mpegbase_pixel_format() = (ctx->r[4] + 3) % 4;
    ctx->r[2] = 0;
}

void convert_area(CpuContext* ctx, uint32_t stride, uint32_t planes, std::optional<PictureArea> area) {
    stride = stride_or_default(stride);
    ctx->r[2] = kMpegInvalidValue;
    const auto frame = read_decoder_planes(*ctx->mem, planes);
    if (!frame) return;
    if (!area) area = PictureArea{0, 0, frame->picture.width, frame->picture.height};
    area->width = std::min<int>(area->width, static_cast<int>(std::min<uint32_t>(stride, 0x7FFF)));
    if (convert(*ctx->mem, ctx->r[4], ctx->r[5], stride, *frame, *area)) ctx->r[2] = 0;
}
/// (target, second target, stride, planes)
void sceMpegBaseCscAvc(CpuContext* ctx) { convert_area(ctx, ctx->r[6], ctx->r[7], std::nullopt); }
/// (target, second target, area in macroblocks, stride, planes)
void sceMpegBaseCscAvcRange(CpuContext* ctx) {
    const uint32_t range = ctx->r[6];
    ctx->r[2] = kMpegInvalidValue;
    if (!guest_range_valid(ctx->mem, range, 16)) return;
    std::array<uint32_t, 4> values{};
    for (uint32_t i = 0; i < 4; ++i) {
        values[i] = ctx->mem->read_u32(range + i * 4);
        if (values[i] > kMaxMacroblocks) return;
    }
    convert_area(ctx, ctx->r[7], ctx->r[8],
                 PictureArea{static_cast<int>(values[0] * 16), static_cast<int>(values[1] * 16),
                             static_cast<int>(values[2] * 16), static_cast<int>(values[3] * 16)});
}

/// The motion JPEG decoder's pictures have plain planes, with all even lines before all odd ones:
/// two for brightness, then blue and red of the even lines, and of the odd ones.
void sceMpegBaseCscVme(CpuContext* ctx) {
    const uint32_t stride = stride_or_default(ctx->r[6]), planes = ctx->r[7];
    ctx->r[2] = kMpegInvalidValue;
    if (!guest_range_valid(ctx->mem, planes, 40)) return;
    const GuestMemory& memory = *ctx->mem;
    Frame frame;
    frame.height = memory.read_u32(planes);
    frame.width = memory.read_u32(planes + 4);
    if (frame.width == 0 || frame.height == 0 || frame.width > kMaxMacroblocks || frame.height > kMaxMacroblocks) return;
    media::Picture& picture = frame.picture;
    picture.width = static_cast<int>(frame.width * 16);
    picture.height = static_cast<int>(frame.height * 16);
    picture.chroma_width = picture.width / 2;
    picture.chroma_height = picture.height / 2;
    const auto read = [&](std::vector<uint8_t>& out, uint32_t width, uint32_t rows, uint32_t even, uint32_t odd) {
        const uint32_t size = width * rows / 2;
        if (!guest_range_valid(&memory, even, size) || !guest_range_valid(&memory, odd, size)) return false;
        const uint8_t* const fields[2] = {memory.host_ptr(even, size), memory.host_ptr(odd, size)};
        out.resize(static_cast<size_t>(size) * 2);
        for (uint32_t row = 0; row < rows; ++row) {
            std::memcpy(out.data() + static_cast<size_t>(row) * width, fields[row % 2] + row / 2 * width, width);
        }
        return true;
    };
    const auto plane = [&](uint32_t index) { return memory.read_u32(planes + 16 + index * 4); };
    const uint32_t width = frame.width * 16, height = frame.height * 16;
    if (!read(picture.y, width, height, plane(0), plane(1)) ||
        !read(picture.cb, width / 2, height / 2, plane(2), plane(4)) ||
        !read(picture.cr, width / 2, height / 2, plane(3), plane(5))) {
        return;
    }
    // Each field has its own colors, so they are converted one by one.
    const uint32_t bytes = bytes_per_pixel(mpegbase_pixel_format());
    const uint32_t target = ctx->r[4], second = ctx->r[5];
    const PictureArea area{0, 0, static_cast<int>(std::min(width, stride)), picture.height / 2};
    const uint32_t odd_target = second ? second : target + stride * bytes, step = second ? stride : stride * 2;
    if (write_picture(*ctx->mem, odd_target, step, mpegbase_pixel_format(), take_field(picture, 1), area) &&
        write_picture(*ctx->mem, target, step, mpegbase_pixel_format(), take_field(picture, 0), area)) {
        ctx->r[2] = 0;
    }
}

/// Copies those buffers that belong to the fields in `flags`: 1 for even lines, 2 for odd ones.
template <size_t N>
void copy_planes(CpuContext* ctx, const std::array<uint32_t, N>& sizes, uint32_t even, uint32_t odd) {
    GuestMemory& memory = *ctx->mem;
    const uint32_t target = ctx->r[4], source = ctx->r[5], flags = ctx->r[6];
    const uint32_t wanted = ((flags & 1u) ? even : 0u) | ((flags & 2u) ? odd : 0u);
    for (uint32_t i = 0; i < N; ++i) {
        if ((wanted >> i & 1u) == 0 || sizes[i] == 0) continue;
        const uint32_t to = memory.read_u32(target + 16 + i * 4), from = memory.read_u32(source + 16 + i * 4);
        if (!guest_range_valid(&memory, to, sizes[i]) || !guest_range_valid(&memory, from, sizes[i])) {
            ctx->r[2] = kMpegInvalidValue;
            return;
        }
        std::memmove(memory.host_ptr(to, sizes[i]), memory.host_ptr(from, sizes[i]), sizes[i]);
    }
    ctx->r[2] = 0;
}

void sceMpegBaseYCrCbCopy(CpuContext* ctx) {
    ctx->r[2] = kMpegInvalidValue;
    if (!guest_range_valid(ctx->mem, ctx->r[4], 48) || !guest_range_valid(ctx->mem, ctx->r[5], 48)) return;
    // In pixels here, not in macroblocks as for the conversion.
    const uint32_t height = ctx->mem->read_u32(ctx->r[5]), width = ctx->mem->read_u32(ctx->r[5] + 4);
    if (width > kMaxMacroblocks * 16 || height > kMaxMacroblocks * 16) {
        ctx->r[2] = kInvalidSize;
        return;
    }
    copy_planes(ctx, decoder_plane_sizes((width + 15) / 16, (height + 15) / 16), 0b00110011u, 0b11001100u);
}
void sceMpegBaseYCrCbCopyVme(CpuContext* ctx) {
    ctx->r[2] = kMpegInvalidValue;
    if (!guest_range_valid(ctx->mem, ctx->r[4], 40) || !guest_range_valid(ctx->mem, ctx->r[5], 40)) return;
    const uint32_t height = ctx->mem->read_u32(ctx->r[5]), width = ctx->mem->read_u32(ctx->r[5] + 4);
    constexpr uint32_t kMaxPixels = kMaxMacroblocks * 16;
    if (width > kMaxPixels || height > kMaxPixels) {
        ctx->r[2] = kInvalidSize;
        return;
    }
    // The hardware's buffers have some room at the end of each line.
    const uint32_t padding = (width & 0x7Fu) == 0x50u ? 48u : 32u;
    const uint32_t luma = (width + padding) * height / 2, chroma = luma / 4;
    copy_planes(ctx, std::array<uint32_t, 6>{luma, luma, chroma, chroma, chroma, chroma}, 0b001101u, 0b110010u);
}

/// Memory of the video decoder's own processor, at address 0 for it.
constexpr uint32_t kDecoderMemorySize = 0x200000u;
std::vector<uint8_t> g_decoder_memory;
bool g_decoder_packet = false; // copied since the last one was taken

/// A list of copies: source, target, next entry, size. Programs with a video format of their own
/// put their data into the decoder's memory with it.
void sceMpegBasePESpacketCopy(CpuContext* ctx) {
    uint32_t entry = ctx->r[4];
    ctx->r[2] = kMpegInvalidValue;
    constexpr int kMaxEntries = 4096;
    for (int i = 0; entry != 0 && i < kMaxEntries; ++i) {
        if (!guest_range_valid(ctx->mem, entry, 16)) return;
        const uint32_t from = ctx->mem->read_u32(entry), to = ctx->mem->read_u32(entry + 4);
        const uint32_t size = ctx->mem->read_u32(entry + 12) & 0xFFFu;
        if (size != 0) {
            if (!guest_range_valid(ctx->mem, from, size)) return;
            const uint8_t* const source = ctx->mem->host_ptr(from, size);
            if (to < kDecoderMemorySize && size <= kDecoderMemorySize - to) {
                g_decoder_memory.resize(kDecoderMemorySize);
                std::memcpy(g_decoder_memory.data() + to, source, size);
                g_decoder_packet = true;
            } else if (guest_range_valid(ctx->mem, to, size)) {
                std::memmove(ctx->mem->host_ptr(to, size), source, size);
            } else {
                return;
            }
        }
        entry = ctx->mem->read_u32(entry + 8);
    }
    ctx->r[2] = 0;
}

} // namespace

std::span<const uint8_t> take_decoder_packet(uint32_t size) {
    // The first of the two buffers for encoded data, where homebrew players for PMP videos put
    // theirs. The address of the second one is not known.
    constexpr uint32_t kFirstBuffer = 0x4A000u;
    if (!g_decoder_packet || size > kDecoderMemorySize - kFirstBuffer) return {};
    g_decoder_packet = false;
    return std::span(g_decoder_memory).subspan(kFirstBuffer, size);
}

std::optional<media::Picture> read_decoder_parts(const GuestMemory& memory, uint32_t width, uint32_t height,
                                                 const std::array<uint32_t, 8>& parts) {
    if (width == 0 || height == 0 || width > kMaxMacroblocks || height > kMaxMacroblocks) return std::nullopt;
    const Buffers sizes = decoder_plane_sizes(width, height);
    std::array<const uint8_t*, 8> planes{};
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t plane = parts[i];
        if (sizes[i] == 0) continue;
        if (!guest_range_valid(&memory, plane, sizes[i])) return std::nullopt;
        planes[i] = memory.host_ptr(plane, sizes[i]);
    }
    media::Picture picture;
    picture.width = static_cast<int>(width * 16);
    picture.height = static_cast<int>(height * 16);
    picture.chroma_width = picture.width / 2;
    picture.chroma_height = picture.height / 2;
    const size_t luma = static_cast<size_t>(picture.width) * picture.height;
    picture.y.resize(luma);
    picture.cb.resize(luma / 4);
    picture.cr.resize(luma / 4);
    for_each_strip(width, height * 16, [&](uint32_t buffer, uint32_t offset, uint32_t row, uint32_t x) {
        std::memcpy(picture.y.data() + static_cast<size_t>(row) * picture.width + x, planes[buffer] + offset, 16);
    });
    for_each_strip(width, height * 8, [&](uint32_t buffer, uint32_t offset, uint32_t row, uint32_t x) {
        const uint8_t* const in = planes[4 + buffer] + offset;
        const size_t at = static_cast<size_t>(row) * picture.chroma_width + x / 2;
        for (size_t i = 0; i < 8; ++i) {
            picture.cb[at + i] = in[i * 2];
            picture.cr[at + i] = in[i * 2 + 1];
        }
    });
    return picture;
}

std::array<uint32_t, 8> write_decoder_planes(GuestMemory& memory, uint32_t address, uint32_t size,
                                             const media::Picture& picture) {
    const auto width = static_cast<uint32_t>(picture.width + 15) / 16, height = static_cast<uint32_t>(picture.height + 15) / 16;
    const Buffers sizes = decoder_plane_sizes(width, height);
    Buffers buffers{};
    uint32_t total = 0;
    for (const uint32_t bytes : sizes) total += bytes;
    if (total > size || !guest_range_valid(&memory, address, total)) return buffers;
    std::array<uint8_t*, 8> out{};
    for (uint32_t i = 0, at = address; i < 8; ++i) {
        buffers[i] = at;
        if (sizes[i]) out[i] = memory.host_ptr(at, sizes[i]);
        at += sizes[i];
    }
    // Lines and columns after the picture's end repeat its last ones.
    const auto sample = [](const std::vector<uint8_t>& plane, int w, int h, uint32_t x, uint32_t y) {
        if (plane.empty()) return uint8_t{128};
        const int row = std::min(static_cast<int>(y), h - 1), column = std::min(static_cast<int>(x), w - 1);
        return plane[static_cast<size_t>(row) * w + column];
    };
    for_each_strip(width, height * 16, [&](uint32_t buffer, uint32_t offset, uint32_t row, uint32_t x) {
        for (uint32_t i = 0; i < 16; ++i) {
            out[buffer][offset + i] = sample(picture.y, picture.width, picture.height, x + i, row);
        }
    });
    for_each_strip(width, height * 8, [&](uint32_t buffer, uint32_t offset, uint32_t row, uint32_t x) {
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t column = x / 2 + i;
            uint8_t* const pair = out[4 + buffer] + offset + i * 2;
            pair[0] = sample(picture.cb, picture.chroma_width, picture.chroma_height, column, row);
            pair[1] = sample(picture.cr, picture.chroma_width, picture.chroma_height, column, row);
        }
    });
    return buffers;
}

void register_sce_mpegbase(nid::NidRegistry& reg) {
    g_stride = kUsualStride;
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscInit", &sceMpegBaseCscInit, true);
    for (const char* library : {"sceMpegbase", "sceMpegbase_driver"}) {
        reg.register_handler(library, 0xAC9E717Eu, std::string(library) + "_AC9E717E", &csc_init_with_table, true);
    }
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscAvc", &sceMpegBaseCscAvc, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscAvcRange", &sceMpegBaseCscAvcRange, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscVme", &sceMpegBaseCscVme, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseYCrCbCopy", &sceMpegBaseYCrCbCopy, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseYCrCbCopyVme", &sceMpegBaseYCrCbCopyVme, true);
    reg.register_by_name("sceMpegbase", "sceMpegBasePESpacketCopy", &sceMpegBasePESpacketCopy, true);
    reg.register_handler("sceMpegbase", 0x0530BE4Eu, "sceMpegBaseCscChangePixelFormat", &sceMpegBaseCscSetPixelMode, true);
    reg.register_handler("sceMpegbase_driver", 0x0530BE4Eu, "sceMpegBaseCscChangePixelFormat", &sceMpegBaseCscSetPixelMode, true);
    reg.register_handler("sceMpegbase_driver", 0x27A2982Fu, "sceMpegBaseInit", &sceMpegBaseInit, true);
}

} // namespace anypsp::prx
