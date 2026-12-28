#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace anypsp::prx {

/// The header of an MP3 frame, with the numbers as they are in the stream.
struct Mp3FrameHeader {
    uint8_t version = 0; ///< 3 = MPEG-1, 2 = MPEG-2, 0 = MPEG-2.5, 1 = invalid
    uint8_t layer = 0; ///< 1 = layer III
    bool has_checksum = false;
    uint8_t bitrate_index = 0, rate_index = 0;
    bool padding = false, private_bit = false;
    uint8_t channel_mode = 0, mode_extension = 0;
    bool copyright = false, original = false;

    /// Reads the four bytes at `data`. Nothing when they do not start with the sync bits.
    static std::optional<Mp3FrameHeader> parse(const uint8_t* data) {
        if (data[0] != 0xFFu || (data[1] & 0xE0u) != 0xE0u) return std::nullopt;
        Mp3FrameHeader header;
        header.version = (data[1] >> 3) & 3u;
        header.layer = (data[1] >> 1) & 3u;
        header.has_checksum = (data[1] & 1u) == 0u;
        header.bitrate_index = data[2] >> 4;
        header.rate_index = (data[2] >> 2) & 3u;
        header.padding = (data[2] & 2u) != 0u;
        header.private_bit = (data[2] & 1u) != 0u;
        header.channel_mode = data[3] >> 6;
        header.mode_extension = (data[3] >> 4) & 3u;
        header.copyright = (data[3] & 8u) != 0u;
        header.original = (data[3] & 4u) != 0u;
        return header;
    }

    bool mpeg1() const { return version == 3u; }
    /// Whether it is a layer III frame with a known bitrate and sampling rate.
    bool valid() const { return layer == 1u && version != 1u && valid_rates(); }
    bool valid_rates() const { return bitrate_index != 0u && bitrate_index != 15u && rate_index != 3u; }
    bool same_stream(const Mp3FrameHeader& other) const {
        return version == other.version && layer == other.layer && rate_index == other.rate_index;
    }

    uint32_t channels() const { return channel_mode == 3u ? 1u : 2u; }
    uint32_t samples() const { return mpeg1() ? 1152u : 576u; }
    uint32_t sample_rate() const {
        static constexpr std::array<uint32_t, 4> kRates{44100, 48000, 32000, 0};
        return kRates[rate_index] >> (mpeg1() ? 0u : version == 2u ? 1u : 2u);
    }
    uint32_t kilobits() const {
        static constexpr std::array<uint16_t, 16> kMpeg1{0,   32,  40,  48,  56,  64,  80,  96,
                                                         112, 128, 160, 192, 224, 256, 320, 0};
        static constexpr std::array<uint16_t, 16> kMpeg2{0,  8,  16, 24,  32,  40,  48,  56,
                                                         64, 80, 96, 112, 128, 144, 160, 0};
        return mpeg1() ? kMpeg1[bitrate_index] : kMpeg2[bitrate_index];
    }
    uint32_t frame_bytes() const {
        return samples() / 8u * 1000u * kilobits() / sample_rate() + (padding ? 1u : 0u);
    }
};

} // namespace anypsp::prx
