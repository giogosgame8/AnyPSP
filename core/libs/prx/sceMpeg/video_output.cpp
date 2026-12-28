#include "libs/prx/sceMpeg/video_output.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace anypsp::prx {

bool guest_range_valid(const GuestMemory* memory, uint32_t address, uint64_t size) {
    if (!memory || !address) return false;
    try {
        (void)memory->host_ptr(address, static_cast<size_t>(size));
        return true;
    } catch (const MemoryAccessError&) {
        return false;
    }
}

uint32_t video_pixel(uint32_t pixel_format, int y, int cb, int cr) {
    // BT.601 video range, with the precision of the PSP: 1/256.
    const int light = 298 * (y - 16) + 128;
    const int blue = cb - 128, red = cr - 128;
    const auto channel = [](int value) { return static_cast<uint32_t>(std::clamp(value >> 8, 0, 255)); };
    const uint32_t r = channel(light + 409 * red);
    const uint32_t g = channel(light - 100 * blue - 208 * red);
    const uint32_t b = channel(light + 516 * blue);
    switch (pixel_format) {
    case 0: return r >> 3 | (g >> 2) << 5 | (b >> 3) << 11;
    case 1: return r >> 3 | (g >> 3) << 5 | (b >> 3) << 10;
    case 2: return r >> 4 | (g >> 4) << 4 | (b >> 4) << 8;
    default: return r | g << 8 | b << 16;
    }
}

bool write_picture(GuestMemory& memory, uint32_t address, uint32_t stride, uint32_t pixel_format,
                   const media::Picture& picture, const PictureArea& area) {
    const int width = std::min(area.width, picture.width - area.x);
    const int height = std::min(area.height, picture.height - area.y);
    if (area.x < 0 || area.y < 0 || width <= 0 || height <= 0) return true;
    const uint32_t bytes = bytes_per_pixel(pixel_format);
    std::vector<uint8_t> line(static_cast<size_t>(width) * bytes);
    const bool color = picture.chroma_width > 0;
    const int shift_x = color && picture.chroma_width < picture.width ? 1 : 0;
    const int shift_y = color && picture.chroma_height < picture.height ? 1 : 0;
    for (int row = 0; row < height; ++row) {
        const int source_y = row + area.y;
        const uint8_t* const y = picture.y.data() + static_cast<size_t>(source_y) * picture.width + area.x;
        const size_t chroma = static_cast<size_t>(source_y >> shift_y) * picture.chroma_width;
        uint8_t* pixel = line.data();
        for (int x = 0; x < width; ++x, pixel += bytes) {
            const size_t at = chroma + static_cast<size_t>((x + area.x) >> shift_x);
            const uint32_t value =
                video_pixel(pixel_format, y[x], color ? picture.cb[at] : 128, color ? picture.cr[at] : 128);
            std::memcpy(pixel, &value, bytes);
        }
        try {
            memory.write_block(address + static_cast<uint32_t>(row) * stride * bytes, line.data(), line.size());
        } catch (const MemoryAccessError&) {
            return false;
        }
    }
    return true;
}

uint32_t& mpegbase_pixel_format() {
    static uint32_t format = 3;
    return format;
}

} // namespace anypsp::prx
