#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>

namespace anypsp::media {

/// What the headers of an access unit say about its picture.
struct AvcUnit {
    /// How long the PSP's buffer must fill before the first picture, in 1/90000 s.
    struct Start {
        uint32_t delay = 0, offset = 0;
    };
    bool key = false;       ///< decoding can start here
    bool timed = false;     ///< has the times below
    bool buffering = false; ///< the times start again here, or did two units earlier (see AvcTiming::next)
    uint32_t decode = 0, show = 0; // in clock ticks
    uint32_t structure = 0;        // frame or fields (pic_struct)
    std::array<Start, 2> start{};  // for all units of the stream, and for those with pictures
};

/// What the headers of a video say about showing it (the "video usability information").
struct AvcVideoInfo {
    bool has_shape = false, has_border = false, border_unused = false, has_signal = false, full_range = false;
    uint32_t shape = 0, shape_width = 0, shape_height = 0, signal = 0;
    bool has_clock = false, steady = false;
    uint32_t tick = 0, clock = 0; // a tick is tick / clock seconds
    /// The decoder's buffer as the video expects it, with the numbers of its first rate.
    struct Buffer {
        uint32_t more_rates = 0, rate_scale = 0, size_scale = 0, rate = 0, size = 0;
        uint32_t start_length = 0; // of AvcUnit::Start's numbers, in bits less 1
    };
    std::array<bool, 2> has_buffer{}; // for all units of the stream, and for those with pictures
    std::array<Buffer, 2> buffers{};
    // The lengths of the times in the headers, as the video gives them: all but the last are in bits less 1.
    uint32_t start_length = 0, decode_length = 0, show_length = 0, offset_length = 0;
    bool has_structure = false;
};

/// Tells how many decoded H.264 pictures the PSP's decoder still holds back after each access unit. As the
/// recording video/mp4/avchold shows: a stream with HRD parameters and picture timing messages says itself
/// when each picture comes out. All others wait in a buffer of three pictures.
class AvcTiming {
public:
    static constexpr uint32_t kBufferedPictures = 3;

    /// Reads the headers of the next access unit (with start codes). Call it once for each.
    void next(std::span<const uint8_t> access_unit);
    /// Pictures to hold back once that unit is decoded.
    uint32_t held() const { return held_; }
    const AvcUnit& unit() const { return unit_; }
    const AvcVideoInfo& video() const { return video_; }
    /// The stream needs more reference pictures than fit into the buffer: decoding fails.
    bool too_many_references() const { return references_ > kBufferedPictures; }
    /// Forgets the pictures, but not the stream's parameters.
    void restart();

private:
    void read_parameters(std::span<const uint8_t> unit);
    void read_messages(std::span<const uint8_t> unit);

    uint32_t references_ = 0;
    AvcVideoInfo video_;
    AvcUnit unit_, earlier_; // the last one and the one before

    std::deque<int64_t> shown_at_; // of the pictures held back, in clock ticks
    int64_t now_ = 0;
    int64_t step_ = 2; // ticks from one picture to the next; a tick is the time of one field
    std::optional<uint32_t> last_decode_;
    uint32_t held_ = kBufferedPictures;
};

} // namespace anypsp::media
