// Reads the few fields of H.264 headers that say when a picture is shown (ITU-T H.264, 7.3.2.1 and Annexes D and E).
#include "media/avc_timing.hpp"

#include <algorithm>
#include <vector>
#include <utility>

namespace anypsp::media {
namespace {

enum UnitType : uint8_t { kSlice = 1, kKeySlice = 5, kMessages = 6, kSequenceParameters = 7 };

/// Bits of a unit without its emulation prevention bytes. Reads zeros behind the end.
class Bits {
public:
    explicit Bits(std::span<const uint8_t> unit) {
        for (size_t i = 0, zeros = 0; i < unit.size(); ++i) {
            if (zeros >= 2 && unit[i] == 3) {
                zeros = 0;
                continue;
            }
            zeros = unit[i] == 0 ? zeros + 1 : 0;
            data_.push_back(unit[i]);
        }
    }
    bool ended() const { return at_ > data_.size() * 8; }
    size_t bytes_left() const { return data_.size() - std::min(at_ / 8, data_.size()); }
    uint32_t get(uint32_t count) {
        uint32_t value = 0;
        for (; count > 0; --count, ++at_) {
            const uint32_t bit = at_ / 8 < data_.size() ? data_[at_ / 8] >> (7 - at_ % 8) & 1u : 0u;
            value = value << 1 | bit;
        }
        return value;
    }
    bool flag() { return get(1) != 0; }
    void skip(size_t count) { at_ += count; }
    /// ue(v)
    uint32_t number() {
        uint32_t zeros = 0;
        while (zeros < 32 && !ended() && !flag()) ++zeros;
        return zeros == 0 || zeros >= 32 ? 0 : (1u << zeros) - 1 + get(zeros);
    }
    /// se(v)
    int32_t signed_number() {
        const uint32_t value = number();
        return value & 1u ? static_cast<int32_t>(value / 2 + 1) : -static_cast<int32_t>(value / 2);
    }

private:
    std::vector<uint8_t> data_;
    size_t at_ = 0;
};

void skip_scaling_lists(Bits& bits, uint32_t count) {
    for (uint32_t list = 0; list < count; ++list) {
        if (!bits.flag()) continue;
        int32_t last = 8, next = 8;
        for (uint32_t i = 0; i < (list < 6 ? 16u : 64u); ++i) {
            if (next != 0) next = (last + bits.signed_number() + 256) % 256;
            if (next != 0) last = next;
        }
    }
}

bool has_chroma_format(uint32_t profile) {
    switch (profile) {
    case 44: case 83: case 86: case 100: case 110: case 118: case 122: case 128: case 244: return true;
    default: return false;
    }
}

/// Calls `use` with each unit between the start codes.
template <typename Use> void for_each_unit(std::span<const uint8_t> data, Use use) {
    const auto start_code = [&](size_t from) {
        for (size_t i = from; i + 3 <= data.size(); ++i) {
            if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) return i;
        }
        return data.size();
    };
    for (size_t at = start_code(0); at < data.size();) {
        const size_t begin = at + 3, end = start_code(begin);
        if (end > begin) use(data.subspan(begin, end - begin));
        at = end;
    }
}

} // namespace

void AvcTiming::read_parameters(std::span<const uint8_t> unit) {
    Bits bits(unit.subspan(1));
    const uint32_t profile = bits.get(8);
    bits.skip(16); // constraints, level
    bits.number(); // id
    if (has_chroma_format(profile)) {
        const uint32_t chroma_format = bits.number();
        if (chroma_format == 3) bits.skip(1);
        bits.number(); // bits of brightness
        bits.number(); // and color
        bits.skip(1);
        if (bits.flag()) skip_scaling_lists(bits, chroma_format == 3 ? 12 : 8);
    }
    bits.number(); // bits of the frame number
    const uint32_t order_type = bits.number();
    if (order_type == 0) {
        bits.number();
    } else if (order_type == 1) {
        bits.skip(1);
        bits.signed_number();
        bits.signed_number();
        for (uint32_t left = std::min(bits.number(), 255u); left > 0; --left) bits.signed_number();
    }
    const uint32_t references = bits.number();
    bits.skip(1);
    bits.number(); // width
    bits.number(); // height
    if (!bits.flag()) bits.skip(1); // fields
    bits.skip(1);
    if (bits.flag()) { // borders
        for (int i = 0; i < 4; ++i) bits.number();
    }
    AvcVideoInfo video;
    if (bits.flag()) { // how to show the video
        constexpr uint32_t kOwnShape = 255;
        video.has_shape = bits.flag();
        if (video.has_shape) video.shape = bits.get(8);
        if (video.shape == kOwnShape) {
            video.shape_width = bits.get(16);
            video.shape_height = bits.get(16);
        }
        video.has_border = bits.flag();
        if (video.has_border) video.border_unused = bits.flag();
        video.has_signal = bits.flag();
        if (video.has_signal) {
            video.signal = bits.get(3);
            video.full_range = bits.flag();
            if (bits.flag()) bits.skip(24);
        }
        if (bits.flag()) {
            bits.number();
            bits.number();
        }
        video.has_clock = bits.flag();
        if (video.has_clock) {
            video.tick = bits.get(32);
            video.clock = bits.get(32);
            video.steady = bits.flag();
        }
        for (size_t kind = 0; kind < 2; ++kind) { // HRD parameters for the units, then for the pictures
            video.has_buffer[kind] = bits.flag();
            if (!video.has_buffer[kind]) continue;
            AvcVideoInfo::Buffer& buffer = video.buffers[kind];
            buffer.more_rates = std::min(bits.number(), 31u);
            buffer.rate_scale = bits.get(4);
            buffer.size_scale = bits.get(4);
            for (uint32_t i = 0; i <= buffer.more_rates; ++i) {
                const uint32_t rate = bits.number(), size = bits.number();
                bits.skip(1);
                if (i != 0) continue;
                buffer.rate = rate;
                buffer.size = size;
            }
            video.start_length = buffer.start_length = bits.get(5);
            video.decode_length = bits.get(5);
            video.show_length = bits.get(5);
            video.offset_length = bits.get(5);
        }
        if (video.has_buffer[0] || video.has_buffer[1]) bits.skip(1); // low delay
        video.has_structure = bits.flag();
    }
    if (bits.ended()) return; // damaged
    references_ = references;
    video_ = video;
}

void AvcTiming::read_messages(std::span<const uint8_t> unit) {
    if (!video_.has_buffer[0] && !video_.has_buffer[1]) return;
    Bits bits(unit.subspan(1));
    const auto long_number = [&] {
        uint32_t value = 0, byte = 0;
        do {
            byte = bits.get(8);
            value += byte;
        } while (byte == 255 && !bits.ended());
        return value;
    };
    while (bits.bytes_left() > 2) {
        constexpr uint32_t kBufferingPeriod = 0, kPictureTiming = 1;
        const uint32_t type = long_number(), size = long_number();
        if (size > bits.bytes_left()) break;
        Bits message = bits;
        bits.skip(size_t{size} * 8);
        if (type == kPictureTiming && !unit_.timed) {
            unit_.timed = true;
            unit_.decode = message.get(video_.decode_length + 1);
            unit_.show = message.get(video_.show_length + 1);
            if (video_.has_structure) unit_.structure = message.get(4);
        } else if (type == kBufferingPeriod && !unit_.buffering) {
            unit_.buffering = true;
            message.number(); // id of the parameters
            for (size_t kind = 0; kind < 2; ++kind) {
                const AvcVideoInfo::Buffer& buffer = video_.buffers[kind];
                for (uint32_t i = 0; video_.has_buffer[kind] && i <= buffer.more_rates; ++i) {
                    const uint32_t delay = message.get(buffer.start_length + 1), offset = message.get(buffer.start_length + 1);
                    if (i == 0) unit_.start[kind] = {delay, offset};
                }
            }
        }
    }
}

void AvcTiming::next(std::span<const uint8_t> access_unit) {
    const AvcUnit two_before = std::exchange(earlier_, std::exchange(unit_, {}));
    bool has_picture = false;
    for_each_unit(access_unit, [&](std::span<const uint8_t> unit) {
        const uint8_t type = unit[0] & 0x1Fu;
        if (type == kSequenceParameters) read_parameters(unit);
        if (type == kMessages) read_messages(unit);
        if (type == kKeySlice) unit_.key = true;
        if (type >= kSlice && type <= kKeySlice) has_picture = true;
    });
    if (!has_picture) return;
    // The PSP repeats these numbers for every second unit, as the recording video/mpeg/avcdetail shows. It seems to
    // fill two blocks in turn and to leave in them what a unit does not say.
    if (!unit_.buffering && two_before.buffering) {
        unit_.buffering = true;
        unit_.start = two_before.start;
    }
    if (!unit_.timed) {
        shown_at_.clear();
        last_decode_.reset();
        held_ = kBufferedPictures;
        return;
    }
    // The delays count from the last buffering period, and start again with every one. Only the distance
    // from picture to picture matters here, also where two videos were joined.
    if (last_decode_) {
        if (unit_.decode > *last_decode_) step_ = unit_.decode - *last_decode_;
        now_ += step_;
    }
    last_decode_ = unit_.decode;
    shown_at_.push_back(now_ + unit_.show);
    std::erase_if(shown_at_, [&](int64_t time) { return time <= now_; });
    held_ = static_cast<uint32_t>(shown_at_.size());
}

void AvcTiming::restart() {
    unit_ = earlier_ = {};
    shown_at_.clear();
    last_decode_.reset();
    now_ = 0;
    held_ = kBufferedPictures;
}

} // namespace anypsp::media
