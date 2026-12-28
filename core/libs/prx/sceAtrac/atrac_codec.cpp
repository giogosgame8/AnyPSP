#include "libs/prx/sceAtrac/atrac_codec.hpp"

#include "at3_decoders.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace anypsp::prx {
namespace {

constexpr size_t kInputPadding = 64;

int16_t to_pcm(float sample) {
    const float scaled = std::clamp(sample * 32768.0f, -32768.0f, 32767.0f);
    return static_cast<int16_t>(std::lrintf(scaled));
}

} // namespace

std::unique_ptr<AtracCodec> AtracCodec::create(bool plus, int channels, uint32_t frame_bytes, bool joint_stereo) {
    if (channels < 1 || channels > 2 || frame_bytes == 0u || frame_bytes > 0x4000u) return nullptr;
    std::unique_ptr<AtracCodec> codec(new AtracCodec);
    codec->plus_ = plus;
    codec->channels_ = channels;
    codec->frame_bytes_ = frame_bytes;
    int block_align = static_cast<int>(frame_bytes);
    if (plus) {
        codec->atrac3plus_ = atrac3p_alloc(channels, &block_align);
        if (!codec->atrac3plus_) return nullptr;
    } else {
        // The extension of the WAVE format chunk: the coding mode is given twice.
        const uint8_t joint = joint_stereo ? 1u : 0u;
        const std::array<uint8_t, 14> extension{1, 0, 0, 0x10, 0, 0, joint, 0, joint, 0, 1, 0, 0, 0};
        codec->atrac3_ = atrac3_alloc(channels, &block_align, extension.data(), static_cast<int>(extension.size()));
        if (!codec->atrac3_) return nullptr;
    }
    codec->input_.resize(frame_bytes + kInputPadding);
    codec->samples_.resize(size_t{codec->samples_per_frame()} * 2u);
    return codec;
}

AtracCodec::~AtracCodec() {
    if (atrac3_) atrac3_free(atrac3_);
    if (atrac3plus_) atrac3p_free(atrac3plus_);
}

void AtracCodec::flush() {
    if (atrac3_) atrac3_flush_buffers(atrac3_);
    if (atrac3plus_) atrac3p_flush_buffers(atrac3plus_);
}

AtracCodec::Status AtracCodec::decode(const uint8_t* frame, int output_channels, std::vector<int16_t>& pcm,
                                      uint32_t bytes) {
    const size_t count = samples_per_frame();
    if (bytes == 0u || bytes > frame_bytes_) bytes = frame_bytes_;
    std::fill(input_.begin(), input_.end(), uint8_t{0});
    std::memcpy(input_.data(), frame, bytes);
    std::fill(samples_.begin(), samples_.end(), 0.0f);
    float* planes[2] = {samples_.data(), samples_.data() + count};
    int decoded = 0;
    const int size = static_cast<int>(bytes);
    const int result = plus_ ? atrac3p_decode_frame(atrac3plus_, planes, &decoded, input_.data(), size)
                             : atrac3_decode_frame(atrac3_, planes, &decoded, input_.data(), size);
    if (result < 0)
        return !plus_ && result == ATRAC3_ERROR_JOINT_STEREO_MARKER ? Status::BadJointFrame : Status::BadFrame;

    pcm.resize(count * static_cast<size_t>(output_channels));
    const float* left = samples_.data();
    const float* right = channels_ == 2 ? left + count : left;
    for (size_t i = 0; i < count; ++i) {
        if (output_channels == 2) {
            pcm[2 * i] = to_pcm(left[i]);
            pcm[2 * i + 1] = to_pcm(right[i]);
        } else {
            pcm[i] = to_pcm((left[i] + right[i]) / 2.0f);
        }
    }
    return Status::Ok;
}

} // namespace anypsp::prx
