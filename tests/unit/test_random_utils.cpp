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
    EXPECT_EQ(mem.read_u32(a), 624u);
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
}
