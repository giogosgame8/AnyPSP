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

/// How the PSP's decoder describes pictures to a program. The places of the fields are those in the recording
/// video/mpeg/avcdetail.
constexpr uint32_t kAvcUnitBytes = 0xA4;     ///< about one access unit
constexpr uint32_t kAvcPictureBytes = 0x2C;  ///< one entry of the list of pictures: eight addresses and three words
constexpr uint32_t kAvcMostPictures = 4;     ///< entries of that list
constexpr uint32_t kAvcListOffset = 0x2C, kAvcVideoOffset = 0x30, kAvcUnitsOffset = 0x38; ///< in the decoder's context

/// Writes what the decoder that uses the context at `context` knows about the video, and remembers its last unit
/// for sceVideocodecGetSEI.
void describe_avc_video(GuestMemory& memory, uint32_t context, const media::AvcTiming& timing);
/// Writes what is known about the last access unit, kAvcUnitBytes long.
void write_last_avc_unit(GuestMemory& memory, uint32_t address);
/// Writes the last three words of entry `index` in the list of pictures, and what they point to.
void describe_avc_picture(GuestMemory& memory, uint32_t context, uint32_t index, const media::Picture& picture);

/// Puts an access unit from another container into a buffer that sceMpegAvcDecode reads from: a number from
/// sceMpegMallocAvcEsBuf or an address.
void store_avc_data(uint32_t buffer, std::vector<uint8_t> data);

} // namespace anypsp::prx
