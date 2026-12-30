// The video, picture and AAC decoders.
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/decoders.hpp"
#include "media/mpeg_stream.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"
#include "unit/video_fixture.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <string>
#include <span>
#include <vector>

namespace {

using anypsp::tests::TinyVideo;

// A red picture of 16 x 8 pixels with a quarter of the color samples.
constexpr uint8_t kJpeg[] = {
    0xFF, 0xD8, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03, 0x03, 0x03, 0x03, 0x04,
    0x03, 0x03, 0x04, 0x05, 0x08, 0x05, 0x05, 0x04, 0x04, 0x05, 0x0A, 0x07, 0x07, 0x06, 0x08, 0x0C, 0x0A, 0x0C,
    0x0C, 0x0B, 0x0A, 0x0B, 0x0B, 0x0D, 0x0E, 0x12, 0x10, 0x0D, 0x0E, 0x11, 0x0E, 0x0B, 0x0B, 0x10, 0x16, 0x10,
    0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0C, 0x0F, 0x17, 0x18, 0x16, 0x14, 0x18, 0x12, 0x14, 0x15, 0x14, 0xFF,
    0xDB, 0x00, 0x43, 0x01, 0x03, 0x04, 0x04, 0x05, 0x04, 0x05, 0x09, 0x05, 0x05, 0x09, 0x14, 0x0D, 0x0B, 0x0D,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0xFF, 0xC0, 0x00, 0x11,
    0x08, 0x00, 0x08, 0x00, 0x10, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00,
    0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00,
    0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03,
    0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81,
    0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A,
    0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64,
    0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86,
    0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
    0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6,
    0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5,
    0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xC4, 0x00,
    0x1F, 0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00,
    0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02,
    0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08,
    0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24,
    0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63,
    0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84,
    0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4,
    0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4,
    0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2, 0xE3, 0xE4,
    0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xDA, 0x00,
    0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00, 0xF1, 0x4A, 0x28, 0xA2, 0xBF, 0x37, 0x3F,
    0xB5, 0x4F, 0xFF, 0xD9};

void video_tests() {
    anypsp::media::AvcDecoder decoder;
    std::deque<anypsp::media::Picture> pictures;
    for (uint8_t i = 0; i < 4; ++i) {
        EXPECT_TRUE(decoder.decode(TinyVideo::picture(static_cast<uint8_t>(40 + i), 90, 200, i == 0), pictures));
        EXPECT_EQ(pictures.size(), static_cast<size_t>(i)); // each comes out one step later
    }
    decoder.finish(pictures);
    EXPECT_EQ(pictures.size(), 4u);
    for (size_t i = 0; i < pictures.size(); ++i) {
        const auto& picture = pictures[i];
        EXPECT_EQ(picture.width, 16);
        EXPECT_EQ(picture.height, 16);
        EXPECT_EQ(picture.chroma_width, 8);
        EXPECT_TRUE(std::all_of(picture.y.begin(), picture.y.end(), [&](uint8_t v) { return v == 40 + i; }));
        EXPECT_TRUE(std::all_of(picture.cb.begin(), picture.cb.end(), [](uint8_t v) { return v == 90; }));
        EXPECT_TRUE(std::all_of(picture.cr.begin(), picture.cr.end(), [](uint8_t v) { return v == 200; }));
    }
    pictures.clear();
    EXPECT_TRUE(!decoder.decode(std::array<uint8_t, 4>{1, 2, 3, 4}, pictures));
    EXPECT_TRUE(decoder.decode(TinyVideo::picture(70, 90, 200), pictures)); // goes on after an error
    decoder.finish(pictures);
    EXPECT_EQ(pictures.size(), 1u);
}

void jpeg_tests() {
    const auto picture = anypsp::media::decode_jpeg(kJpeg);
    EXPECT_TRUE(picture.has_value());
    if (picture) {
        EXPECT_EQ(picture->width, 16);
        EXPECT_EQ(picture->height, 8);
        EXPECT_EQ(picture->chroma_width, 8);
        EXPECT_EQ(picture->chroma_height, 4);
        EXPECT_TRUE(std::abs(picture->y[0] - 88) <= 2); // brightness of (200, 40, 40)
    }
    EXPECT_TRUE(!anypsp::media::decode_jpeg({}).has_value());
    EXPECT_TRUE(!anypsp::media::decode_jpeg(std::span<const uint8_t>(kJpeg).first(20)).has_value());
}

void aac_tests() {
    anypsp::media::AacDecoder decoder(44100, 2, false);
    constexpr std::array<uint8_t, 6> silence{0x21, 0x10, 0x04, 0x60, 0x8C, 0x1C};
    std::vector<int16_t> samples;
    EXPECT_TRUE(decoder.decode(silence, samples));
    EXPECT_EQ(samples.size(), 2048u);
    EXPECT_TRUE(std::all_of(samples.begin(), samples.end(), [](int16_t v) { return v == 0; }));
    EXPECT_TRUE(!decoder.decode({}, samples));

    // Only the first frame counts, and its size is reported.
    std::vector<uint8_t> two(silence.begin(), silence.end());
    two.insert(two.end(), silence.begin(), silence.end());
    samples.clear();
    EXPECT_EQ(decoder.decode_first(two, samples), silence.size());
    EXPECT_EQ(samples.size(), 2048u);
}

/// A packet of 2048 bytes with a part of one stream. Video parts have a time if it is not negative.
std::vector<uint8_t> make_packet(uint8_t stream, int part, int64_t time, std::span<const uint8_t> data) {
    std::vector<uint8_t> out{0, 0, 1, 0xBA, 0x44, 0, 4, 0, 4, 1, 0, 0, 3, 0xF8};
    const size_t header = 3u + (time >= 0 ? 5u : 0u) + (part >= 0 ? 4u : 0u);
    const size_t length = header + data.size();
    out.insert(out.end(), {0, 0, 1, stream, static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), 0x81});
    out.push_back(time >= 0 ? 0x80 : 0);
    out.push_back(time >= 0 ? 5 : 0);
    if (time >= 0) {
        out.insert(out.end(), {static_cast<uint8_t>(0x21 | (time >> 30 & 7) << 1), static_cast<uint8_t>(time >> 22),
                               static_cast<uint8_t>((time >> 15 & 0x7F) << 1 | 1), static_cast<uint8_t>(time >> 7),
                               static_cast<uint8_t>((time & 0x7F) << 1 | 1)});
    }
    if (part >= 0) out.insert(out.end(), {static_cast<uint8_t>(part), 0, 0, 0});
    out.insert(out.end(), data.begin(), data.end());
    const size_t padding = 2048 - out.size() - 6;
    out.insert(out.end(), {0, 0, 1, 0xBE, static_cast<uint8_t>(padding >> 8), static_cast<uint8_t>(padding)});
    out.resize(2048, 0xFF);
    return out;
}

void packet_tests() {
    using namespace anypsp::media;
    PacketStream packets;
    const StreamId video = avc_stream(0), sound = atrac_stream(1);
    packets.add_stream(video);
    packets.add_stream(sound);
    const auto picture = TinyVideo::picture(50, 90, 200);
    // One frame of sound in two packets, with a video packet and one of an unknown stream in between.
    std::vector<uint8_t> frame(8 + 24, 7);
    frame[0] = 0x0F, frame[1] = 0xD0, frame[2] = 0x28, frame[3] = 2;
    packets.add_packet(make_packet(0xBD, 1, 3000, std::span(frame).first(10)));
    EXPECT_TRUE(!packets.next(sound).has_value());
    packets.add_packet(make_packet(0xE0, -1, 0x123456789, picture));
    packets.add_packet(make_packet(0xE3, -1, -1, picture));
    packets.add_packet(make_packet(0xBD, 1, -1, std::span(frame).subspan(10)));
    EXPECT_EQ(packets.take_used_packets(), 0u); // the first one is still needed
    EXPECT_EQ(packets.held_packets(), 4u);
    const auto sound_unit = packets.next(sound);
    EXPECT_TRUE(sound_unit && sound_unit->data == frame && sound_unit->shown_at == 3000);
    EXPECT_EQ(packets.take_used_packets(), 1u); // the picture waits in the second
    const auto video_unit = packets.next(video);
    EXPECT_TRUE(video_unit && video_unit->data == picture && video_unit->shown_at == 0x123456789);
    EXPECT_EQ(packets.take_used_packets(), 3u);
    EXPECT_TRUE(!packets.next(video).has_value());

    std::vector<uint8_t> header(2048);
    EXPECT_TRUE(!read_psmf_header(header).has_value());
    std::memcpy(header.data(), "PSMF0014", 8);
    header[10] = 8;    // the packets begin at 2048
    header[14] = 0x10; // and take 4096 bytes
    header[0x59] = 90;
    header[0x81] = 2;
    const std::array<uint8_t, 32> streams{0xE0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 30, 17, 0, 0,
                                          0xBD, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  2, 2};
    std::copy(streams.begin(), streams.end(), header.begin() + 0x82);
    const auto info = read_psmf_header(header);
    EXPECT_TRUE(info && info->stream_offset == 2048 && info->stream_size == 4096 && info->start_time == 90);
    EXPECT_TRUE(info && info->streams.size() == 2);
    if (info && info->streams.size() == 2) {
        EXPECT_TRUE(info->streams[0].id == video && info->streams[0].width == 480 && info->streams[0].height == 272);
        EXPECT_TRUE(info->streams[1].id == sound && info->streams[1].type == 1);
    }
}

/// The libraries for programs, without threads.
void library_tests() {
    using namespace anypsp;
    static GuestMemory mem;
    nid::NidRegistry nids;
    prx::register_sce_jpeg(nids);
    prx::register_sce_aac(nids);
    CpuContext ctx{};
    ctx.mem = &mem;
    const auto call = [&](const char* library, const char* name, std::initializer_list<uint32_t> args) {
        std::copy(args.begin(), args.end(), ctx.r.begin() + 4);
        const auto* entry = nids.lookup(library, nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->handler);
        if (entry && entry->handler) entry->handler(&ctx);
        return ctx.r[2];
    };
    constexpr uint32_t file = 0x08900000u, target = 0x08910000u, planes = 0x08920000u, info = 0x08930000u;
    mem.write_block(file, kJpeg, sizeof(kJpeg));
    constexpr uint32_t size = sizeof(kJpeg), picture_size = 16u << 16 | 8u;
    EXPECT_EQ(call("sceJpeg", "sceJpegCreateMJpeg", {16, 8}), 0x80650039u); // not started
    EXPECT_EQ(call("sceJpeg", "sceJpegInitMJpeg", {}), 0u);
    EXPECT_EQ(call("sceJpeg", "sceJpegDecodeMJpeg", {file, size, target, 0}), 0x80650020u); // no size given
    EXPECT_EQ(call("sceJpeg", "sceJpegCreateMJpeg", {32, 8}), 0u);
    EXPECT_EQ(call("sceJpeg", "sceJpegGetOutputInfo", {file, size, info, 0}), 192u);
    EXPECT_EQ(mem.read_u32(info), 0x20202u);
    EXPECT_EQ(call("sceJpeg", "sceJpegDecodeMJpeg", {file, 0, target, 0}), 0x80650004u);
    EXPECT_EQ(call("sceJpeg", "sceJpegDecodeMJpeg", {file, size, target, 0}), picture_size);
    const uint32_t pixel = mem.read_u32(target + (7u * 32u + 15u) * 4u);
    EXPECT_TRUE(std::abs(static_cast<int>(pixel & 0xFF) - 200) <= 4 && (pixel >> 8 & 0xFF) < 48 && pixel >> 24 == 0);
    EXPECT_EQ(mem.read_u32(target + 16u * 4u), 0u); // right of the picture
    EXPECT_EQ(call("sceJpeg", "sceJpegDecodeMJpegYCbCr", {file, size, planes, 191, 0}), 0x80650041u);
    EXPECT_EQ(call("sceJpeg", "sceJpegDecodeMJpegYCbCr", {file, size, planes, 192, 0}), picture_size);
    EXPECT_EQ(call("sceJpeg", "sceJpegCsc", {target + 0x1000u, planes, picture_size, 32, 0x20202u}), 0u);
    EXPECT_EQ(mem.read_u32(target + 0x1000u + (7u * 32u + 15u) * 4u), pixel);
    EXPECT_EQ(call("sceJpeg", "sceJpegDeleteMJpeg", {}), 0u);
    EXPECT_EQ(call("sceJpeg", "sceJpegFinishMJpeg", {}), 0u);

    // An AAC file of three silent frames with ADTS headers, played twice.
    constexpr std::array<uint8_t, 13> frame{0xFF, 0xF1, 0x50, 0x80, 0x01, 0xBF, 0xFC, 0x21, 0x10, 0x04, 0x60, 0x8C, 0x1C};
    constexpr uint32_t arguments = 0x08940000u, input = 0x08950000u, sound = 0x08960000u, out = 0x08940100u;
    const std::array<uint32_t, 10> values{0, 0, 39, 0, input, 8192, sound, 16384, 44100, 0};
    mem.write_block(arguments, values.data(), sizeof(values));
    EXPECT_EQ(call("sceAac", "sceAacInit", {arguments}), 0x80691201u); // no resources yet
    EXPECT_EQ(call("sceAac", "sceAacInitResource", {1}), 0u);
    EXPECT_EQ(call("sceAac", "sceAacInit", {arguments}), 0u);
    EXPECT_EQ(call("sceAac", "sceAacSetLoopNum", {0, 1}), 0u);
    for (int round = 0; round < 2; ++round) {
        EXPECT_EQ(call("sceAac", "sceAacCheckStreamDataNeeded", {0}), 1u);
        EXPECT_EQ(call("sceAac", "sceAacGetInfoToAddStreamData", {0, out, out + 4, out + 8}), 0u);
        EXPECT_EQ(mem.read_u32(out + 8), 0u);
        for (uint32_t i = 0; i < 3; ++i) mem.write_block(mem.read_u32(out) + i * 13, frame.data(), frame.size());
        EXPECT_EQ(call("sceAac", "sceAacNotifyAddStreamData", {0, 39}), 0u);
        EXPECT_EQ(call("sceAac", "sceAacCheckStreamDataNeeded", {0}), 0u);
        for (uint32_t i = 0; i < 3; ++i) {
            EXPECT_EQ(call("sceAac", "sceAacDecode", {0, out}), 4096u);
            EXPECT_EQ(mem.read_u32(out), sound + (i + static_cast<uint32_t>(round)) % 2 * 8192u);
        }
        EXPECT_EQ(call("sceAac", "sceAacGetSumDecodedSample", {0}), 3072u);
        EXPECT_EQ(call("sceAac", "sceAacDecode", {0, out}), 0u);
    }
    EXPECT_EQ(call("sceAac", "sceAacCheckStreamDataNeeded", {0}), 0u); // that was the last time
    EXPECT_EQ(call("sceAac", "sceAacExit", {0}), 0u);

    // Pictures also reach video memory through its mirrors, which are only contiguous for 32 bytes.
    media::Picture white{16, 2, 8, 1, false, std::vector<uint8_t>(32, 235), std::vector<uint8_t>(8, 128),
                         std::vector<uint8_t>(8, 128)};
    EXPECT_TRUE(prx::write_picture(mem, 0x04600000u, 64, 3, white, {0, 0, 16, 2}));
    EXPECT_EQ(mem.read_u32(0x04600000u + 60u), 0xFFFFFFu);
    EXPECT_TRUE(!prx::write_picture(mem, 0x0BFFFFF0u, 64, 3, white, {0, 0, 16, 2}));
}

/// The decoder that programs call for single pictures.
void picture_decoder_tests() {
    using namespace anypsp;
    constexpr uint32_t kContext = 0x08900000, kInfo = 0x08900100, kList = 0x08900200, kDetails = 0x08900300;
    constexpr uint32_t kSei = 0x08900400, kRequest = 0x08900500, kData = 0x08901000, kPlanes = 0x08902000;
    constexpr uint32_t kFailed = 0xFFFFFFFFu, kInvalid = 0x806201FEu;
    nid::NidRegistry nids;
    GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    prx::register_all_prx_modules(nids);
    const auto run = [&](uint32_t id, std::initializer_list<uint32_t> arguments) {
        std::copy(arguments.begin(), arguments.end(), ctx.r.begin() + 4);
        const auto* entry = nids.lookup("sceVideocodec", id);
        EXPECT_TRUE(entry != nullptr);
        if (!entry) return kFailed;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    const auto call = [&](const char* name, std::initializer_list<uint32_t> arguments) {
        return run(nid::compute_nid(name), arguments);
    };
    const std::vector<uint8_t> zeros(0x3000, 0);
    mem.write_block(kContext, zeros.data(), zeros.size());
    mem.write_u32(kContext + 0x10, kInfo);
    mem.write_u32(kContext + 0x2C, kList);
    mem.write_u32(kContext + 0x30, kDetails);
    mem.write_u32(kContext + 0x50, kSei);

    EXPECT_EQ(call("sceVideocodecOpen", {kContext, 2}), kFailed);
    EXPECT_EQ(call("sceVideocodecOpen", {0, 0}), kFailed);
    EXPECT_EQ(call("sceVideocodecOpen", {kContext, 0}), 0u);
    EXPECT_EQ(mem.read_u32(kContext + 0x18), 0x3C2Cu);
    EXPECT_EQ(mem.read_u32(kInfo), 0x1F6400u);
    EXPECT_EQ(call("sceVideocodecGetEDRAM", {kContext, 0}), 0u);
    const uint32_t edram = mem.read_u32(kContext + 0x14);
    EXPECT_TRUE(edram != 0 && edram % 64 == 0);
    EXPECT_EQ(call("sceVideocodecInit", {kContext, 0}), 0u);
    EXPECT_EQ(mem.read_u32(kContext + 0x0C), edram + 8);

    std::array<uint32_t, 3> places{};
    for (uint8_t i = 0; i < 4; ++i) {
        const auto data = TinyVideo::picture(static_cast<uint8_t>(40 + i), 90, 200, i == 0);
        mem.write_block(kData, data.data(), data.size());
        mem.write_u32(kContext + 0x24, kData);
        mem.write_u32(kContext + 0x28, static_cast<uint32_t>(data.size()));
        EXPECT_EQ(call("sceVideocodecDecode", {kContext, 0}), 0u);
        EXPECT_EQ(mem.read_u32(kInfo + 32), i > 0 ? 1u : 0u); // each comes out one step later
        EXPECT_EQ(mem.read_u32(kInfo + 36), i > 0 ? 0u : 1u);
        if (i == 0) continue;
        EXPECT_EQ(mem.read_u32(kInfo + 8), 16u);
        EXPECT_EQ(mem.read_u32(kInfo + 12), 16u);
        places[i - 1u] = mem.read_u32(kList);
        EXPECT_EQ(mem.read_u8(places[i - 1u] + 127), 39u + i);
        EXPECT_EQ(mem.read_u8(mem.read_u32(kList + 16)), 90u); // blue and red take turns
        EXPECT_EQ(mem.read_u8(mem.read_u32(kList + 16) + 1), 200u);
        EXPECT_EQ(mem.read_u32(kSei + 24), (i - 1u) * 2u);
    }
    EXPECT_TRUE(places[0] != places[1] && places[1] != places[2] && places[0] != places[2]);
    EXPECT_EQ(mem.read_u8(places[0]), 40u); // the earlier pictures are still there
    EXPECT_EQ(call("sceVideocodecDecode", {kContext, 1}), kFailed);

    // Into three plain planes.
    constexpr uint32_t kToPlanes = 0xD95C24D5u;
    constexpr std::array<uint32_t, 8> kParts{12, 28, 16, 32, 20, 36, 24, 40};
    mem.write_u32(kRequest, 16);
    mem.write_u32(kRequest + 4, 16);
    for (uint32_t i = 0; i < 8; ++i) mem.write_u32(kRequest + kParts[i], mem.read_u32(kList + i * 4));
    mem.write_u32(kRequest + 44, kPlanes);
    mem.write_u32(kRequest + 48, kPlanes + 256);
    mem.write_u32(kRequest + 52, kPlanes + 320);
    EXPECT_EQ(run(kToPlanes, {kRequest}), 0u);
    EXPECT_EQ(mem.read_u8(kPlanes + 255), 42u);
    EXPECT_EQ(mem.read_u8(kPlanes + 256), 90u);
    EXPECT_EQ(mem.read_u8(kPlanes + 383), 200u);
    mem.write_u32(kRequest, 24); // not a multiple of 16
    EXPECT_EQ(run(kToPlanes, {kRequest}), kInvalid);

    EXPECT_EQ(call("sceVideocodecStop", {kContext, 0}), 0u);
    EXPECT_EQ(call("sceVideocodecDelete", {kContext, 0}), 0u);
    EXPECT_EQ(call("sceVideocodecReleaseEDRAM", {kContext}), 0u);
    EXPECT_EQ(mem.read_u32(kContext + 0x14), 0u);
}

} // namespace

void run_media_tests() {
    video_tests();
    jpeg_tests();
    aac_tests();
    packet_tests();
    library_tests();
    picture_decoder_tests();
}
