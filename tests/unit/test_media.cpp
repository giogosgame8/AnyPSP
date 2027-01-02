// The video, picture and AAC decoders.
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/decoders.hpp"
#include "media/mp4_file.hpp"
#include "media/mpeg_stream.hpp"
#include "runtime/dispatch.hpp"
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
#include <utility>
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
        EXPECT_EQ(pictures.size(), i < 3 ? 0u : 1u); // three wait inside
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

/// Pictures that come out with each of six access units when all are shown `show` fields after they are decoded.
std::string pictures_by_unit(uint32_t show) {
    anypsp::media::AvcDecoder decoder;
    std::string counts;
    for (uint32_t i = 0; i < 6; ++i) {
        std::deque<anypsp::media::Picture> pictures;
        // From the fourth on another video follows, whose times start again.
        const TinyVideo::Delays delays{i % 3 * 2, show};
        EXPECT_TRUE(decoder.decode(TinyVideo::picture(static_cast<uint8_t>(40 + i), 90, 200, i % 3 == 0, 1, delays), pictures));
        counts += std::to_string(pictures.size());
    }
    return counts;
}

void picture_timing_tests() {
    EXPECT_EQ(pictures_by_unit(0), std::string("111111"));
    EXPECT_EQ(pictures_by_unit(2), std::string("011111"));
    EXPECT_EQ(pictures_by_unit(4), std::string("001111"));
    std::deque<anypsp::media::Picture> pictures;
    EXPECT_TRUE(anypsp::media::AvcDecoder().decode(TinyVideo::picture(40, 90, 200, true, 3), pictures));
    EXPECT_TRUE(!anypsp::media::AvcDecoder().decode(TinyVideo::picture(40, 90, 200, true, 4), pictures));
}

// ---- MP4 files

using Bytes = std::vector<uint8_t>;

Bytes be32(std::initializer_list<uint32_t> words) {
    Bytes out;
    for (const uint32_t word : words) {
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(word >> shift));
    }
    return out;
}
Bytes join(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
}
Bytes box(const char* name, const Bytes& content) {
    return join({be32({static_cast<uint32_t>(content.size() + 8)}), Bytes(name, name + 4), content});
}

/// The parts of a video, without start codes, that have (or do not have) parameters in them.
std::vector<Bytes> video_parts(const Bytes& unit, bool parameters) {
    std::vector<Bytes> parts;
    for (size_t i = 0; i + 4 <= unit.size(); ++i) {
        if (unit[i] == 0 && unit[i + 1] == 0 && unit[i + 2] == 0 && unit[i + 3] == 1) {
            parts.emplace_back();
            i += 3;
        } else {
            parts.back().push_back(unit[i]);
        }
        if (i + 5 > unit.size()) parts.back().insert(parts.back().end(), unit.begin() + static_cast<std::ptrdiff_t>(i) + 1, unit.end());
    }
    std::erase_if(parts, [&](const Bytes& part) {
        const int type = part[0] & 31;
        return (type == 7 || type == 8) != parameters;
    });
    return parts;
}

constexpr uint32_t kPictures = 5, kSoundFrames = 3;
constexpr std::array<uint8_t, 6> kSilence{0x21, 0x10, 0x04, 0x60, 0x8C, 0x1C};

/// Five pictures at 30 per second, of which the first and the fourth can be decoded on their own, and three sound frames.
Bytes make_mp4() {
    const auto parameters = video_parts(TinyVideo::picture(0, 0, 0), true);
    Bytes setup{1, 66, 0, 10, 0xFF, 0xE1};
    for (const Bytes& set : parameters) {
        if (&set != &parameters.front()) setup.push_back(1);
        setup.push_back(0);
        setup.push_back(static_cast<uint8_t>(set.size()));
        setup.insert(setup.end(), set.begin(), set.end());
    }
    const Bytes start = box("ftyp", Bytes{'M', 'S', 'N', 'V', 0, 0, 0, 0});
    Bytes data, sizes;
    for (uint32_t i = 0; i < kPictures; ++i) {
        const size_t before = data.size();
        for (const Bytes& part : video_parts(TinyVideo::picture(static_cast<uint8_t>(40 + i), 90, 200, false), false)) {
            data = join({data, be32({static_cast<uint32_t>(part.size())}), part});
        }
        sizes = join({sizes, be32({static_cast<uint32_t>(data.size() - before)})});
    }
    const uint32_t first = static_cast<uint32_t>(start.size()) + 8, sound = first + static_cast<uint32_t>(data.size());
    const uint32_t third = first + 2 * static_cast<uint32_t>(data.size() / kPictures);
    for (uint32_t i = 0; i < kSoundFrames; ++i) data.insert(data.end(), kSilence.begin(), kSilence.end());

    const auto track = [](uint32_t scale, uint32_t duration, const Bytes& tables) {
        return box("trak", box("mdia", join({box("mdhd", be32({0, 0, 0, scale, duration, 0})),
                                              box("minf", box("stbl", tables))})));
    };
    const Bytes video = track(3000, kPictures * 100, join({
        box("stsd", join({be32({0, 1}), box("avc1", join({Bytes(78), box("avcC", setup)}))})),
        box("stts", be32({0, 1, kPictures, 100})),
        box("ctts", be32({0, 2, 1, 0, kPictures - 1, 100})),
        box("stss", be32({0, 2, 1, 4})),
        box("stsc", be32({0, 2, 1, 2, 1, 2, 3, 1})), // two in the first chunk, then three
        box("stsz", join({be32({0, 0, kPictures}), sizes})),
        box("stco", be32({0, 2, first, third})),
    }));
    Bytes sound_entry(28);
    sound_entry[17] = 2;
    const Bytes audio = track(44100, kSoundFrames * 1024, join({
        box("stsd", join({be32({0, 1}), box("mp4a", sound_entry)})),
        box("stts", be32({0, 1, kSoundFrames, 1024})),
        box("stsc", be32({0, 1, 1, kSoundFrames, 1})),
        box("stsz", be32({0, 6, kSoundFrames})),
        box("stco", be32({0, 1, sound})),
    }));
    return join({start, box("mdat", data), box("moov", join({box("mvhd", be32({0, 0, 0, 1000, 200})), video, audio}))});
}

Bytes g_file;
uint64_t g_file_position = 0;

void mp4_tests() {
    g_file = make_mp4();
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    ctx.mem = &mem;
    ctx.r[29] = 0x08B00000u;
    constexpr uint32_t kSeek = 0x08911000u, kRead = 0x08911100u;
    anypsp::DispatchTable dispatch;
    dispatch.register_function(kSeek, [](anypsp::CpuContext* c) {
        EXPECT_EQ(c->r[4], 0x1234u);
        g_file_position = uint64_t{c->r[7]} << 32 | c->r[6];
        c->r[2] = c->r[6];
        c->r[3] = c->r[7];
    });
    dispatch.register_function(kRead, [](anypsp::CpuContext* c) {
        const size_t left = g_file.size() - std::min<size_t>(g_file.size(), g_file_position);
        const size_t count = std::min<size_t>(left, c->r[6]);
        if (count) c->mem->write_block(c->r[5], g_file.data() + g_file_position, count);
        g_file_position += count;
        c->r[2] = static_cast<uint32_t>(count);
    });
    ctx.dispatch_table = &dispatch;
    const auto call = [&](const char* library, const char* name, std::initializer_list<uint32_t> arguments) {
        std::copy(arguments.begin(), arguments.end(), ctx.r.begin() + 4);
        const auto* entry = nids.lookup(library, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented);
        if (entry) entry->handler(&ctx);
        return ctx.r[2];
    };
    const auto mp4 = [&](const char* name, std::initializer_list<uint32_t> arguments) { return call("sceMp4", name, arguments); };

    constexpr uint32_t kMovie = 0x08900000u, kCalls = 0x08900100u, kTrack = 0x08900200u, kSoundTrack = 0x08900400u;
    constexpr uint32_t kOut = 0x08900600u, kAu = 0x08900700u, kReadBuffer = 0x08901000u;
    constexpr uint32_t kMemory = 0x08910000u - 0x8000u, kData = 0x08920000u, kPicture = 0x08930000u, kMpegMemory = 0x08A00000u;
    constexpr uint32_t kVideoType = 0x11, kSoundType = 0x20, kNone = 0xFFFFFFFFu;
    const auto word = [&](uint32_t i) { return mem.read_u32(kOut + i * 4); };
    for (const uint32_t value : {0x1234u, 0u, kSeek, kRead}) mem.write_u32(kCalls + (value == kSeek ? 8u : value == kRead ? 12u : value ? 0u : 4u), value);

    EXPECT_EQ(mp4("sceMp4Init", {1, 1}), 0u);
    EXPECT_EQ(mp4("sceMp4GetMovieInfo", {kMovie, kOut}), 0x80617003u); // none yet
    const Bytes whole = std::exchange(g_file, Bytes(100, 7));
    EXPECT_TRUE(mp4("sceMp4Create", {kMovie, kCalls, kReadBuffer, 64}) != 0u); // not an MP4 file
    g_file = whole;
    for (const size_t cut : {size_t{30}, whole.size() - 20}) {
        g_file.resize(cut);
        EXPECT_TRUE(mp4("sceMp4Create", {kMovie, kCalls, kReadBuffer, 64}) != 0u);
        g_file = whole;
    }
    EXPECT_EQ(mp4("sceMp4Create", {kMovie, kCalls, kReadBuffer, 64}), 0u);
    EXPECT_EQ(mp4("sceMp4GetMovieInfo", {kMovie, kOut}), 0u);
    EXPECT_EQ(word(0), 2u);
    EXPECT_EQ(word(2), 18000u); // 0.2 s
    EXPECT_EQ(mp4("sceMp4GetNumberOfSpecificTrack", {kMovie, kVideoType}), 1u);
    EXPECT_EQ(mp4("sceMp4GetNumberOfSpecificTrack", {kMovie, 0x40}), 0u);

    // Room for two pictures at a time, so that the ring buffer goes round.
    EXPECT_EQ(mp4("sceMp4RegistTrack", {kMovie, kVideoType, 0, kCalls, kTrack}), 0u);
    const uint32_t size = mp4("sceMp4TrackSampleBufQueryMemSize", {kVideoType, 2, 500, 0, 128});
    EXPECT_EQ(size, 1000u + 128u + 128u + 256u);
    EXPECT_EQ(mp4("sceMp4TrackSampleBufConstruct", {kMovie, kTrack, kMemory, size, 2, 500, 0, 128}), 0u);
    EXPECT_EQ(mp4("sceMp4GetAvcTrackInfoData", {kMovie, kTrack, kOut}), 0u);
    EXPECT_EQ(word(1), 15000u);
    EXPECT_EQ(word(2), kPictures);
    EXPECT_EQ(mp4("sceMp4PutSampleNum", {kMovie, kTrack, kPictures}), 0x80617006u);
    EXPECT_EQ(mp4("sceMp4PutSampleNum", {kMovie, kTrack, 0}), 0u);
    EXPECT_EQ(mp4("sceMp4SearchSyncSampleNum", {kMovie, kTrack, 1, 0}), 3u);
    EXPECT_EQ(mp4("sceMp4SearchSyncSampleNum", {kMovie, kTrack, 0, 3}), 0u);
    EXPECT_EQ(mp4("sceMp4SearchSyncSampleNum", {kMovie, kTrack, 0, 4}), 3u);
    EXPECT_EQ(mp4("sceMp4SearchSyncSampleNum", {kMovie, kTrack, 2, 4}), 0x80617003u);
    EXPECT_EQ(mp4("sceMp4GetSampleInfo", {kMovie, kTrack, 2, kOut}), 0u);
    EXPECT_EQ(word(0), 2u);
    EXPECT_EQ(word(4), 3000u);
    EXPECT_EQ(word(7), 6000u);
    EXPECT_EQ(word(9), 9000u); // shown one picture later

    EXPECT_EQ(call("sceMpeg", "sceMpegCreate", {kOut + 0x80u, kMpegMemory, 0x10000, 0, 16, 0, 0}), 0u);
    EXPECT_EQ(mp4("sceMp4InitAu", {kMovie, kData, kAu}), 0u);
    EXPECT_EQ(mp4("sceMp4GetAvcAu", {kMovie, kTrack, kAu, 0}), 0x8061700Au); // nothing loaded
    mem.write_u32(kOut + 0x90u, kPicture);
    uint32_t loaded = 0, shown = 0;
    for (uint32_t i = 0; i < kPictures; ++i) {
        loaded += mp4("sceMp4TrackSampleBufPut", {kMovie, kTrack, 9});
        EXPECT_EQ(loaded, std::min(i + 2, kPictures));
        EXPECT_EQ(mp4("sceMp4TrackSampleBufAvailableSize", {kMovie, kTrack, kOut, 0}), 0u);
        EXPECT_EQ(word(0), 2u - (loaded - i));
        EXPECT_EQ(mp4("sceMp4GetAvcAu", {kMovie, kTrack, kAu, kOut}), 0u);
        EXPECT_EQ(word(0), i);
        EXPECT_EQ(mem.read_u32(kAu + 4), i == 0 ? 0u : (i + 1) * 3000u);
        EXPECT_EQ(mem.read_u32(kAu + 12), i * 3000u);
        EXPECT_EQ(call("sceMpeg", "sceMpegAvcDecode", {kOut + 0x80u, kAu, 16, kOut + 0x90u, kOut + 0x94u}), 0u);
        shown += mem.read_u32(kOut + 0x94u);
    }
    EXPECT_EQ(shown, kPictures - 3);
    EXPECT_EQ(mp4("sceMp4TrackSampleBufPut", {kMovie, kTrack, 1}), 0u); // the end
    EXPECT_EQ(mp4("sceMp4GetAvcAu", {kMovie, kTrack, kAu, 0}), 0x8061700Au);

    EXPECT_EQ(mp4("sceMp4RegistTrack", {kMovie, kSoundType, 0, kCalls, kSoundTrack}), 0u);
    EXPECT_EQ(mp4("sceMp4TrackSampleBufConstruct", {kMovie, kSoundTrack, kMemory + 0x1000u, 0x1000, 4, 64, 0, 256}), 0u);
    EXPECT_EQ(mp4("sceMp4GetAacTrackInfoData", {kMovie, kSoundTrack, kOut}), 0u);
    EXPECT_EQ(word(2), kSoundFrames);
    EXPECT_EQ(word(3), 44100u);
    EXPECT_EQ(word(4), 2u);
    EXPECT_EQ(mp4("sceMp4TrackSampleBufPut", {kMovie, kSoundTrack, 4}), kSoundFrames);
    EXPECT_EQ(mp4("sceMp4GetAacAu", {kMovie, kSoundTrack, kAu, 0}), 0u);
    EXPECT_EQ(mem.read_u32(kAu + 20), 6u);
    mem.write_u32(kPicture, kNone);
    EXPECT_EQ(mp4("sceMp4AacDecodeInit", {kOut}), 0u);
    EXPECT_EQ(mp4("sceMp4AacDecode", {kOut, kAu, kPicture, 1, 44100}), 0u);
    EXPECT_EQ(mem.read_u32(kPicture), 0u);
    EXPECT_EQ(mp4("sceMp4AacDecode", {kOut, kAu, kPicture, 1, 12345}), 0x80617141u);
    EXPECT_EQ(mp4("sceMp4TrackSampleBufFlush", {kMovie, kSoundTrack}), 0u);
    EXPECT_EQ(mp4("sceMp4GetAacAu", {kMovie, kSoundTrack, kAu, 0}), 0x8061700Au);

    EXPECT_EQ(mp4("sceMp4UnregistTrack", {kMovie, kTrack}), 0u);
    EXPECT_EQ(mp4("sceMp4TrackSampleBufPut", {kMovie, kTrack, 1}), 0x80617003u);
    EXPECT_EQ(mp4("sceMp4Delete", {kMovie}), 0u);
    EXPECT_EQ(mp4("sceMp4Delete", {kMovie}), 0x80617003u);
    EXPECT_EQ(call("sceMpeg", "sceMpegDelete", {kOut + 0x80u}), 0u);

    // Damaged headers must not do harm.
    const auto header = std::span<const uint8_t>(whole).subspan(whole.size() - 900);
    for (size_t i = 0; i < header.size(); ++i) {
        Bytes damaged(header.begin(), header.end());
        damaged[i] ^= 0xFF;
        (void)anypsp::media::read_mp4_header(damaged);
        (void)anypsp::media::read_mp4_header(header.subspan(i));
    }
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

/// A packet of a private stream whose own header has two bytes only.
std::vector<uint8_t> make_short_packet(uint8_t part, int64_t time, std::vector<uint8_t> data) {
    const std::vector<uint8_t> rest(data.begin() + 2, data.end());
    auto out = make_packet(0xBD, part, time, rest);
    const size_t own = 14u + 9u + (time >= 0 ? 5u : 0u);
    out[own + 2] = data[0], out[own + 3] = data[1];
    return out;
}

/// The index in front of a group of pictures.
std::vector<uint8_t> make_index(std::initializer_list<uint32_t> units) {
    std::vector<uint8_t> out(2048, 0xFF);
    const size_t length = 12 + units.size() * 4;
    const std::array<uint8_t, 14> pack{0, 0, 1, 0xBA, 0x44, 0, 4, 0, 4, 1, 0, 0, 3, 0xF8};
    std::copy(pack.begin(), pack.end(), out.begin());
    const std::array<uint8_t, 8> start{0, 0, 1, 0xBF, 0, static_cast<uint8_t>(length), 1, 0xE0};
    std::copy(start.begin(), start.end(), out.begin() + 14);
    out[14 + 17] = static_cast<uint8_t>(units.size());
    size_t at = 14 + 18;
    for (const uint32_t unit : units) {
        for (int shift = 24; shift >= 0; shift -= 8) out[at++] = static_cast<uint8_t>(unit >> shift);
    }
    const size_t padding = 2048 - at - 6;
    const std::array<uint8_t, 6> end{0, 0, 1, 0xBE, static_cast<uint8_t>(padding >> 8), static_cast<uint8_t>(padding)};
    std::copy(end.begin(), end.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
    return out;
}

/// What programs get from a video's streams through sceMpeg.
void stream_library_tests() {
    using namespace anypsp;
    static GuestMemory mem;
    nid::NidRegistry nids;
    prx::register_all_prx_modules(nids);
    CpuContext ctx{};
    ctx.mem = &mem;
    const auto run = [&](const nid::NidEntry* entry, std::initializer_list<uint32_t> args) {
        std::copy(args.begin(), args.end(), ctx.r.begin() + 4);
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        if (entry && entry->handler) entry->handler(&ctx);
        return ctx.r[2];
    };
    const auto call = [&](const char* name, std::initializer_list<uint32_t> args) {
        return run(nids.lookup("sceMpeg", nid::compute_nid(name)), args);
    };
    const auto number = [&](uint32_t nid, std::initializer_list<uint32_t> args) { return run(nids.lookup("sceMpeg", nid), args); };
    constexpr uint32_t kDistance = 0xC2F02CDDu, kSubtitlePart = 0xC345DED2u, kGetSubtitle = 0xD4DD6E75u;
    constexpr uint32_t kSkip = 0x9DCFB7EAu, kSkipUnmarked = 0x234586AEu;
    constexpr uint32_t kInvalid = 0x806101FEu, kNoData = 0x80618001u, kPackets = 16;
    constexpr uint32_t ring = 0x08911000u, handle = 0x08911100u, au = 0x08911200u, out = 0x08911300u;
    constexpr uint32_t data = 0x08920000u, object = 0x08A00000u, buffer = 0x08A80000u;

    EXPECT_EQ(call("sceMpegRingbufferConstruct", {ring, kPackets, data, kPackets * 2152, 0, 0}), 0u);
    EXPECT_EQ(call("sceMpegCreate", {handle, object, 0x10000, ring, 512, 0, 0}), 0u);
    const auto put = [&](const std::vector<std::vector<uint8_t>>& packets) {
        call("sceMpegFlushAllStream", {handle});
        for (uint32_t i = 0; i < packets.size(); ++i) mem.write_block(data + i * 2048, packets[i].data(), 2048);
        mem.write_u32(ring + 12, static_cast<uint32_t>(packets.size()));
    };
    const auto text = [&](uint32_t address) { return mem.read_u32(address); };

    // User data: a length, four more bytes for the program, and the data, in two packets.
    const uint32_t user = call("sceMpegRegistStream", {handle, 3, 0});
    EXPECT_EQ(call("sceMpegInitAu", {handle, buffer, au}), 0u);
    put({make_short_packet(0x20, 900, {0, 0, 0, 12, 1, 2, 3, 4, 0x11}),
         make_short_packet(0x20, 1800, {0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88})});
    EXPECT_EQ(call("sceMpegGetUserdataAu", {handle, user, au, out}), 0u);
    EXPECT_EQ(text(out), 0x0C000000u);
    EXPECT_EQ(text(out + 4), 0x04030201u);
    EXPECT_EQ(text(buffer), 0x44332211u);
    EXPECT_EQ(text(buffer + 4), 0x88776655u);
    EXPECT_EQ(text(au + 20), 8u);
    EXPECT_EQ(text(au + 4), 900u);
    EXPECT_EQ(call("sceMpegGetUserdataAu", {handle, user, au, out}), kNoData);

    // A subtitle with both of its optional parts.
    const uint32_t subtitle = call("sceMpegRegistStream", {handle, 5, 2});
    std::vector<uint8_t> words(104);
    words[3] = 100, words[13] = 3;
    words[22] = 0, words[23] = 16;
    put({make_short_packet(0x82, -1, {9, 9, 9, 9}), make_short_packet(0x82, 2700, words)});
    EXPECT_EQ(number(kGetSubtitle, {handle, subtitle, au, out}), 0u);
    EXPECT_EQ(text(au + 20), 104u);
    EXPECT_EQ(text(au + 4), 2700u);
    EXPECT_EQ(text(out), buffer + 24 + 64);
    const std::array<std::pair<uint32_t, uint32_t>, 6> parts{
        {{1, buffer + 14}, {2, buffer + 18}, {3, buffer + 24}, {4, buffer + 88}, {5, buffer - 16}, {6, 0}}};
    for (const auto& [part, address] : parts) EXPECT_EQ(number(kSubtitlePart, {buffer, part}), address);
    mem.write_u8(buffer + 13, 0);
    EXPECT_EQ(number(kSubtitlePart, {buffer, 2}), 0u);
    EXPECT_EQ(number(kSubtitlePart, {buffer, 4}), buffer + 20);

    // PCM sound of one channel, whose first unit begins two bytes into the packet.
    const uint32_t pcm = call("sceMpegRegistStream", {handle, 2, 0});
    std::vector<uint8_t> samples(2 + 160, 5);
    samples[0] = samples[1] = 0xEE;
    auto sound = make_packet(0xBD, 0x10, 3600, samples);
    sound[14 + 9 + 5 + 1] = 0x21, sound[14 + 9 + 5 + 3] = 2;
    put({sound});
    EXPECT_EQ(call("sceMpegGetPcmAu", {handle, pcm, au, out}), 0u);
    EXPECT_EQ(text(out), 0x21u);
    EXPECT_EQ(text(au + 20), 160u);
    EXPECT_EQ(text(au + 4), 3600u);
    EXPECT_EQ(text(buffer), 0x05050505u);

    // Two pictures. Only the index marks the second one.
    const uint32_t video = call("sceMpegRegistStream", {handle, 0, 0});
    const auto picture = TinyVideo::picture(50, 90, 200);
    const auto size = static_cast<uint32_t>(picture.size());
    const auto film = [&] {
        put({make_index({2u << 24 | size, 1u << 23 | size}), make_packet(0xE0, -1, 4500, picture), sound,
             make_packet(0xE0, -1, 7500, picture), make_packet(0xE0, -1, 10500, picture)});
    };
    film();
    EXPECT_EQ(call("sceMpegGetAvcAu", {handle, video, au, out}), 0u);
    EXPECT_EQ(text(out), 4u);
    EXPECT_EQ(call("sceMpegGetAvcAu", {handle, video, au, out}), 0u);
    EXPECT_EQ(text(out), 1u);
    EXPECT_EQ(number(kDistance, {handle, video, pcm, out}), 0u);
    EXPECT_EQ(text(out), 2u); // the third picture is two packets behind the sound
    EXPECT_EQ(number(kDistance, {handle, video, user, out}), kNoData);
    EXPECT_EQ(number(kDistance, {handle, video, 12345, out}), kInvalid);

    // Data that is not wanted is used up, but not copied.
    EXPECT_EQ(number(kSkip, {handle, 12345, 1}), kInvalid);
    EXPECT_EQ(number(kSkip, {handle, pcm, 2}), kInvalid);
    EXPECT_EQ(number(kSkipUnmarked, {handle, video, 1}), kInvalid);
    EXPECT_EQ(number(kSkipUnmarked, {handle, video, 2}), 0u);
    EXPECT_EQ(number(kSkip, {handle, pcm, 1}), 0u);
    film();
    mem.write_u32(buffer, 0);
    EXPECT_EQ(call("sceMpegGetPcmAu", {handle, pcm, au, out}), 0u);
    EXPECT_EQ(text(buffer), 0u);
    EXPECT_EQ(text(au + 20), 160u);
    EXPECT_EQ(call("sceMpegGetPcmAu", {handle, pcm, au, out}), kNoData);
    EXPECT_EQ(number(kSkip, {handle, pcm, 0}), 0u);
    film();
    EXPECT_EQ(call("sceMpegGetPcmAu", {handle, pcm, au, out}), 0u);
    EXPECT_EQ(text(buffer), 0x05050505u);
    EXPECT_EQ(call("sceMpegDelete", {handle}), 0u);

    EXPECT_EQ(call("sceMpegAvcResourceInit", {0}), kInvalid);
    EXPECT_EQ(call("sceMpegAvcResourceFinish", {}), 0x80618009u); // nothing was asked for

    // A conversion without a line length takes the one given at the start.
    const media::Picture white{16, 16, 8, 8, false, std::vector<uint8_t>(256, 235), std::vector<uint8_t>(64, 128),
                               std::vector<uint8_t>(64, 128)};
    constexpr uint32_t planes = 0x08940000u, parts_at = 0x08950000u;
    const auto addresses = prx::write_decoder_planes(mem, parts_at, 0x1000, white);
    const std::array<uint32_t, 4> head{1, 1, 0, 0};
    mem.write_block(planes, head.data(), sizeof(head));
    mem.write_block(planes + 16, addresses.data(), sizeof(addresses));
    const auto base = [&](const char* name, std::initializer_list<uint32_t> args) {
        return run(nids.lookup("sceMpegbase", nid::compute_nid(name)), args);
    };
    for (const uint32_t width : {64u, 0u}) {
        const uint32_t target = 0x08960000u + width * 0x400u, second_line = target + (width ? width : 512u) * 4;
        EXPECT_EQ(base("sceMpegBaseCscInit", {width}), 0u);
        EXPECT_EQ(text(second_line), 0u);
        EXPECT_EQ(base("sceMpegBaseCscAvc", {target, 0, 0, planes}), 0u);
        EXPECT_EQ(text(second_line), 0xFFFFFFu);
    }
    // The start with a color table of its own (PPSSPP).
    const auto* with_table = nids.lookup("sceMpegbase", 0xAC9E717Eu);
    EXPECT_TRUE(with_table && with_table->implemented);
    constexpr uint32_t table_target = 0x08980000u;
    EXPECT_EQ(run(with_table, {128, 0}), 0x806101FEu);
    EXPECT_EQ(run(with_table, {128, parts_at}), 0u);
    EXPECT_EQ(base("sceMpegBaseCscAvc", {table_target, 0, 0, planes}), 0u);
    EXPECT_EQ(text(table_target + 128 * 4), 0xFFFFFFu);
}

/// The decoder that programs call for single pictures.
void picture_decoder_tests() {
    using namespace anypsp;
    constexpr uint32_t kContext = 0x08900000, kInfo = 0x08900100, kList = 0x08900200, kDetails = 0x08900300;
    constexpr uint32_t kSei = 0x08900400, kRequest = 0x08900500, kData = 0x08901000, kPlanes = 0x08902000;
    constexpr uint32_t kUnits = 0x08900600, kUnitBytes = 0xA4, kEntryBytes = 0x2C;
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
    EXPECT_EQ(call("sceVideocodecGetEDRAM", {kContext, 0}), kInvalid); // it has some
    const uint32_t edram = mem.read_u32(kContext + 0x14);
    EXPECT_TRUE(edram != 0 && edram % 64 == 0);
    EXPECT_EQ(call("sceVideocodecInit", {kContext, 0}), 0u);
    EXPECT_EQ(mem.read_u32(kContext + 0x0C), edram + 8);

    constexpr uint8_t kHeld = 3; // how many pictures wait inside, as in sceMpeg
    std::array<uint32_t, 3> places{};
    for (uint8_t i = 0; i < kHeld + 3; ++i) {
        const auto data = TinyVideo::picture(static_cast<uint8_t>(40 + i), 90, 200, i == 0);
        mem.write_block(kData, data.data(), data.size());
        mem.write_u32(kContext + 0x24, kData);
        mem.write_u32(kContext + 0x28, static_cast<uint32_t>(data.size()));
        EXPECT_EQ(call("sceVideocodecDecode", {kContext, 0}), 0u);
        EXPECT_EQ(mem.read_u32(kInfo + 32), i >= kHeld ? 1u : 0u);
        EXPECT_EQ(mem.read_u32(kInfo + 36), i >= kHeld ? 0u : 1u);
        if (i < kHeld) continue;
        const uint32_t number = i - 3u;
        EXPECT_EQ(mem.read_u32(kInfo + 8), 16u);
        EXPECT_EQ(mem.read_u32(kInfo + 12), 16u);
        places[number] = mem.read_u32(kList);
        EXPECT_EQ(mem.read_u8(places[number] + 127), 40u + number);
        EXPECT_EQ(mem.read_u8(mem.read_u32(kList + 16)), 90u); // blue and red take turns
        EXPECT_EQ(mem.read_u8(mem.read_u32(kList + 16) + 1), 200u);
        EXPECT_EQ(mem.read_u32(kList + 0x20), 1u); // needs no others
        EXPECT_EQ(mem.read_u32(kList + 0x24), 0u); // the program brought no memory for more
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

    // Stopping gives the pictures that still wait, once.
    EXPECT_EQ(call("sceVideocodecStop", {kContext, 0}), 0u);
    EXPECT_EQ(mem.read_u32(kInfo + 32), uint32_t{kHeld});
    for (uint32_t i = 0; i < kHeld; ++i) EXPECT_EQ(mem.read_u8(mem.read_u32(kList + i * kEntryBytes)), 43u + i);
    EXPECT_EQ(call("sceVideocodecStop", {kContext, 0}), 0u);
    EXPECT_EQ(mem.read_u32(kInfo + 32), 0u);
    mem.write_u32(kContext + 0x28, 0);
    EXPECT_EQ(call("sceVideocodecDecode", {kContext, 0}), 0x80628002u); // no data

    // What the headers say, about the last unit and about the picture that comes out.
    EXPECT_EQ(call("sceVideocodecInit", {kContext, 0}), 0u);
    mem.write_u32(kContext + 0x38, kUnits);
    for (uint32_t i = 0; i < 4; ++i) {
        const auto data = TinyVideo::picture(50, 90, 200, i == 0, 1, TinyVideo::Delays{i * 2, 2, i == 0});
        mem.write_block(kData, data.data(), data.size());
        mem.write_u32(kContext + 0x28, static_cast<uint32_t>(data.size()));
        EXPECT_EQ(call("sceVideocodecDecode", {kContext, 0}), 0u);
        EXPECT_EQ(call("sceVideocodecGetSEI", {kContext, 0}), 0u);
        EXPECT_EQ(mem.read_u32(kSei), 7u);
        EXPECT_EQ(mem.read_u32(kSei + 0x08), i % 2 == 0 ? 90000u : 0u);
        EXPECT_EQ(mem.read_u32(kSei + 0x0C), i % 2 == 0 ? 5u : 0u);
        EXPECT_EQ(mem.read_u32(kSei + 0x18), i * 2);
        EXPECT_EQ(mem.read_u32(kSei + 0x1C), 2u);
        EXPECT_EQ(mem.read_u32(kSei + 0x64), i % 2 == 0 ? 1u : 0u);
        if (mem.read_u32(kInfo + 32) == 0u) continue;
        EXPECT_EQ(mem.read_u32(kList + 0x24), kUnits);
        EXPECT_EQ(mem.read_u32(kList + 0x28), kUnits + kUnitBytes);
        EXPECT_EQ(mem.read_u32(kUnits + 0x18), (i - 1) * 2); // it waited for one more unit
    }
    EXPECT_EQ(mem.read_u32(kInfo + 32), 1u);
    EXPECT_EQ(mem.read_u8(kDetails + 0x29), 1u); // has the parameters of a buffer
    EXPECT_EQ(mem.read_u8(kDetails + 0x16), 0u); // but no clock
    EXPECT_EQ(call("sceVideocodecDelete", {kContext, 0}), 0u);
    EXPECT_EQ(call("sceVideocodecReleaseEDRAM", {kContext}), 0u);
    EXPECT_EQ(mem.read_u32(kContext + 0x14), 0u);
    EXPECT_EQ(call("sceVideocodecReleaseEDRAM", {kContext}), kInvalid);
}

} // namespace

void run_media_tests() {
    video_tests();
    picture_timing_tests();
    mp4_tests();
    jpeg_tests();
    aac_tests();
    packet_tests();
    library_tests();
    stream_library_tests();
    picture_decoder_tests();
}
