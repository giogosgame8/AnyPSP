#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

void run_music_common_tests() {
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    auto* set_time = nids.lookup("music_common", 0xC98344EEu);
    auto* get_time = nids.lookup("music_common", 0x61BDC636u);
    auto* set_enabled = nids.lookup("music_common", 0x3C362698u);
    auto* get_enabled = nids.lookup("music_common", 0x923A75FFu);
    EXPECT_TRUE(set_time && set_time->implemented && get_time && get_time->implemented);
    EXPECT_TRUE(set_enabled && set_enabled->implemented && get_enabled && get_enabled->implemented);
    if (!set_time || !get_time || !set_enabled || !get_enabled) return;
    EXPECT_EQ(anypsp::nid::compute_nid(set_time->name), 0xC98344EEu);
    EXPECT_EQ(anypsp::nid::compute_nid(get_time->name), 0x61BDC636u);
    EXPECT_EQ(anypsp::nid::compute_nid(set_enabled->name), 0x3C362698u);
    EXPECT_EQ(anypsp::nid::compute_nid(get_enabled->name), 0x923A75FFu);

    anypsp::GuestMemory memory;
    anypsp::CpuContext ctx;
    ctx.mem = &memory;
    ctx.r[4] = 0x08900000u;
    ctx.r[5] = 7;
    ctx.r[6] = 35;
    set_time->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    ctx.r[5] = 1;
    set_enabled->handler(&ctx);
    // The uncached alias refers to the same guest object.
    ctx.r[4] = 0x48900000u;
    ctx.r[5] = 0x08900100u;
    ctx.r[6] = 0x08900102u;
    get_time->handler(&ctx);
    EXPECT_EQ(memory.read_u16(0x08900100u), 7u);
    EXPECT_EQ(memory.read_u16(0x08900102u), 35u);
    ctx.r[5] = 0x08900104u;
    get_enabled->handler(&ctx);
    EXPECT_EQ(memory.read_u8(0x08900104u), 1u);

    memory.write_u16(0x08900100u, 0xAAAAu);
    ctx.r[5] = 0x08900100u;
    ctx.r[6] = 0x12345678u;
    get_time->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x800200D3u);
    EXPECT_EQ(memory.read_u16(0x08900100u), 0xAAAAu);
    ctx.r[4] = 0;
    set_time->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x800200D3u);

    anypsp::GuestMemory other_memory;
    ctx.mem = &other_memory;
    ctx.r[4] = 0x08900000u;
    ctx.r[5] = 0x08900104u;
    get_enabled->handler(&ctx);
    EXPECT_EQ(other_memory.read_u8(0x08900104u), 0u);
}
