#include "media/decoders.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

extern "C" {
#include <anypsp_decode.h>
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
}

namespace anypsp::media {
namespace {

AVCodecID codec_id(Codec::Kind kind) {
    switch (kind) {
    case Codec::Kind::Avc: return AV_CODEC_ID_H264;
    case Codec::Kind::Aac: return AV_CODEC_ID_AAC;
    case Codec::Kind::Jpeg: break;
    }
    return AV_CODEC_ID_MJPEG;
}

std::vector<uint8_t> copy_plane(const uint8_t* data, int stride, int width, int height) {
    std::vector<uint8_t> out(static_cast<size_t>(width) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        std::memcpy(out.data() + static_cast<size_t>(y) * width, data + static_cast<ptrdiff_t>(y) * stride,
                    static_cast<size_t>(width));
    }
    return out;
}

std::optional<Picture> to_picture(const AVFrame& frame) {
    int shift_x = 0, shift_y = 0;
    switch (frame.format) {
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVJ420P: shift_x = shift_y = 1; break;
    case AV_PIX_FMT_YUV422P:
    case AV_PIX_FMT_YUVJ422P: shift_x = 1; break;
    case AV_PIX_FMT_YUV440P:
    case AV_PIX_FMT_YUVJ440P: shift_y = 1; break;
    case AV_PIX_FMT_YUV444P:
    case AV_PIX_FMT_YUVJ444P: break;
    case AV_PIX_FMT_GRAY8: shift_x = -1; break;
    default: return std::nullopt;
    }
    Picture picture;
    picture.width = frame.width;
    picture.height = frame.height;
    picture.key_frame = (frame.flags & AV_FRAME_FLAG_KEY) != 0;
    picture.y = copy_plane(frame.data[0], frame.linesize[0], frame.width, frame.height);
    if (shift_x >= 0) {
        picture.chroma_width = (frame.width + (1 << shift_x) - 1) >> shift_x;
        picture.chroma_height = (frame.height + (1 << shift_y) - 1) >> shift_y;
        picture.cb = copy_plane(frame.data[1], frame.linesize[1], picture.chroma_width, picture.chroma_height);
        picture.cr = copy_plane(frame.data[2], frame.linesize[2], picture.chroma_width, picture.chroma_height);
    }
    return picture;
}

} // namespace

Codec::Codec(Kind kind, std::span<const uint8_t> setup) {
    av_log_set_level(AV_LOG_QUIET);
    const AVCodec* const codec = avcodec_find_decoder(codec_id(kind));
    context_ = avcodec_alloc_context3(codec);
    frame_ = av_frame_alloc();
    packet_ = av_packet_alloc();
    bool ready = codec && context_ && frame_ && packet_;
    if (ready && !setup.empty()) {
        context_->extradata = static_cast<uint8_t*>(av_mallocz(setup.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        ready = context_->extradata != nullptr;
        if (ready) {
            std::memcpy(context_->extradata, setup.data(), setup.size());
            context_->extradata_size = static_cast<int>(setup.size());
        }
    }
    if (!ready || avcodec_open2(context_, codec, nullptr) < 0) {
        avcodec_free_context(&context_);
        av_frame_free(&frame_);
        av_packet_free(&packet_);
        throw std::runtime_error("Cannot start a media decoder");
    }
}

Codec::~Codec() {
    avcodec_free_context(&context_);
    av_frame_free(&frame_);
    av_packet_free(&packet_);
}

bool Codec::send(std::span<const uint8_t> data, int64_t number) {
    if (data.empty()) return avcodec_send_packet(context_, nullptr) >= 0;
    if (av_new_packet(packet_, static_cast<int>(data.size())) < 0) return false;
    std::memcpy(packet_->data, data.data(), data.size());
    packet_->pts = number;
    const int result = avcodec_send_packet(context_, packet_);
    av_packet_unref(packet_);
    return result >= 0;
}

const AVFrame* Codec::receive() { return avcodec_receive_frame(context_, frame_) >= 0 ? frame_ : nullptr; }

const AVFrame* Codec::decode_first(std::span<const uint8_t> data, size_t& used) {
    used = 0;
    if (data.empty() || av_new_packet(packet_, static_cast<int>(data.size())) < 0) return nullptr;
    std::memcpy(packet_->data, data.data(), data.size());
    int got_frame = 0;
    const int result = anypsp_decode_one(context_, frame_, &got_frame, packet_);
    av_packet_unref(packet_);
    if (result <= 0 || got_frame == 0) return nullptr;
    used = std::min(static_cast<size_t>(result), data.size());
    return frame_;
}

void Codec::hold_back(uint32_t pictures) { context_->has_b_frames = static_cast<int>(pictures); }

void Codec::reset() { avcodec_flush_buffers(context_); }

AvcDecoder::AvcDecoder() : codec_(Codec::Kind::Avc) {}

void AvcDecoder::receive(std::deque<Picture>& pictures) {
    while (const AVFrame* frame = codec_.receive()) {
        auto picture = to_picture(*frame);
        if (!picture) continue;
        if (frame->pts >= 0) picture->unit = units_[static_cast<size_t>(frame->pts) % units_.size()];
        pictures.push_back(std::move(*picture));
    }
}

bool AvcDecoder::decode(std::span<const uint8_t> access_unit, std::deque<Picture>& pictures) {
    if (access_unit.empty()) return false;
    timing_.next(access_unit);
    if (timing_.too_many_references()) return false;
    codec_.hold_back(timing_.held());
    units_[static_cast<size_t>(count_) % units_.size()] = timing_.unit();
    const bool good = codec_.send(access_unit, count_++);
    receive(pictures);
    return good;
}

void AvcDecoder::finish(std::deque<Picture>& pictures) {
    codec_.send({});
    receive(pictures);
    codec_.reset();
    timing_.restart();
}

namespace {

/// The AudioSpecificConfig of MPEG-4 for AAC LC.
std::array<uint8_t, 2> aac_setup(uint32_t sample_rate, uint32_t channels) {
    constexpr std::array<uint32_t, 12> kRates{96000, 88200, 64000, 48000, 44100, 32000,
                                              24000, 22050, 16000, 12000, 11025, 8000};
    constexpr uint32_t kLowComplexity = 2;
    const auto rate = std::find(kRates.begin(), kRates.end(), sample_rate);
    if (rate == kRates.end()) throw std::runtime_error("Unknown sample rate of AAC data");
    const uint32_t bits = kLowComplexity << 11 | static_cast<uint32_t>(rate - kRates.begin()) << 7 | channels << 3;
    return {static_cast<uint8_t>(bits >> 8), static_cast<uint8_t>(bits)};
}

} // namespace

AacDecoder::AacDecoder(uint32_t sample_rate, uint32_t channels, bool has_headers)
    : codec_(Codec::Kind::Aac,
             has_headers ? std::span<const uint8_t>{} : std::span<const uint8_t>(aac_setup(sample_rate, channels))) {}

namespace {

/// Appends the sound as 16-bit stereo.
bool append_samples(const AVFrame& sound, std::vector<int16_t>& samples) {
    if (sound.format != AV_SAMPLE_FMT_FLTP || sound.ch_layout.nb_channels < 1) return false;
    const auto* const left = reinterpret_cast<const float*>(sound.extended_data[0]);
    const auto* const right =
        sound.ch_layout.nb_channels > 1 ? reinterpret_cast<const float*>(sound.extended_data[1]) : left;
    for (int i = 0; i < sound.nb_samples; ++i) {
        for (const float* channel : {left, right}) {
            samples.push_back(static_cast<int16_t>(std::lrintf(std::clamp(channel[i] * 32768.0f, -32768.0f, 32767.0f))));
        }
    }
    return true;
}

} // namespace

size_t AacDecoder::decode_first(std::span<const uint8_t> data, std::vector<int16_t>& samples) {
    size_t used = 0;
    const AVFrame* const sound = codec_.decode_first(data, used);
    return sound && append_samples(*sound, samples) ? used : 0;
}

bool AacDecoder::decode(std::span<const uint8_t> frame, std::vector<int16_t>& samples) {
    if (frame.empty() || !codec_.send(frame)) return false;
    bool any = false;
    while (const AVFrame* sound = codec_.receive()) {
        if (!append_samples(*sound, samples)) return false;
        any = true;
    }
    return any;
}

std::optional<Picture> decode_jpeg(std::span<const uint8_t> file) {
    Codec codec(Codec::Kind::Jpeg);
    if (file.empty() || !codec.send(file)) return std::nullopt;
    codec.send({});
    const AVFrame* const frame = codec.receive();
    return frame ? to_picture(*frame) : std::nullopt;
}

} // namespace anypsp::media
