#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace anypsp::media {

/// Which data of an MPEG program stream: video 0xE0-0xEF, or a part of private stream 0xBD.
struct StreamId {
    uint8_t stream = 0;
    uint8_t part = 0; // only for private streams
    auto operator<=>(const StreamId&) const = default;
};

constexpr StreamId avc_stream(uint32_t channel) { return {static_cast<uint8_t>(0xE0u | (channel & 15u)), 0}; }
constexpr StreamId atrac_stream(uint32_t channel) { return {0xBD, static_cast<uint8_t>(channel & 15u)}; }
constexpr StreamId pcm_stream(uint32_t channel) { return {0xBD, static_cast<uint8_t>(0x10u | (channel & 15u))}; }
constexpr StreamId user_stream(uint32_t channel) { return {0xBD, static_cast<uint8_t>(0x20u | (channel & 15u))}; }

/// The data of one picture or one sound frame. Times are in 1/90000 s.
struct AccessUnit {
    std::vector<uint8_t> data;
    std::optional<int64_t> shown_at, decoded_at;
};

/// Takes a stream of 2048-byte packets apart, and tells which packets are no longer needed.
class PacketStream {
public:
    static constexpr size_t kPacketSize = 2048;

    void add_stream(StreamId id) { streams_.try_emplace(id); }
    void remove_stream(StreamId id);

    /// Adds the next packet. Its data for streams that were not added is dropped.
    void add_packet(std::span<const uint8_t> packet);
    /// The next access unit of a stream, if all of it is there.
    std::optional<AccessUnit> next(StreamId id);
    /// Number of packets, from the oldest on, that were used up since the last call.
    uint32_t take_used_packets();
    /// Packets added and not yet reported as used up.
    uint32_t held_packets() const { return static_cast<uint32_t>(packets_.size()); }
    /// Forgets all data, but not the streams.
    void clear();

private:
    struct Piece {
        uint64_t begin = 0, end = 0; // positions in the stream
        uint64_t packet = 0;
        std::optional<int64_t> shown_at, decoded_at;
    };
    struct Stream {
        std::vector<uint8_t> data;
        uint64_t begin = 0;      // position of the first byte of `data`
        uint64_t finished = 0;   // an access unit ends here even if no other follows
        std::deque<Piece> pieces;
    };

    void add_data(Stream& stream, std::span<const uint8_t> header, std::span<const uint8_t> data);
    void drop(Stream& stream, size_t bytes);

    std::map<StreamId, Stream> streams_;
    std::deque<uint32_t> packets_; // how many pieces of each packet are still needed
    uint64_t first_packet_ = 0;
};

/// A place in a video from which it can be played.
struct EntryPoint {
    uint32_t index = 0; // which picture of the group
    uint32_t picture_offset = 0;
    uint32_t time = 0;
    uint32_t packet = 0;
};

/// What the header of a PSMF video says.
struct PsmfInfo {
    struct Stream {
        StreamId id;
        uint32_t type = 0, channel = 0; // 0 video, 1 ATRAC3plus, 2 PCM, 3 other data
        uint32_t width = 0, height = 0;
        uint32_t channels = 0, frequency = 0; // codes of the format: 2 and 2 for 44.1 kHz stereo
        std::vector<EntryPoint> entry_points;
    };
    uint32_t version = 0; // the four digits as text, the first in the lowest byte
    uint32_t stream_offset = 0, stream_size = 0;
    uint32_t start_time = 0, end_time = 0;
    std::vector<Stream> streams;
};

constexpr uint32_t kPsmfMagic = 0x464D5350u; // "PSMF"

/// Reads a header of at least 2048 bytes. Returns nothing when it is not one.
std::optional<PsmfInfo> read_psmf_header(std::span<const uint8_t> header);

} // namespace anypsp::media
