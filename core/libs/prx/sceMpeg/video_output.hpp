#pragma once

#include "media/decoders.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace anypsp::prx {

constexpr uint32_t kMpegInvalidValue = 0x806101FEu;

/// The part of a picture to convert.
struct PictureArea {
    int x = 0, y = 0, width = 0, height = 0;
};

inline uint32_t bytes_per_pixel(uint32_t pixel_format) { return pixel_format == 3 ? 4u : 2u; }

bool guest_range_valid(const GuestMemory* memory, uint32_t address, uint64_t size);

/// One pixel in the PSP's formats: 0 RGB565, 1 RGBA5551, 2 RGBA4444, 3 RGBA8888. Alpha is 0.
uint32_t video_pixel(uint32_t pixel_format, int y, int cb, int cr);

/// Converts to RGB. `stride` is in pixels. Returns false when the target is not valid memory.
bool write_picture(GuestMemory& memory, uint32_t address, uint32_t stride, uint32_t pixel_format,
                   const media::Picture& picture, const PictureArea& area);

/// Stores a picture the way the PSP's video decoder does: the lines and every 16 columns go to
/// alternating buffers, four for brightness and four for color. Returns their addresses, or zeros
/// when `size` bytes are not enough.
std::array<uint32_t, 8> write_decoder_planes(GuestMemory& memory, uint32_t address, uint32_t size,
                                             const media::Picture& picture);

/// The opposite of write_decoder_planes. The size is in macroblocks of 16 pixels.
std::optional<media::Picture> read_decoder_parts(const GuestMemory& memory, uint32_t width, uint32_t height,
                                                 const std::array<uint32_t, 8>& parts);

/// Pixel format that sceMpegBaseCscAvc and its like use.
uint32_t& mpegbase_pixel_format();

/// The data that a program copied into the decoder's first buffer itself, `size` bytes, or nothing
/// when it has not since the last call.
std::span<const uint8_t> take_decoder_packet(uint32_t size);

/// Puts an access unit from another container into a buffer that sceMpegAvcDecode reads from: a number from
/// sceMpegMallocAvcEsBuf or an address.
void store_avc_data(uint32_t buffer, std::vector<uint8_t> data);

} // namespace anypsp::prx
