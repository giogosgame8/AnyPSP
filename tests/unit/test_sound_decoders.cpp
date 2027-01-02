// sceAtrac3plus, sceAudiocodec and the reverb of sceSasCore, with sound data made up here.
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAudio/sce_audio.hpp"
#include "libs/prx/sceMedia/media_engine.hpp"
#include "libs/prx/sceAtrac/atrac_context.hpp"
#include "libs/prx/sceSasCore/sas_reverb.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using namespace anypsp;

constexpr uint32_t kFrameBytes = 0x180, kFrameSamples = 1024;

void append(std::vector<uint8_t>& out, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void append(std::vector<uint8_t>& out, const char* id) { out.insert(out.end(), id, id + 4); }

/// A stereo ATRAC3 frame without any sound: both channels have only the mark at their start.
std::vector<uint8_t> silent_frame() {
    std::vector<uint8_t> frame(kFrameBytes);
    frame[0] = frame[kFrameBytes / 2u] = 0xA0;
    return frame;
}

std::vector<uint8_t> atrac3_file(uint32_t frames, uint32_t samples) {
    std::vector<uint8_t> format;
    append(format, 0x270, 2);
    append(format, 2, 2);
    append(format, 44100, 4);
    append(format, 44100 * kFrameBytes / kFrameSamples, 4);
    append(format, kFrameBytes, 2);
    append(format, 0, 2);
    append(format, 14, 2);
    for (const uint32_t value : {1u, 0x1000u, 0u, 0u, 0u, 1u, 0u}) append(format, value, 2);

    std::vector<uint8_t> file;
    append(file, "RIFF");
    append(file, static_cast<uint32_t>(4 + 8 + format.size() + 16 + 8 + frames * kFrameBytes), 4);
    append(file, "WAVE");
    append(file, "fmt ");
    append(file, static_cast<uint32_t>(format.size()), 4);
    file.insert(file.end(), format.begin(), format.end());
    append(file, "fact");
    append(file, 8, 4);
    append(file, samples, 4);
    append(file, kFrameSamples, 4);
    append(file, "data");
    append(file, frames * kFrameBytes, 4);
    for (uint32_t i = 0; i < frames; ++i) {
        const auto frame = silent_frame();
        file.insert(file.end(), frame.begin(), frame.end());
    }
    return file;
}

struct Caller {
    nid::NidRegistry nids;
    GuestMemory mem;
    CpuContext ctx;
    std::string library;

    explicit Caller(std::string name) : library(std::move(name)) {
        prx::register_all_prx_modules(nids);
        prx::reset_atrac();
        prx::reset_audiocodec();
        ctx.mem = &mem;
    }
    uint32_t operator()(const char* name, std::array<uint32_t, 4> arguments) {
        const auto* entry = nids.lookup(library, nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented);
        if (!entry) return UINT32_MAX;
        std::copy(arguments.begin(), arguments.end(), &ctx.r[4]);
        entry->handler(&ctx);
        return ctx.r[2];
    }
};

void test_atrac() {
    Caller call("sceAtrac3plus");
    auto& mem = call.mem;
    constexpr uint32_t file = 0x08900000, pcm = 0x08980000, out = 0x08990000;
    constexpr uint32_t frames = 12, samples = 9000;
    const auto data = atrac3_file(frames, samples);
    mem.write_block(file, data.data(), data.size());

    const uint32_t id = call("sceAtracSetDataAndGetID", {file, static_cast<uint32_t>(data.size())});
    EXPECT_TRUE(id < 6u);
    EXPECT_EQ(call("sceAtracGetRemainFrame", {id, out}), 0u);
    EXPECT_EQ(mem.read_u32(out), 0xFFFFFFFFu); // all of the file is there
    EXPECT_EQ(call("sceAtracGetSoundSample", {id, out, out + 4, out + 8}), 0u);
    EXPECT_EQ(mem.read_u32(out), samples - 1u);
    EXPECT_EQ(mem.read_u32(out + 4), 0xFFFFFFFFu); // the file has no loop

    const auto play = [&] {
        uint32_t total = 0;
        for (uint32_t i = 0; i < 2u * frames; ++i) {
            mem.write_u32(pcm, 0x12345678u);
            EXPECT_EQ(call("sceAtracDecodeData", {id, pcm, out, out + 4}), 0u);
            EXPECT_EQ(mem.read_u32(pcm), 0u);
            total += mem.read_u32(out);
            if (mem.read_u32(out + 4) != 0u) break;
        }
        return total;
    };
    EXPECT_EQ(play(), samples);
    EXPECT_EQ(call("sceAtracDecodeData", {id, pcm, out, out + 4}), 0x80630024u);
    EXPECT_EQ(call("sceAtracResetPlayPosition", {id, 0u, 0u, 0u}), 0u);
    EXPECT_EQ(play(), samples);

    EXPECT_EQ(call("sceAtracReleaseAtracID", {id}), 0u);
    EXPECT_EQ(call("sceAtracReleaseAtracID", {id}), 0x80630005u);
    mem.write_u32(file, 0u);
    EXPECT_EQ(call("sceAtracSetDataAndGetID", {file, static_cast<uint32_t>(data.size())}), 0x80630006u);
}

void test_audiocodec() {
    Caller call("sceAudiocodec");
    auto& mem = call.mem;
    constexpr uint32_t context = 0x08900000, input = 0x08901000, pcm = 0x08902000;
    constexpr uint32_t kAtrac3 = 0x1001;
    mem.write_u32(context + 0x28, 4u); // stereo frames of 0x180 bytes
    EXPECT_EQ(call("sceAudiocodecCheckNeedMem", {context, kAtrac3}), 0u);
    EXPECT_EQ(mem.read_u32(context + 0x10), 0x3DE0u);
    EXPECT_EQ(call("sceAudiocodecGetEDRAM", {context, kAtrac3}), 0u);
    EXPECT_TRUE(mem.read_u32(context + 0x0C) != 0u);
    EXPECT_EQ(call("sceAudiocodecInit", {context, kAtrac3}), 0u);
    EXPECT_EQ(mem.read_u32(context + 0x30), kFrameBytes / 2u);

    auto frame = silent_frame();
    mem.write_block(input, frame.data(), frame.size());
    mem.write_u32(context + 0x18, input);
    mem.write_u32(context + 0x20, pcm);
    mem.write_u32(pcm + 4092, 0x12345678u);
    EXPECT_EQ(call("sceAudiocodecDecode", {context, kAtrac3}), 0u);
    EXPECT_EQ(mem.read_u32(context + 0x1C), kFrameBytes);
    EXPECT_EQ(mem.read_u32(context + 0x24), 4096u);
    EXPECT_EQ(mem.read_u32(pcm + 4092), 0u);

    mem.write_u8(input, 0u);
    EXPECT_EQ(call("sceAudiocodecDecode", {context, kAtrac3}), 0x807F00FDu);
    EXPECT_EQ(mem.read_u32(context + 0x08), 0x182u);
    EXPECT_EQ(mem.read_u32(context + 0x24), 0u);
    EXPECT_EQ(call("sceAudiocodecReleaseEDRAM", {context}), 0u);
    EXPECT_EQ(mem.read_u32(context + 0x0C), 0u);
    EXPECT_EQ(call("sceAudiocodecInit", {context, 0x0FFFu}), 0x80000004u);
}

/// The menu's video player asks for more room in the AAC decoder, which the Media Engine only gives the menu.
void test_sound_of_menu_videos() {
    constexpr uint32_t context = 0x08900000, kAac = 0x1003;
    {
        Caller call("sceAudiocodec");
        call.mem.write_u32(context + 0x28, 48000u);
        for (const uint32_t flag : {0x2Cu, 0x2Du}) {
            call.mem.write_u8(context + flag, 1u);
            prx::set_media_engine_mode(prx::kMediaEngineOfGames);
            EXPECT_EQ(call("sceAudiocodecInit", {context, kAac}), 0x807F00FFu);
            prx::set_media_engine_mode(prx::kMediaEngineOfMenu);
            EXPECT_EQ(call("sceAudiocodecInit", {context, kAac}), 0u);
            call.mem.write_u8(context + flag, 0u);
        }
        EXPECT_EQ(call("sceAudiocodecReleaseEDRAM", {context}), 0u);
        prx::set_media_engine_mode(prx::kMediaEngineOfGames);
    }
    prx::reset_audio_output();
    Caller call("sceVaudio");
    const auto number_only = [&](uint32_t nid, uint32_t a, uint32_t b, uint32_t c) {
        const auto* entry = call.nids.lookup("sceVaudio", nid);
        EXPECT_TRUE(entry && entry->implemented);
        call.ctx.r[4] = a, call.ctx.r[5] = b, call.ctx.r[6] = c;
        entry->handler(&call.ctx);
        return call.ctx.r[2];
    };
    constexpr uint32_t kReserve = 0xE8E78DC8u, kStrength = 0x504E4745u;
    EXPECT_EQ(number_only(kStrength, 0x800, 0, 0), 0x80000001u); // nothing reserved
    EXPECT_EQ(number_only(kReserve, 1024, 48000, 2), 0u);
    EXPECT_EQ(number_only(kStrength, 0x800, 0, 0), 0u);
    EXPECT_EQ(number_only(kStrength, 0x3FF, 0, 0), 0x800001FEu);
    EXPECT_EQ(number_only(kStrength, 0x1001, 0, 0), 0x800001FEu);
    constexpr uint32_t kEffect = 0x346FBE94u, kLevel = 0xCBD4AC51u;
    for (uint32_t i = 0; i < 6; ++i) EXPECT_EQ(number_only(kEffect, i, 0, 0), i < 5 ? 0u : 0x80000107u);
    for (uint32_t i = 0; i < 3; ++i) EXPECT_EQ(number_only(kLevel, i, 0, 0), i < 2 ? 0u : 0x80000107u);
    prx::reset_audio_output();
}

void test_reverb() {
    prx::SasReverb reverb;
    EXPECT_EQ(reverb.process(10000, 10000)[0], 0); // no effect chosen
    for (int type = 0; type < prx::SasReverb::kTypes; ++type) {
        reverb.set_type(type);
        reverb.set_parameters(16, 64);
        int64_t early = 0, late = 0;
        for (int i = 0; i < 60000; ++i) {
            const int32_t input = i < 100 ? 10000 : 0;
            const auto output = reverb.process(input, input);
            EXPECT_TRUE(std::abs(output[0]) <= 0x8000 && std::abs(output[1]) <= 0x8000);
            (i < 20000 ? early : late) += std::abs(output[0]);
        }
        // The sound comes back, and gets quieter.
        EXPECT_TRUE(early > 0);
        EXPECT_TRUE(late < early);
        for (int i = 0; i < 400000; ++i) reverb.process(0, 0);
    }
}

} // namespace

void run_sound_decoder_tests() {
    test_atrac();
    test_audiocodec();
    test_sound_of_menu_videos();
    test_reverb();
}
