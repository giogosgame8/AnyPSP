#pragma once

#include "media/avc_timing.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace anypsp::media {

/// A decoded picture: brightness, and two color planes that can have fewer samples.
struct Picture {
    int width = 0, height = 0;
    int chroma_width = 0, chroma_height = 0;
    bool key_frame = false;
    std::vector<uint8_t> y, cb, cr; // without gaps between the lines; no color for grayscale
    AvcUnit unit{}; // of the access unit it came in, for H.264
};

/// One of FFmpeg's decoders.
class Codec {
public:
    enum class Kind { Avc, Aac, Jpeg };
    /// `setup` holds the stream's parameters if they are not in the data itself.
    explicit Codec(Kind kind, std::span<const uint8_t> setup = {});
    ~Codec();
    Codec(const Codec&) = delete;
    Codec& operator=(const Codec&) = delete;

    /// Decodes one access unit; an empty one asks for what is still inside. False when it is damaged.
    /// Its results carry `number`.
    bool send(std::span<const uint8_t> data, int64_t number = 0);
    /// The next result, until the next call. nullptr when there is none.
    const AVFrame* receive();
    /// Decodes only the first of the frames in `data`, and says how many bytes it took. nullptr when
    /// it is damaged or gives nothing.
    const AVFrame* decode_first(std::span<const uint8_t> data, size_t& used);
    /// How many pictures of a video stay inside while later ones are decoded.
    void hold_back(uint32_t pictures);
    /// Forgets all earlier data, as before a jump to another place of the stream.
    void reset();

private:
    AVCodecContext* context_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* packet_ = nullptr;
};

/// H.264 video. Pictures come out in the order they are shown, at most one for each access unit, and as late
/// as on the PSP (see AvcTiming).
class AvcDecoder {
public:
    AvcDecoder();
    /// Adds the pictures that `access_unit` completes to `pictures`.
    bool decode(std::span<const uint8_t> access_unit, std::deque<Picture>& pictures);
    /// Adds the pictures that wait for later ones, and starts over.
    void finish(std::deque<Picture>& pictures);
    /// What the headers of the last access unit say.
    const AvcTiming& timing() const { return timing_; }

private:
    void receive(std::deque<Picture>& pictures);
    Codec codec_;
    AvcTiming timing_;
    std::array<AvcUnit, 32> units_{}; // the last ones, by number
    int64_t count_ = 0;
};

/// AAC sound, as 16-bit stereo samples.
class AacDecoder {
public:
    /// `sample_rate` is that of the data. Frames without an ADTS header need it.
    AacDecoder(uint32_t sample_rate, uint32_t channels, bool has_headers);
    /// Appends to `samples`. False when the frame is damaged.
    bool decode(std::span<const uint8_t> frame, std::vector<int16_t>& samples);
    /// Decodes the frame at the start of `data`, which can be longer. Returns its size, 0 when it is damaged.
    size_t decode_first(std::span<const uint8_t> data, std::vector<int16_t>& samples);

private:
    Codec codec_;
};

std::optional<Picture> decode_jpeg(std::span<const uint8_t> file);

} // namespace anypsp::media
