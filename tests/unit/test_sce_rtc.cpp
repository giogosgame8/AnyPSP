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

    // Check each raw import after all catalogs have registered their handlers.
    constexpr struct {
        uint32_t nid;
        const char* name;
    } exports[] = {
        {0x9012B140u, "sceRtcGetCurrentClockLocalTime"},
        {0x4E267E02u, "sceRtcConvertUtcToLocalTime"},
        {0x3E66CB7Eu, "sceRtcConvertLocalTimeToUTC"},
        {0x00F66D06u, "sceRtcIsLeapYear"},
        {0x1DAB3CF3u, "sceRtcGetDaysInMonth"},
        {0x321A839Au, "sceRtcGetDayOfWeek"},
        {0x40B07E72u, "sceRtcSetTime_t"},
        {0xE86D8FC0u, "sceRtcGetTime_t"},
        {0x74772CCCu, "sceRtcSetDosTime"},
        {0xA4A5BF1Bu, "sceRtcGetDosTime"},
        {0xCEF8FE8Eu, "sceRtcSetWin32FileTime"},
        {0xB2B6578Cu, "sceRtcGetWin32FileTime"},
        {0x281144FEu, "sceRtcCompareTick"},
        {0xB84AC7D7u, "sceRtcTickAddMicroseconds"},
        {0x77138347u, "sceRtcTickAddMinutes"},
        {0x8413CADCu, "sceRtcTickAddHours"},
        {0xCB0538FDu, "sceRtcTickAddDays"},
        {0x80F21937u, "sceRtcTickAddWeeks"},
        {0xE45726F6u, "sceRtcTickAddMonths"},
        {0xAAAE90FFu, "sceRtcTickAddYears"},
        {0x1A86F5FDu, "sceRtcFormatRFC2822"},
        {0x27FAEC90u, "sceRtcFormatRFC2822LocalTime"},
        {0x1FCE9E23u, "sceRtcFormatRFC3339"},
        {0x8DED141Au, "sceRtcFormatRFC3339LocalTime"},
        {0xC3A806EEu, "sceRtcParseDateTime"},
        {0xBDA60897u, "sceRtcParseRFC3339"},
        {0xCF4E0EE0u, "sceRtcSetTime64_t"},
        {0xE09880CFu, "sceRtcSetAlarmTick"},
        {0x366669D6u, "sceRtcGetAlarmTick"},
        {0x94225550u, "sceRtcGetTime64_t"},
    };
    for (const auto& [nid, name] : exports) {
        const auto* driver = nids.lookup("sceRtc_driver", nid);
        const auto* user = nids.lookup("sceRtc", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(driver && driver->implemented && driver->handler && driver->name == name);
        EXPECT_TRUE(driver && user && driver->handler == user->handler);
    }

    auto driver_call = [&](uint32_t nid, uint32_t a, uint32_t b = 0, uint32_t c = 0) {
        const auto* entry = nids.lookup("sceRtc_driver", nid);
        if (!entry || !entry->handler)
            return 0xffffffffu;
        ctx.r[4] = a;
        ctx.r[5] = b;
        ctx.r[6] = c;
        ctx.r[7] = 0;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    EXPECT_EQ(driver_call(0x00F66D06u, 1900), 0u);
    EXPECT_EQ(driver_call(0x1DAB3CF3u, 2000, 2), 29u);
    EXPECT_EQ(driver_call(0x321A839Au, 2000, 1, 1), 6u);
    // Days and months that do not exist, as recorded on a PSP.
    EXPECT_EQ(driver_call(0x321A839Au, 166970016, 1024, 0), 3u);
    EXPECT_EQ(driver_call(0x321A839Au, 2000, 0, 0), 1u);
    EXPECT_EQ(driver_call(0x321A839Au, 2000, 573, 0), 0u);
    EXPECT_EQ(driver_call(0x321A839Au, 2001, 4587, 2458), 1u);

    // 2000-02-29 12:34:56 has the DOS date in the upper word and time in the lower.
    constexpr uint32_t packed = 0x285D645Cu;
    EXPECT_EQ(driver_call(0x74772CCCu, date, packed), 0u);
    EXPECT_EQ(mem.read_u16(date), 2000u);
    EXPECT_EQ(mem.read_u16(date + 2), 2u);
    EXPECT_EQ(mem.read_u16(date + 4), 29u);
    EXPECT_EQ(mem.read_u16(date + 6), 12u);
    EXPECT_EQ(mem.read_u16(date + 8), 34u);
    EXPECT_EQ(mem.read_u16(date + 10), 56u);
    mem.write_u16(date + 10, 57);
    EXPECT_EQ(driver_call(0xA4A5BF1Bu, date, parsed), 0u);
    EXPECT_EQ(mem.read_u32(parsed), packed);
    mem.write_u16(date, 1979);
    EXPECT_EQ(call("sceRtcGetDosTime", date, parsed), 0xffffffffu);
    mem.write_u16(date, 2108);
    EXPECT_EQ(driver_call(0xA4A5BF1Bu, date, parsed), 0xffffffffu);

    put("2000-02-28T23:59:59Z");
    EXPECT_EQ(driver_call(0xBDA60897u, tick, text), 0u);
    EXPECT_EQ(driver_call(0xB84AC7D7u, parsed, tick, 1000000), 0u);
    EXPECT_EQ(driver_call(0x1FCE9E23u, text, parsed), 0u);
    EXPECT_EQ(mem.read_cstr(text), std::string("2000-02-29T00:00:00.00Z"));

    // Both libraries share the same alarm. Restore its previous value after the test.
    EXPECT_EQ(call("sceRtcGetAlarmTick", date), 0u);
    EXPECT_EQ(driver_call(0xE09880CFu, parsed), 0u);
    EXPECT_EQ(driver_call(0x366669D6u, tick), 0u);
    EXPECT_EQ(call("sceRtcCompareTick", tick, parsed), 0u);
    EXPECT_EQ(call("sceRtcSetAlarmTick", 0), 0u); // no alarm any more (uOFW, rtc.c)
    EXPECT_EQ(call("sceRtcIsAlarmed", 0), 0u);
    EXPECT_EQ(call("sceRtcGetAlarmTick", tick), 0u);
    EXPECT_EQ(mem.read_u32(tick) | mem.read_u32(tick + 4), 0u);
    EXPECT_EQ(call("sceRtcGetAlarmTick", 0), 0x80000103u);
    EXPECT_EQ(call("sceRtcSetAlarmTick", date), 0u);

    // Nobody has told the time over the network (uOFW).
    mem.write_u32(tick, 5);
    EXPECT_EQ(call("sceRtcGetCurrentNetworkTick", tick), 0x80010001u);
    EXPECT_EQ(mem.read_u32(tick) | mem.read_u32(tick + 4), 0u);

    // The clock was not set within the last hours, and started anew before that.
    const auto tick_of = [&](const char* name) {
        EXPECT_EQ(call(name, tick), 0u);
        return mem.read_u32(tick) | uint64_t{mem.read_u32(tick + 4)} << 32;
    };
    constexpr uint64_t kHour = 3'600'000'000u;
    EXPECT_TRUE(tick_of("sceRtcGetLastReincarnatedTime") < tick_of("sceRtcGetLastAdjustedTime"));
    EXPECT_TRUE(tick_of("sceRtcGetLastAdjustedTime") + kHour < tick_of("sceRtcGetCurrentTick"));
}
