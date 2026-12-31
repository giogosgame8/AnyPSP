#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace anypsp::tests {

/// Writes H.264 video of one macroblock whose samples are stored without compression.
class TinyVideo {
public:
    /// When a picture is decoded and shown, in fields. The headers of such a video say that it has these.
    struct Delays {
        uint32_t decode, show;
        bool start = false; // the times start again here
    };
    /// A picture of 16 x 16 pixels that needs no others, with the delimiter the PSP looks for.
    static std::vector<uint8_t> picture(uint8_t y, uint8_t cb, uint8_t cr, bool first = true, uint32_t references = 1,
                                        std::optional<Delays> delays = std::nullopt) {
        std::vector<uint8_t> out;
        TinyVideo delimiter;
        delimiter.bits(7, 3).finish(0x09, out);
        if (first) {
            TinyVideo sequence;
            sequence.bits(66, 8).bits(0, 8).bits(10, 8); // baseline profile, level 1
            sequence.number(0).number(0).number(2).number(references).bits(0, 1); // ids, order of pictures
            sequence.number(0).number(0).bits(1, 1).bits(1, 1).bits(0, 1); // one macroblock
            sequence.bits(delays ? 1 : 0, 1);
            if (delays) { // only the parameters of the buffer, with delays of 24 bits
                sequence.bits(0, 5).bits(1, 1).number(0).bits(0, 8).number(0).number(0).bits(0, 1);
                sequence.bits(23, 5).bits(23, 5).bits(23, 5).bits(0, 5).bits(0, 4);
            }
            sequence.finish(0x67, out);
            TinyVideo parameters;
            parameters.number(0).number(0).bits(0, 2).number(0).number(0).number(0).bits(0, 3);
            parameters.number(0).number(0).number(0).bits(1, 1).bits(0, 2);
            parameters.finish(0x68, out);
        }
        if (delays) {
            TinyVideo message;
            if (delays->start) message.bits(0, 8).bits(7, 8).number(0).bits(90000, 24).bits(5, 24).bits(1, 1).bits(0, 6);
            message.bits(1, 8).bits(6, 8).bits(delays->decode, 24).bits(delays->show, 24);
            message.finish(0x06, out);
        }
        TinyVideo slice;
        slice.number(0).number(7).number(0).bits(0, 4).number(0).bits(0, 2).number(0).number(1);
        slice.number(25); // samples follow
        while (slice.used_ != 0) slice.bits(0, 1);
        for (int i = 0; i < 256; ++i) slice.bits(y, 8);
        for (int i = 0; i < 64; ++i) slice.bits(cb, 8);
        for (int i = 0; i < 64; ++i) slice.bits(cr, 8);
        slice.finish(0x65, out);
        return out;
    }

private:
    TinyVideo& bits(uint32_t value, int count) {
        for (int i = count - 1; i >= 0; --i) {
            if (used_ == 0) data_.push_back(0);
            data_.back() = static_cast<uint8_t>(data_.back() | ((value >> i) & 1u) << (7 - used_));
            used_ = (used_ + 1) % 8;
        }
        return *this;
    }
    TinyVideo& number(uint32_t value) { // Exp-Golomb code
        int length = 0;
        while (((value + 1u) >> (length + 1)) != 0u) ++length;
        return bits(0, length).bits(value + 1u, length + 1);
    }
    void finish(uint8_t type, std::vector<uint8_t>& out) {
        bits(1, 1);
        out.insert(out.end(), {0, 0, 0, 1, type});
        int zeros = 0;
        for (const uint8_t byte : data_) {
            if (zeros == 2 && byte <= 3) {
                out.push_back(3); // keeps start codes out of the data
                zeros = 0;
            }
            out.push_back(byte);
            zeros = byte == 0 ? zeros + 1 : 0;
        }
    }

    std::vector<uint8_t> data_;
    int used_ = 0;
};

} // namespace anypsp::tests
