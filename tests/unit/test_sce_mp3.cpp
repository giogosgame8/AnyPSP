#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

void run_sce_mp3_tests() {
    using namespace anypsp;
    const auto path = std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures" / "mp3_sine_997hz.mp3";
    std::ifstream file(path, std::ios::binary);
    std::vector<uint8_t> tone((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    EXPECT_TRUE(tone.size() > 2048);
    if (tone.size() <= 2048) return;
    // Repeated synthetic test frames exercise input-buffer wraparound.
    std::vector<uint8_t> stream = tone;
    stream.insert(stream.end(), tone.begin(), tone.end());
    stream.insert(stream.end(), tone.begin(), tone.end());
    stream.insert(stream.end(), tone.begin(), tone.end());
    stream.insert(stream.end(), tone.begin(), tone.end());
    stream.insert(stream.end(), tone.begin(), tone.end());

    nid::NidRegistry nids;
    prx::register_all_prx_modules(nids);
    auto call = [&](const char* name, CpuContext& ctx) {
        const auto* entry = nids.lookup("sceMp3", nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented);
        if (entry) entry->handler(&ctx);
    };
    GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    constexpr uint32_t args = 0x08900000, out = 0x08900100, input = 0x08910000, pcm = 0x08913000;
    call("sceMp3InitResource", ctx);
    mem.write_u32(args, 1234);
    mem.write_u32(args + 4, 0);
    mem.write_u32(args + 8, 1234 + static_cast<uint32_t>(stream.size()));
    mem.write_u32(args + 12, 0);
    mem.write_u32(args + 16, input);
    mem.write_u32(args + 20, 8192);
    mem.write_u32(args + 24, pcm);
    mem.write_u32(args + 28, 9216);
    ctx.r[4] = args;
    call("sceMp3ReserveMp3Handle", ctx);
    const uint32_t handle = ctx.r[2];
    EXPECT_TRUE(handle < 0x80000000u);
    ctx.r[4] = handle;
    call("sceMp3Init", ctx);
    EXPECT_TRUE(ctx.r[2] != 0); // No compressed data yet.

    size_t fed = 0;
    auto feed = [&](size_t max_bytes) {
        ctx.r[4] = handle; ctx.r[5] = out; ctx.r[6] = out + 4; ctx.r[7] = out + 8;
        call("sceMp3GetInfoToAddStreamData", ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        const uint32_t dest = mem.read_u32(out), room = mem.read_u32(out + 4);
        EXPECT_EQ(mem.read_u32(out + 8), 1234u + static_cast<uint32_t>(fed));
        const size_t n = std::min({size_t(room), max_bytes, stream.size() - fed});
        if (n) mem.write_block(dest, stream.data() + fed, n);
        ctx.r[4] = handle; ctx.r[5] = static_cast<uint32_t>(n);
        call("sceMp3NotifyAddStreamData", ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        fed += n;
    };
    feed(2048);
    ctx.r[4] = handle;
    call("sceMp3Init", ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    ctx.r[4] = handle;
    call("sceMp3GetSamplingRate", ctx);
    EXPECT_EQ(ctx.r[2], 44100u);
    ctx.r[4] = handle;
    call("sceMp3GetBitRate", ctx);
    EXPECT_EQ(ctx.r[2], 128u);
    bool nonzero = false;
    unsigned frames = 0;
    std::vector<std::vector<uint8_t>> reference_pcm;
    for (unsigned i = 0; i < 100; ++i) {
        if (fed < stream.size()) feed(1536);
        ctx.r[4] = handle; ctx.r[5] = out + 12;
        call("sceMp3Decode", ctx);
        if (ctx.r[2] == 0) {
            if (fed == stream.size()) break;
            continue;
        }
        EXPECT_EQ(ctx.r[2], 4608u);
        EXPECT_EQ(mem.read_u32(out + 12), pcm);
        for (unsigned j = 0; j < 4608; ++j) nonzero |= mem.read_u8(pcm + j) != 0;
        reference_pcm.emplace_back(4608);
        mem.read_block(pcm, reference_pcm.back().data(), 4608);
        ++frames;
    }
    EXPECT_TRUE(frames > 20);
    EXPECT_TRUE(nonzero);
    ctx.r[4] = handle;
    call("sceMp3GetSumDecodedSample", ctx);
    EXPECT_EQ(ctx.r[2], frames * 1152u);
    // Seek between checkpoints and compare decoded PCM with uninterrupted playback.
    EXPECT_TRUE(reference_pcm.size() > 35);
    for (const unsigned target : {1u, 31u, 32u, 35u}) {
        if (reference_pcm.size() <= target) continue;
        ctx.r[4] = handle; ctx.r[5] = target;
        call("sceMp3ResetPlayPositionByFrame", ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = handle; ctx.r[5] = out; ctx.r[6] = out + 4; ctx.r[7] = out + 8;
        call("sceMp3GetInfoToAddStreamData", ctx);
        fed = mem.read_u32(out + 8) - 1234u;
        bool decoded = false;
        for (unsigned i = 0; i < 100 && !decoded; ++i) {
            if (fed < stream.size()) feed(1536);
            ctx.r[4] = handle; ctx.r[5] = out + 12;
            call("sceMp3Decode", ctx);
            if (ctx.r[2] == 4608u) {
                std::vector<uint8_t> actual(4608);
                mem.read_block(pcm, actual.data(), actual.size());
                EXPECT_TRUE(actual == reference_pcm[target]);
                decoded = true;
            } else {
                EXPECT_EQ(ctx.r[2], 0u);
            }
        }
        EXPECT_TRUE(decoded);
    }
    ctx.r[4] = handle; ctx.r[5] = 1;
    call("sceMp3ResetPlayPositionByFrame", ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    ctx.r[4] = handle; ctx.r[5] = out; ctx.r[6] = out + 4; ctx.r[7] = out + 8;
    call("sceMp3GetInfoToAddStreamData", ctx);
    EXPECT_TRUE(mem.read_u32(out + 8) > 1234u);
    ctx.r[4] = handle;
    call("sceMp3ResetPlayPosition", ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    ctx.r[4] = handle; ctx.r[5] = 0xFFFFFFFFu;
    call("sceMp3NotifyAddStreamData", ctx);
    EXPECT_EQ(ctx.r[2], 0x80671003u);
    ctx.r[4] = handle;
    call("sceMp3ReleaseMp3Handle", ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    ctx.r[4] = handle;
    call("sceMp3GetSumDecodedSample", ctx);
    EXPECT_EQ(ctx.r[2], 0x80671001u);

    // Low-level decode uses its fifth argument from the guest stack.
    constexpr uint32_t stack = 0x08901000, source = 0x08920000;
    mem.write_block(source, tone.data(), tone.size());
    ctx.r[4] = 100000; ctx.r[5] = source;
    call("sceMp3LowLevelInit", ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    mem.write_u32(stack + 16, out + 20);
    ctx.r[4] = 100000; ctx.r[5] = source; ctx.r[6] = out + 16; ctx.r[7] = pcm; ctx.r[29] = stack;
    call("sceMp3LowLevelDecode", ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    EXPECT_TRUE(mem.read_u32(out + 16) > 0);
    EXPECT_EQ(mem.read_u32(out + 20), 4608u);
    call("sceMp3TermResource", ctx);
}
