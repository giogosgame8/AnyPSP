#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

struct ATRAC3Context;
struct ATRAC3PContext;

namespace anypsp::prx {

/// Decodes single ATRAC3 or ATRAC3plus frames to 16-bit samples.
class AtracCodec {
public:
    enum class Status { Ok, BadFrame, BadJointFrame };

    static constexpr uint32_t kAtrac3Samples = 1024, kAtrac3PlusSamples = 2048;

    /// `channels` is what a frame holds. Returns nullptr when the format is not supported.
    static std::unique_ptr<AtracCodec> create(bool plus, int channels, uint32_t frame_bytes, bool joint_stereo);

    ~AtracCodec();
    AtracCodec(const AtracCodec&) = delete;
    AtracCodec& operator=(const AtracCodec&) = delete;

    /// Decodes frame_bytes() bytes. `pcm` receives samples_per_frame() samples for each of
    /// `output_channels` (1 or 2), interleaved.
    Status decode(const uint8_t* frame, int output_channels, std::vector<int16_t>& pcm, uint32_t bytes = 0);

    /// Forgets the previous frame. For a jump to another position.
    void flush();

    uint32_t frame_bytes() const { return frame_bytes_; }
    uint32_t samples_per_frame() const { return plus_ ? kAtrac3PlusSamples : kAtrac3Samples; }

private:
    AtracCodec() = default;

    ATRAC3Context* atrac3_ = nullptr;
    ATRAC3PContext* atrac3plus_ = nullptr;
    bool plus_ = false;
    int channels_ = 0;
    uint32_t frame_bytes_ = 0;
    std::vector<uint8_t> input_; // the bit reader looks a little past the end of a frame
    std::vector<float> samples_;
};

} // namespace anypsp::prx
