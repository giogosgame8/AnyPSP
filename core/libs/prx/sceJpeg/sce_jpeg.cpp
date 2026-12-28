// JPEG pictures. The rules and error codes were recorded on PSPs by pspautotests jpeg/.
#include "libs/prx/guest_call.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/decoders.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <optional>
#include <span>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kDataTooShort = 0x80650004u, kBadBuffer = 0x80650010u, kBadChroma = 0x80650013u;
constexpr uint32_t kUnsupportedColor = 0x80650016u, kBadSize = 0x80650020u, kNotJpeg = 0x80650023u;
constexpr uint32_t kBadState = 0x80650039u, kBufferTooSmall = 0x80650041u, kAlreadyStarted = 0x80650042u;
constexpr uint32_t kNullPointer = 0x80650051u;
constexpr uint32_t kNotStarted = 0x80000001u, kBadAddress = 0x80000023u, kBadPointer = 0x80000103u;

constexpr uint32_t kChroma1x1 = 0x20101u, kChroma2x1 = 0x20201u, kChroma2x2 = 0x20202u;

struct Decoder {
    bool started = false, created = false;
    int32_t width = 0, height = 0; // the largest picture; they outlive the decoder
};
Decoder g_decoder;

/// Decoding and converting let other threads run. The duration is an estimate.
void finish(CpuContext* ctx, uint32_t result, uint32_t pixels = 0) {
    constexpr uint64_t kShortest = 200, kPixelsPerMicrosecond = 20;
    if (guest_runtime_active() && guest_wait_error() == 0u) {
        guest_delay_us(ctx, kShortest + pixels / kPixelsPerMicrosecond);
    }
    ctx->r[2] = result;
}

// ---- Reading a file

struct Jpeg {
    uint32_t error = 0;
    std::span<const uint8_t> data;
    uint32_t width = 0, height = 0;

    uint32_t pixels() const { return width * height; }
    uint32_t planes_size() const { return pixels() + pixels() / 2; }
    uint32_t size_code() const { return width << 16 | height; }
};

/// Looks at the header of the picture at ($a0, $a1).
Jpeg read_header(const CpuContext* ctx) {
    const uint32_t address = ctx->r[4], size = ctx->r[5];
    if (address == 0) return {kNotJpeg};
    if (size == 0) return {kDataTooShort};
    if (!guest_range_valid(ctx->mem, address, size)) return {kBadAddress};
    Jpeg jpeg;
    jpeg.data = {ctx->mem->host_ptr(address, size), size};
    const auto& data = jpeg.data;
    const auto read_u16 = [&](size_t at) { return static_cast<uint32_t>(data[at] << 8 | data[at + 1]); };
    if (size < 4 || read_u16(0) != 0xFFD8u) return {kNotJpeg};
    for (size_t at = 2; at + 4 <= size && data[at] == 0xFF;) {
        const uint8_t marker = data[at + 1];
        const size_t length = read_u16(at + 2);
        const bool is_frame = marker >= 0xC0 && marker <= 0xC2;
        if (is_frame && at + 19 <= size) {
            jpeg.height = read_u16(at + 5);
            jpeg.width = read_u16(at + 7);
            const bool three_colors = data[at + 9] == 3;
            const bool half_size_color = data[at + 11] == 0x22 && data[at + 14] == 0x11 && data[at + 17] == 0x11;
            if (!three_colors || !half_size_color) return {kUnsupportedColor};
            return jpeg.pixels() != 0 ? jpeg : Jpeg{kNotJpeg};
        }
        at += 2 + length;
    }
    return {kNotJpeg};
}

// ---- Colors

/// JPEG uses the full range of BT.601.
uint32_t to_rgb(int y, int cb, int cr) {
    constexpr int kOne = 1 << 16, kHalf = kOne / 2;
    const int light = y * kOne + kHalf;
    cb -= 128;
    cr -= 128;
    const auto clamp = [](int value) { return static_cast<uint32_t>(std::clamp(value >> 16, 0, 255)); };
    const uint32_t red = clamp(light + 91881 * cr), green = clamp(light - 22554 * cb - 46802 * cr);
    return red | green << 8 | clamp(light + 116130 * cb) << 16;
}

struct Planes {
    uint32_t width = 0, height = 0;
    uint32_t color_shift_x = 1, color_shift_y = 1; // colors have fewer samples than brightness
};

/// Reads from guest memory that may end before the picture does.
class PlaneReader {
public:
    PlaneReader(const GuestMemory& memory, uint32_t address) : memory_(memory), address_(address) {}
    void read(uint32_t offset, std::vector<uint8_t>& line) const {
        std::fill(line.begin(), line.end(), uint8_t{0});
        if (address_ != 0 && guest_range_valid(&memory_, address_ + offset, line.size())) {
            memory_.read_block(address_ + offset, line.data(), line.size());
        }
    }

private:
    const GuestMemory& memory_;
    uint32_t address_;
};

/// Converts planes in memory to 32-bit pixels. The color values are kept within the given limits.
bool convert(GuestMemory& memory, uint32_t target, uint32_t source, const Planes& planes, uint32_t stride,
             int lowest_color, int highest_cr) {
    const uint32_t width = planes.width, brightness = width * planes.height;
    const uint32_t color_width = width >> planes.color_shift_x;
    const uint32_t color_size = brightness >> (planes.color_shift_x + planes.color_shift_y);
    const PlaneReader reader(memory, source);
    std::vector<uint8_t> y(width), cb(std::max(color_width, 1u)), cr(cb.size());
    std::vector<uint32_t> pixels(width);
    for (uint32_t row = 0; row < std::max(planes.height, 1u); ++row) {
        const uint32_t color_row = brightness + (row >> planes.color_shift_y) * color_width;
        reader.read(row * width, y);
        reader.read(color_row, cb);
        reader.read(color_row + color_size, cr);
        for (uint32_t x = 0; x < width; ++x) {
            const size_t color = std::min<size_t>(x >> planes.color_shift_x, cb.size() - 1);
            pixels[x] = to_rgb(y[x], std::max<int>(cb[color], lowest_color),
                               std::clamp<int>(cr[color], lowest_color, highest_cr));
        }
        const uint32_t address = target + row * stride * 4u, bytes = width * 4u;
        if (bytes == 0 || (row != 0 && address < target)) break; // a negative stride would hit other data
        if (!guest_range_valid(&memory, address, bytes)) return false;
        memory.write_block(address, pixels.data(), bytes);
    }
    return true;
}

// ---- The decoder

void sceJpegInitMJpeg(CpuContext* ctx) {
    if (g_decoder.started) {
        ctx->r[2] = kAlreadyStarted;
        return;
    }
    g_decoder.started = true;
    finish(ctx, 0);
}
void sceJpegFinishMJpeg(CpuContext* ctx) {
    if (!g_decoder.started || g_decoder.created) {
        ctx->r[2] = kBadState;
        return;
    }
    g_decoder.started = false;
    finish(ctx, 0);
}
void sceJpegCreateMJpeg(CpuContext* ctx) {
    constexpr int32_t kWidest = 1024;
    const auto width = static_cast<int32_t>(ctx->r[4]), height = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = kBadState;
    if (!g_decoder.started || g_decoder.created) return;
    ctx->r[2] = kBadSize;
    if (width > kWidest) return;
    g_decoder.created = true;
    g_decoder.width = width;
    g_decoder.height = height;
    ctx->r[2] = 0;
}
void sceJpegDeleteMJpeg(CpuContext* ctx) {
    ctx->r[2] = g_decoder.created ? 0 : kBadState;
    g_decoder.created = false;
}

void sceJpegGetOutputInfo(CpuContext* ctx) {
    const Jpeg jpeg = read_header(ctx);
    if (jpeg.error == kBadAddress) {
        ctx->r[2] = jpeg.error;
        return;
    }
    if (jpeg.error == 0 && guest_range_valid(ctx->mem, ctx->r[6], 4)) ctx->mem->write_u32(ctx->r[6], kChroma2x2);
    finish(ctx, jpeg.error ? jpeg.error : jpeg.planes_size());
}

/// (data, size, target, mode): decodes to 32-bit pixels.
void sceJpegDecodeMJpeg(CpuContext* ctx) {
    const Jpeg jpeg = read_header(ctx);
    if (jpeg.error == kBadAddress) {
        ctx->r[2] = jpeg.error;
        return;
    }
    const uint32_t target = ctx->r[6];
    uint32_t error = jpeg.error;
    if (!error && (g_decoder.width < static_cast<int32_t>(jpeg.width) ||
                   g_decoder.height < static_cast<int32_t>(jpeg.height))) {
        error = kBadSize;
    }
    if (!error && !g_decoder.started) error = kNotStarted;
    if (!error && target == 0) error = kBadPointer;
    if (error) {
        finish(ctx, error);
        return;
    }
    const auto picture = media::decode_jpeg(jpeg.data);
    if (!picture || picture->cb.empty()) {
        finish(ctx, kNotJpeg);
        return;
    }
    std::vector<uint32_t> pixels(static_cast<size_t>(picture->width));
    for (int row = 0; row < picture->height; ++row) {
        const size_t line = static_cast<size_t>(row) * picture->width;
        const size_t color_line = static_cast<size_t>(row / 2) * picture->chroma_width;
        for (size_t x = 0; x < pixels.size(); ++x) {
            pixels[x] = to_rgb(picture->y[line + x], picture->cb[color_line + x / 2], picture->cr[color_line + x / 2]);
        }
        const uint32_t address = target + static_cast<uint32_t>(row * g_decoder.width) * 4u;
        if (!guest_range_valid(ctx->mem, address, pixels.size() * 4)) {
            finish(ctx, kBadPointer);
            return;
        }
        ctx->mem->write_block(address, pixels.data(), pixels.size() * 4);
    }
    finish(ctx, jpeg.size_code(), jpeg.pixels());
}

/// (data, size, target, target size, mode): decodes to one plane for brightness and two for color.
void decode_planes(CpuContext* ctx, bool successively) {
    const uint32_t target = ctx->r[6], size = ctx->r[7];
    if (ctx->r[4] == 0 && !successively) {
        ctx->r[2] = kNullPointer;
        return;
    }
    const Jpeg jpeg = read_header(ctx);
    if (jpeg.error == kBadAddress || static_cast<int32_t>(size) < 0) {
        ctx->r[2] = kBadAddress;
        return;
    }
    uint32_t error = jpeg.error;
    if (!error && size < jpeg.planes_size()) error = kBufferTooSmall;
    if (!error && target == 0 && successively) error = kBadBuffer;
    if (!error && target != 0 && !guest_range_valid(ctx->mem, target, jpeg.planes_size())) error = kBadBuffer;
    if (error) {
        finish(ctx, error);
        return;
    }
    const auto picture = media::decode_jpeg(jpeg.data);
    if (!picture || picture->cb.empty()) {
        finish(ctx, kNotJpeg);
        return;
    }
    if (target != 0) {
        const uint32_t color_width = jpeg.width / 2, color_height = jpeg.height / 2;
        const uint32_t cb = target + jpeg.pixels(), cr = cb + jpeg.pixels() / 4;
        ctx->mem->write_block(target, picture->y.data(), picture->y.size());
        for (uint32_t row = 0; row < color_height; ++row) {
            const size_t line = static_cast<size_t>(row) * picture->chroma_width;
            ctx->mem->write_block(cb + row * color_width, picture->cb.data() + line, color_width);
            ctx->mem->write_block(cr + row * color_width, picture->cr.data() + line, color_width);
        }
    }
    finish(ctx, jpeg.size_code(), jpeg.pixels());
}
void sceJpegDecodeMJpegYCbCr(CpuContext* ctx) { decode_planes(ctx, false); }
void sceJpegDecodeMJpegYCbCrSuccessively(CpuContext* ctx) { decode_planes(ctx, true); }

// ---- Converting planes

/// (target, planes, width << 16 | height, stride, color layout)
void sceJpegCsc(CpuContext* ctx) {
    const uint32_t target = ctx->r[4], source = ctx->r[5], size = ctx->r[6], stride = ctx->r[7];
    if (target == 0 || source == 0) {
        ctx->r[2] = kNullPointer;
        return;
    }
    Planes planes{size >> 16, size & 0xFFFFu};
    switch (ctx->r[8] & 0xFFFFFu) {
    case kChroma2x2: break;
    case kChroma2x1: planes.color_shift_y = 0; break;
    case kChroma1x1: planes.color_shift_x = planes.color_shift_y = 0; break;
    default: ctx->r[2] = kBadChroma; return;
    }
    const bool good = convert(*ctx->mem, target, source, planes, stride, 0, 255);
    const uint32_t result = !good ? kBadPointer : planes.height == 0 ? 0xFFFFFFFFu : 0u;
    finish(ctx, result, planes.width * planes.height);
}
/// (target, planes, width << 16 | height, stride). Done by the media engine, with slightly other colors.
void sceJpegMJpegCsc(CpuContext* ctx) {
    constexpr uint32_t kWidest = 720, kHighest = 480;
    constexpr int32_t kLongestStride = 1024;
    const uint32_t target = ctx->r[4], source = ctx->r[5], stride = ctx->r[7];
    const Planes planes{ctx->r[6] >> 16, ctx->r[6] & 0xFFFFu};
    uint32_t error = 0;
    if (!g_decoder.started) error = kNotStarted;
    else if (target == 0) error = kBadPointer;
    else if (planes.width > kWidest || planes.height > kHighest || static_cast<int32_t>(stride) > kLongestStride) {
        error = kBadSize;
    }
    if (error) {
        ctx->r[2] = error;
        return;
    }
    const bool good = convert(*ctx->mem, target, source, planes, stride, 1, 254);
    finish(ctx, good ? 0 : kBadPointer, planes.width * planes.height);
}

void not_done(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_jpeg(nid::NidRegistry& reg) {
    g_decoder = {};
    reg.register_by_name("sceJpeg", "sceJpegInitMJpeg", &sceJpegInitMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegFinishMJpeg", &sceJpegFinishMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegCreateMJpeg", &sceJpegCreateMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDeleteMJpeg", &sceJpegDeleteMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegGetOutputInfo", &sceJpegGetOutputInfo, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpeg", &sceJpegDecodeMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegSuccessively", &sceJpegDecodeMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegYCbCr", &sceJpegDecodeMJpegYCbCr, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegYCbCrSuccessively", &sceJpegDecodeMJpegYCbCrSuccessively, true);
    reg.register_by_name("sceJpeg", "sceJpegCsc", &sceJpegCsc, true);
    reg.register_by_name("sceJpeg", "sceJpegMJpegCsc", &sceJpegMJpegCsc, true);
    // Not done yet: they return 0 and do nothing, so that programs can go on.
    reg.register_by_name("sceJpeg", "sceJpegMJpegCscWithColorOption", &not_done, true);
    reg.register_by_name("sceJpeg", "sceJpegDecompressAllImage", &not_done, true);
    reg.register_handler("sceJpeg", 0x9B36444Cu, "sceJpeg_9B36444C", &not_done, true);
}

} // namespace anypsp::prx
