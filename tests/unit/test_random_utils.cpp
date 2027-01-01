#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <array>
#include <random>

void run_random_utility_tests() {
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    ctx.mem = &mem;
    auto handler = [&](const char* lib, const char* name) {
        const auto* entry = nids.lookup(lib, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        return entry ? entry->handler : nullptr;
    };
    const auto init = handler("UtilsForUser", "sceKernelUtilsMt19937Init");
    const auto draw = handler("UtilsForKernel", "sceKernelUtilsMt19937UInt");
    const auto direct_init = handler("sceMt19937", "sceMt19937Init");
    const auto direct_draw = handler("sceMt19937", "sceMt19937UInt");
    if (!init || !draw || !direct_init || !direct_draw) return;
    auto call = [&](auto fn, uint32_t addr, uint32_t seed = 0) {
        ctx.r[4] = addr;
        ctx.r[5] = seed;
        fn(&ctx);
        return ctx.r[2];
    };
    constexpr uint32_t a = 0x08900000, b = a + 0x1000, copy = b + 0x1000;
    EXPECT_EQ(call(init, a, 5489), 0u);
    EXPECT_EQ(mem.read_u32(a), 0u); // the words behind it are ready to be drawn
    EXPECT_EQ(call(direct_init, b, 123), 0u);
    std::mt19937 reference_a(5489), reference_b(123);
    bool matches = true;
    for (unsigned i = 0; i < 700; ++i) {
        matches &= call(draw, a) == reference_a();
        matches &= call(direct_draw, b) == reference_b();
    }
    EXPECT_TRUE(matches);
    std::array<uint8_t, 2500> snapshot{};
    mem.read_block(a, snapshot.data(), snapshot.size());
    mem.write_block(copy, snapshot.data(), snapshot.size());
    matches = true;
    for (unsigned i = 0; i < 1300; ++i) {
        const uint32_t expected = reference_a();
        matches &= call(direct_draw, a) == expected;
        matches &= call(draw, copy) == expected;
    }
    EXPECT_TRUE(matches);
    EXPECT_EQ(call(init, 0, 1), 0x8001000eu);
    EXPECT_EQ(call(draw, 0), 0x8001000eu);
    mem.write_u32(copy, 625);
    EXPECT_EQ(call(draw, copy), 0x80010016u);

    const auto sf_init = handler("sceSfmt19937", "sceSfmt19937InitGenRand");
    const auto sf_array = handler("sceSfmt19937", "sceSfmt19937InitByArray");
    const auto sf_32 = handler("sceSfmt19937", "sceSfmt19937GenRand32");
    const auto sf_64 = handler("sceSfmt19937", "sceSfmt19937GenRand64");
    const auto fill32 = handler("sceSfmt19937", "sceSfmt19937FillArray32");
    const auto fill64 = handler("sceSfmt19937", "sceSfmt19937FillArray64");
    if (!sf_init || !sf_array || !sf_32 || !sf_64 || !fill32 || !fill64) return;
    auto call3 = [&](auto fn, uint32_t x, uint32_t y, uint32_t z) {
        ctx.r[6] = z;
        return call(fn, x, y);
    };
    // Published SFMT.19937.out.txt vectors from the upstream reference.
    constexpr std::array<uint32_t, 10> seed_vector = {
        3440181298u, 1564997079u, 1510669302u, 2930277156u, 1452439940u,
        3796268453u, 423124208u, 2143818589u, 3827219408u, 2987036003u
    };
    constexpr std::array<uint32_t, 5> array_vector = {
        2920711183u, 3885745737u, 3501893680u, 856470934u, 1421864068u
    };
    EXPECT_EQ(call(sf_init, a, 1234), 0u);
    for (uint32_t expected : seed_vector) EXPECT_EQ(call(sf_32, a), expected);
    constexpr uint32_t keys = 0x08a00000, output = 0x08b00000;
    for (uint32_t i = 0; i < 4; ++i) mem.write_u32(keys + 4 * i, 0x1234u + 0x4444u * i);
    mem.write_u32(keys + 12, 0xdef0);
    EXPECT_EQ(call3(sf_array, b, keys, 4), 0u);
    for (uint32_t expected : array_vector) EXPECT_EQ(call(sf_32, b), expected);
    EXPECT_EQ(call(sf_init, a, 1234), 0u);
    EXPECT_EQ(call(sf_init, b, 1234), 0u);
    EXPECT_EQ(call3(fill32, a, output, 628), 0u);
    matches = true;
    for (uint32_t i = 0; i < 628; ++i) matches &= mem.read_u32(output + 4 * i) == call(sf_32, b);
    EXPECT_TRUE(matches);
    EXPECT_EQ(call(sf_32, a), call(sf_32, b));
    EXPECT_EQ(call(sf_init, a, 1234), 0u);
    EXPECT_EQ(call(sf_init, b, 1234), 0u);
    EXPECT_EQ(call3(fill64, a, output, 314), 0u);
    matches = true;
    for (uint32_t i = 0; i < 314; ++i) {
        matches &= mem.read_u32(output + i * 8) == call(sf_64, b);
        matches &= mem.read_u32(output + i * 8 + 4) == ctx.r[3];
    }
    EXPECT_TRUE(matches);
    EXPECT_EQ(call(sf_32, a), call(sf_32, b));
    EXPECT_TRUE(call3(fill32, a, output, 623) >= 0x80000000u);
    EXPECT_EQ(call(sf_init, 0, 1234), 0x8001000eu);
    EXPECT_TRUE(call3(sf_array, a, 0, 1) >= 0x80000000u);
}
