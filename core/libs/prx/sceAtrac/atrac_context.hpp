#pragma once

#include <cstdint>

namespace anypsp::prx {

/// The second half of the 256 bytes that _sceAtracGetContextAddress() points at. Programs read it
/// and change it, for example to hand a track to sceSasCore. The first half belongs to
/// sceAudiocodec.
struct AtracInfo {
    uint32_t decode_pos; ///< next sample, counted from the first frame
    uint32_t end_sample; ///< last sample that is heard
    uint32_t loop_start, loop_end;
    int32_t first_sample; ///< first sample that is heard
    uint8_t frames_to_skip; ///< frames to decode for their overlap only
    uint8_t state;
    uint8_t cur_buffer; ///< 1 while the second buffer is read, 2 after it
    uint8_t channels;
    uint16_t frame_bytes;
    uint16_t codec;
    uint32_t data_offset; ///< first frame in the file
    uint32_t file_offset; ///< next frame in the file
    uint32_t file_end;
    int32_t loop_num;
    uint32_t stream_bytes; ///< bytes loaded and not used yet
    uint32_t stream_offset; ///< next frame in the buffer
    uint32_t second_offset;
    uint32_t buffer, second_buffer;
    uint32_t buffer_bytes, second_buffer_bytes;
    uint32_t unused[13];
    uint32_t atrac_id;
};
static_assert(sizeof(AtracInfo) == 128);

namespace atrac {

constexpr uint32_t kContextBytes = 256, kInfoOffset = 128;
constexpr uint32_t kCodecErrorOffset = 8; ///< in the part of sceAudiocodec
constexpr uint32_t kCodecAt3Plus = 0x1000, kCodecAt3 = 0x1001;

enum State : uint8_t {
    kNoData = 1,
    kAllLoaded = 2,
    kHalfway = 3, ///< the buffer holds the whole file, of which a part is loaded
    kStreamed = 4,
    kStreamedLoopToEnd = 5,
    kStreamedLoopWithTail = 6, ///< what follows the loop is in a second buffer
    kLowLevel = 8,
    kForSas = 16,
};

} // namespace atrac

/// Gives up every id. For the start of a program.
void reset_atrac();
/// Forgets the decoders of sceAudiocodec.
void reset_audiocodec();

} // namespace anypsp::prx
