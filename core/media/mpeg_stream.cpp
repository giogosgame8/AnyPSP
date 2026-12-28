#include "media/mpeg_stream.hpp"

#include <algorithm>
#include <cstring>

namespace anypsp::media {
namespace {

uint32_t be16(std::span<const uint8_t> data, size_t at) {
    return static_cast<uint32_t>(data[at]) << 8 | data[at + 1];
}
uint32_t be32(std::span<const uint8_t> data, size_t at) { return be16(data, at) << 16 | be16(data, at + 2); }

/// A time of a packet's header: 33 bits with markers in between.
int64_t read_time(std::span<const uint8_t> data) {
    return static_cast<int64_t>((data[0] >> 1) & 7u) << 30 | static_cast<int64_t>(be16(data, 1) >> 1) << 15 |
           static_cast<int64_t>(be16(data, 3) >> 1);
}

constexpr uint8_t kEndOfStream = 0xB9, kPackHeader = 0xBA, kPrivateStream = 0xBD, kPadding = 0xBE;

bool is_start_code(std::span<const uint8_t> data, size_t at) {
    return at + 4 <= data.size() && data[at] == 0 && data[at + 1] == 0 && data[at + 2] == 1;
}

/// Where a video's next access unit begins, from `from` on: at an access unit delimiter.
size_t find_picture(std::span<const uint8_t> data, size_t from) {
    constexpr uint8_t kDelimiter = 9;
    for (size_t i = from; i + 4 <= data.size(); ++i) {
        if (is_start_code(data, i) && (data[i + 3] & 31u) == kDelimiter) return i > from && data[i - 1] == 0 ? i - 1 : i;
    }
    return data.size();
}

constexpr size_t kAtracHeader = 8, kPcmUnit = 320;

bool is_atrac_header(std::span<const uint8_t> data, size_t at) { return data[at] == 0x0F && data[at + 1] == 0xD0; }
size_t atrac_unit_size(std::span<const uint8_t> data) {
    return kAtracHeader + ((data[2] & 3u) << 8 | data[3]) * 8u + 8u;
}

} // namespace

void PacketStream::remove_stream(StreamId id) {
    const auto it = streams_.find(id);
    if (it == streams_.end()) return;
    drop(it->second, it->second.data.size());
    streams_.erase(it);
}

void PacketStream::clear() {
    for (auto& [id, stream] : streams_) stream = {};
    packets_.clear();
    first_packet_ = 0;
}

void PacketStream::add_data(Stream& stream, std::span<const uint8_t> header, std::span<const uint8_t> data) {
    if (data.empty()) return;
    Piece piece;
    piece.begin = stream.begin + stream.data.size();
    piece.end = piece.begin + data.size();
    piece.packet = first_packet_ + packets_.size() - 1;
    const uint32_t times = header[7] >> 6;
    if (times >= 2 && header.size() >= 14) piece.shown_at = piece.decoded_at = read_time(header.subspan(9));
    if (times == 3 && header.size() >= 19) piece.decoded_at = read_time(header.subspan(14));
    stream.data.insert(stream.data.end(), data.begin(), data.end());
    stream.pieces.push_back(piece);
    ++packets_.back();
}

void PacketStream::add_packet(std::span<const uint8_t> packet) {
    packets_.push_back(0);
    size_t at = 0;
    Stream* video = nullptr;
    while (is_start_code(packet, at)) {
        const uint8_t code = packet[at + 3];
        if (code == kPackHeader) {
            if (at + 14 > packet.size()) break;
            at += 14u + (packet[at + 13] & 7u);
            continue;
        }
        if (code == kEndOfStream || at + 6 > packet.size()) break;
        const size_t end = std::min(packet.size(), at + 6 + be16(packet, at + 4));
        const auto unit = packet.subspan(at, end - at);
        at = end;
        // Padding after the video only comes where a group of pictures is complete.
        if (code == kPadding && video) video->finished = video->begin + video->data.size();
        const bool is_video = (code & 0xF0u) == 0xE0u;
        if ((!is_video && code != kPrivateStream) || unit.size() < 9) continue;
        size_t begin = 9u + unit[8];
        StreamId id{code, 0};
        if (!is_video) {
            if (begin + 4 > unit.size()) continue;
            id.part = unit[begin];
            begin += 4;
        }
        const auto stream = streams_.find(id);
        if (stream == streams_.end() || begin >= unit.size()) continue;
        add_data(stream->second, unit.first(begin), unit.subspan(begin));
        if (is_video) video = &stream->second;
    }
}

void PacketStream::drop(Stream& stream, size_t bytes) {
    stream.data.erase(stream.data.begin(), stream.data.begin() + static_cast<std::ptrdiff_t>(bytes));
    stream.begin += bytes;
    while (!stream.pieces.empty() && stream.pieces.front().end <= stream.begin) {
        --packets_[stream.pieces.front().packet - first_packet_];
        stream.pieces.pop_front();
    }
}

std::optional<AccessUnit> PacketStream::next(StreamId id) {
    const auto it = streams_.find(id);
    if (it == streams_.end()) return std::nullopt;
    Stream& stream = it->second;
    const std::span<const uint8_t> data = stream.data;
    size_t begin = 0, end = 0;
    if ((id.stream & 0xF0u) == 0xE0u) {
        begin = find_picture(data, 0);
        if (begin == data.size()) return std::nullopt;
        end = find_picture(data, begin + 4);
        if (end == data.size() && stream.finished != stream.begin + data.size()) return std::nullopt;
    } else if (id.part < 0x10) {
        while (begin + kAtracHeader <= data.size() && !is_atrac_header(data, begin)) ++begin;
        if (begin + kAtracHeader > data.size()) return std::nullopt;
        end = begin + atrac_unit_size(data.subspan(begin));
    } else if (id.part < 0x20) {
        end = kPcmUnit;
    } else {
        if (stream.pieces.empty()) return std::nullopt;
        end = static_cast<size_t>(stream.pieces.front().end - stream.begin);
    }
    if (end > data.size()) return std::nullopt;
    AccessUnit unit;
    unit.data.assign(data.begin() + static_cast<std::ptrdiff_t>(begin), data.begin() + static_cast<std::ptrdiff_t>(end));
    // The PSP only looks at the times of a packet that begins with an access unit.
    for (const Piece& piece : stream.pieces) {
        if (piece.begin != stream.begin + begin) continue;
        unit.shown_at = piece.shown_at;
        unit.decoded_at = piece.decoded_at;
        break;
    }
    drop(stream, end);
    return unit;
}

uint32_t PacketStream::take_used_packets() {
    uint32_t count = 0;
    while (!packets_.empty() && packets_.front() == 0) {
        packets_.pop_front();
        ++first_packet_;
        ++count;
    }
    return count;
}

std::optional<PsmfInfo> read_psmf_header(std::span<const uint8_t> header) {
    constexpr size_t kStreams = 0x82, kStreamSize = 16, kEntrySize = 10;
    if (header.size() < 2048 || std::memcmp(header.data(), "PSMF", 4) != 0) return std::nullopt;
    PsmfInfo info;
    std::memcpy(&info.version, header.data() + 4, 4);
    info.stream_offset = be32(header, 8);
    info.stream_size = be32(header, 12);
    info.start_time = be32(header, 0x56);
    info.end_time = be32(header, 0x5C);
    const size_t count = be16(header, 0x80);
    for (size_t i = 0; i < count && kStreams + (i + 1) * kStreamSize <= header.size(); ++i) {
        const auto entry = header.subspan(kStreams + i * kStreamSize, kStreamSize);
        PsmfInfo::Stream stream;
        stream.id.stream = entry[0];
        if ((entry[0] & 0xF0u) == 0xE0u) {
            stream.channel = entry[0] & 15u;
            stream.width = entry[12] * 16u;
            stream.height = entry[13] * 16u;
            const size_t offset = be32(entry, 4), entries = be32(entry, 8);
            for (size_t k = 0; k < entries && offset + (k + 1) * kEntrySize <= header.size(); ++k) {
                const auto point = header.subspan(offset + k * kEntrySize, kEntrySize);
                stream.entry_points.push_back({point[0], point[1], be32(point, 2), be32(point, 6)});
            }
        } else {
            stream.id.part = entry[1];
            stream.channel = entry[1] & 15u;
            stream.type = 1u + (entry[1] >> 4);
            stream.channels = entry[14];
            stream.frequency = entry[15];
        }
        info.streams.push_back(std::move(stream));
    }
    return info;
}

} // namespace anypsp::media
