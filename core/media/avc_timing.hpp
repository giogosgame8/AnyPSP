#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>

namespace anypsp::media {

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
    /// The stream needs more reference pictures than fit into the buffer: decoding fails.
    bool too_many_references() const { return references_ > kBufferedPictures; }
    /// Forgets the pictures, but not the stream's parameters.
    void restart();

private:
    struct Delays {
        uint32_t decode = 0, show = 0; // in clock ticks
    };
    void read_parameters(std::span<const uint8_t> unit);
    std::optional<Delays> read_messages(std::span<const uint8_t> unit) const;

    uint32_t references_ = 0;
    bool has_delays_ = false;
    uint32_t decode_bits_ = 0, show_bits_ = 0;

    std::deque<int64_t> shown_at_; // of the pictures held back, in clock ticks
    int64_t now_ = 0;
    int64_t step_ = 2; // ticks from one picture to the next; a tick is the time of one field
    std::optional<uint32_t> last_decode_;
    uint32_t held_ = kBufferedPictures;
};

} // namespace anypsp::media
