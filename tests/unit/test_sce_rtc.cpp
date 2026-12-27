#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <string>

void run_rtc_format_tests() {
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    ctx.mem = &mem;
    constexpr uint32_t date = 0x08900000, tick = date + 32, parsed = tick + 16, text = parsed + 16;
    auto call = [&](const char* name, uint32_t a, uint32_t b = 0, uint32_t c = 0) {
        const auto* entry = nids.lookup("sceRtc", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        if (!entry || !entry->handler) return 0xffffffffu;
        ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = c;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    auto put = [&](const std::string& s) { mem.write_block(text, s.c_str(), s.size() + 1); };
    mem.write_u16(date, 2000); mem.write_u16(date + 2, 1); mem.write_u16(date + 4, 1);
    mem.write_u16(date + 6, 0); mem.write_u16(date + 8, 30); mem.write_u16(date + 10, 45);
    mem.write_u32(date + 12, 123456);
    EXPECT_EQ(call("sceRtcGetTick", date, tick), 0u);
    EXPECT_EQ(call("sceRtcFormatRFC3339", text, tick, static_cast<uint32_t>(-60)), 0u);
    EXPECT_EQ(mem.read_cstr(text), std::string("1999-12-31T23:30:45.12-01:00"));
    EXPECT_EQ(call("sceRtcFormatRFC2822", text, tick, static_cast<uint32_t>(-60)), 0u);
    EXPECT_EQ(mem.read_cstr(text), std::string("Fri, 31 Dec 1999 23:30:45 -0100"));
    EXPECT_EQ(call("sceRtcFormatRFC3339", text, tick, 0), 0u);
    EXPECT_EQ(mem.read_cstr(text), std::string("2000-01-01T00:30:45.12Z"));
    put("2000-01-01T06:00:45.123456+05:30");
    EXPECT_EQ(call("sceRtcParseRFC3339", parsed, text), 0u);
    EXPECT_EQ(call("sceRtcCompareTick", tick, parsed), 0u);
    auto add_wide = [&](const char* name, uint32_t lo, uint32_t hi) {
        const auto* entry = nids.lookup("sceRtc", anypsp::nid::compute_nid(name));
        if (!entry || !entry->handler) return 0xffffffffu;
        ctx.r[4] = parsed; ctx.r[5] = tick; ctx.r[6] = lo; ctx.r[7] = hi;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    const uint64_t original = uint64_t{mem.read_u32(tick)} | (uint64_t{mem.read_u32(tick + 4)} << 32);
    EXPECT_EQ(add_wide("sceRtcTickAddSeconds", 0, 1), 0u);
    const uint64_t added = uint64_t{mem.read_u32(parsed)} | (uint64_t{mem.read_u32(parsed + 4)} << 32);
    EXPECT_EQ(added, original + (uint64_t{1} << 32) * 1000000);
    EXPECT_EQ(add_wide("sceRtcTickAddMicroseconds", 17, 0), 0u);
    EXPECT_EQ(mem.read_u32(parsed), static_cast<uint32_t>(original + 17));
    EXPECT_EQ(call("sceRtcTickAddDays", parsed, tick, static_cast<uint32_t>(-1)), 0u);
    EXPECT_EQ(call("sceRtcCompareTick", parsed, tick), 0xffffffffu);
    put("Sat, 01 Jan 2000 06:00:45 +0530");
    EXPECT_EQ(call("sceRtcParseDateTime", parsed, text), 0u);
    EXPECT_EQ(call("sceRtcFormatRFC2822", text, parsed, 0), 0u);
    EXPECT_EQ(mem.read_cstr(text), std::string("Sat, 01 Jan 2000 00:30:45 +0000"));
    put("2000-01-01T06:00:45.123456+05:30");
    EXPECT_EQ(call("sceRtcParseDateTime", parsed, text), 0u);
    EXPECT_EQ(call("sceRtcCompareTick", tick, parsed), 0u);
    put("not a date");
    EXPECT_TRUE(call("sceRtcParseDateTime", parsed, text) >= 0x80000000u);
    put("1999-12-31T23:30:45.123456-01:00");
    EXPECT_EQ(call("sceRtcParseRFC3339", parsed, text), 0u);
    EXPECT_EQ(call("sceRtcCompareTick", tick, parsed), 0u);
    put("2001-02-29T00:00:00Z");
    EXPECT_TRUE(call("sceRtcParseRFC3339", parsed, text) >= 0x80000000u);
    put("2000-01-01T00:00:00+24:00");
    EXPECT_TRUE(call("sceRtcParseRFC3339", parsed, text) >= 0x80000000u);
    EXPECT_TRUE(call("sceRtcFormatRFC3339", text, 0, 0) >= 0x80000000u);
    EXPECT_EQ(call("sceRtcGetCurrentClock", date, 60), 0u);
    EXPECT_TRUE(mem.read_u32(date + 12) < 1000000);
    const uint32_t first = call("sceRtcGetAccumulativeTime", 0);
    const uint64_t first_tick = uint64_t{first} | (uint64_t{ctx.r[3]} << 32);
    const uint32_t second = call("sceRtcGetAccumlativeTime", 0);
    const uint64_t second_tick = uint64_t{second} | (uint64_t{ctx.r[3]} << 32);
    EXPECT_TRUE(second_tick >= first_tick);
}
