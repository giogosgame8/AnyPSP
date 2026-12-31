#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace anypsp::media {

/// What the header of an MP4 file says about its video and sound (ISO/IEC 14496-12 and 14496-14/15).
struct Mp4File {
    /// One picture or one sound frame. Times are in the track's own units.
    struct Sample {
        uint64_t offset = 0; // in the file
        uint32_t size = 0;
        uint32_t duration = 0;
        int64_t decoded_at = 0;
        int64_t shown_at = 0;
        bool sync = true; // decoding can start here
    };
    struct Track {
        enum class Kind { Other, Avc, Aac };
        Kind kind = Kind::Other;
        uint32_t time_scale = 0; // units of a second
        uint64_t duration = 0;
        std::vector<Sample> samples;
        uint32_t channels = 0;               // of sound
        uint32_t length_bytes = 4;           // in front of each part of a picture
        std::vector<uint8_t> parameter_sets; // of a video, with start codes

        /// In 1/90000 s, as the PSP counts.
        int64_t to_clock(int64_t time) const { return time_scale ? time * 90000 / time_scale : time; }
    };
    uint32_t time_scale = 0;
    uint64_t duration = 0;
    std::vector<Track> tracks;

    const Track* find(Track::Kind kind) const;
};

/// Reads the content of the file's `moov` box. Nothing when it is damaged.
std::optional<Mp4File> read_mp4_header(std::span<const uint8_t> moov);

/// A picture as H.264 decoders want it: start codes instead of lengths, with the parameter sets in front when
/// decoding starts here.
std::vector<uint8_t> avc_access_unit(const Mp4File::Track& track, std::span<const uint8_t> sample, bool starts);

} // namespace anypsp::media
