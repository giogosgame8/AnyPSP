#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace anypsp::prx {
namespace {

constexpr uint64_t kTicksPerSec = 1000000ULL;
// Seconds from 0001-01-01 00:00:00 UTC to 1970-01-01 00:00:00 UTC.
constexpr int64_t kUnixEpochDays = 719162LL;

bool is_leap_year(int32_t year) {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int32_t days_in_month(int32_t year, int32_t month) {
    static constexpr int32_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    if (month == 2 && is_leap_year(year)) return 29;
    return kDays[month - 1];
}

// Days since 0001-01-01 (Gregorian proleptic).
int64_t ymd_to_days(int32_t y, int32_t m, int32_t d) {
    int64_t yr = static_cast<int64_t>(y) - 1;
    int64_t days = yr * 365 + yr / 4 - yr / 100 + yr / 400;
    for (int32_t i = 1; i < m; ++i) days += days_in_month(y, i);
    days += (d - 1);
    return days;
}

void days_to_ymd(int64_t days, int32_t& y, int32_t& m, int32_t& d) {
    int64_t y400 = days / 146097;
    int64_t rem = days % 146097;
    if (rem < 0) { rem += 146097; --y400; }
    int64_t y100 = rem / 36524;
    if (y100 == 4) y100 = 3;
    rem -= y100 * 36524;
    int64_t y4 = rem / 1461;
    rem -= y4 * 1461;
    int64_t y1 = rem / 365;
    if (y1 == 4) y1 = 3;
    rem -= y1 * 365;
    y = static_cast<int32_t>(y400 * 400 + y100 * 100 + y4 * 4 + y1 + 1);
    m = 1;
    while (m <= 12) {
        int32_t dim = days_in_month(y, m);
        if (rem < dim) break;
        rem -= dim;
        ++m;
    }
    d = static_cast<int32_t>(rem + 1);
}

struct RtcDateTime {
    uint16_t year = 1970, month = 1, day = 1, hour = 0, minute = 0, second = 0;
    uint32_t microsecond = 0;
};

RtcDateTime read_dt(GuestMemory* mem, uint32_t addr) {
    RtcDateTime dt;
    if (!mem || !addr) return dt;
    dt.year = mem->read_u16(addr + 0);
    dt.month = mem->read_u16(addr + 2);
    dt.day = mem->read_u16(addr + 4);
    dt.hour = mem->read_u16(addr + 6);
    dt.minute = mem->read_u16(addr + 8);
    dt.second = mem->read_u16(addr + 10);
    dt.microsecond = mem->read_u32(addr + 12);
    return dt;
}

void write_dt(GuestMemory* mem, uint32_t addr, const RtcDateTime& dt) {
    if (!mem || !addr) return;
    mem->write_u16(addr + 0, dt.year);
    mem->write_u16(addr + 2, dt.month);
    mem->write_u16(addr + 4, dt.day);
    mem->write_u16(addr + 6, dt.hour);
    mem->write_u16(addr + 8, dt.minute);
    mem->write_u16(addr + 10, dt.second);
    mem->write_u32(addr + 12, dt.microsecond);
}

uint64_t read_u64(GuestMemory* mem, uint32_t addr) {
    if (!mem || !addr) return 0;
    return static_cast<uint64_t>(mem->read_u32(addr)) |
           (static_cast<uint64_t>(mem->read_u32(addr + 4)) << 32);
}

void write_u64(GuestMemory* mem, uint32_t addr, uint64_t v) {
    if (!mem || !addr) return;
    mem->write_u32(addr + 0, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    mem->write_u32(addr + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
}

bool valid_dt(const RtcDateTime& dt) {
    return dt.year >= 1 && dt.year <= 9999 &&
           dt.month >= 1 && dt.month <= 12 &&
           dt.day >= 1 && dt.day <= days_in_month(dt.year, dt.month) &&
           dt.hour < 24 && dt.minute < 60 && dt.second < 60 &&
           dt.microsecond < 1000000u;
}

void sceRtcGetTickResolution(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(kTicksPerSec);
}

void sceRtcGetCurrentTick(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const uint64_t unix_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now).count());
        const uint64_t psp_tick = static_cast<uint64_t>(kUnixEpochDays) * 86400ULL * kTicksPerSec + unix_us;
        write_u64(ctx->mem, ctx->r[4], psp_tick);
    }
    ctx->r[2] = 0;
}

void sceRtcGetCurrentClock(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const auto now = std::chrono::system_clock::now();
        const auto t = std::chrono::system_clock::to_time_t(now);
        std::tm utc{};
#ifdef _WIN32
        gmtime_s(&utc, &t);
#else
        gmtime_r(&t, &utc);
#endif
        RtcDateTime dt{
            static_cast<uint16_t>(utc.tm_year + 1900),
            static_cast<uint16_t>(utc.tm_mon + 1),
            static_cast<uint16_t>(utc.tm_mday),
            static_cast<uint16_t>(utc.tm_hour),
            static_cast<uint16_t>(utc.tm_min),
            static_cast<uint16_t>(utc.tm_sec),
            0u
        };
        write_dt(ctx->mem, ctx->r[4], dt);
    }
    ctx->r[2] = 0;
}

void sceRtcGetCurrentClockLocalTime(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const auto now = std::chrono::system_clock::now();
        const auto t = std::chrono::system_clock::to_time_t(now);
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &t);
#else
        localtime_r(&t, &local);
#endif
        RtcDateTime dt{
            static_cast<uint16_t>(local.tm_year + 1900),
            static_cast<uint16_t>(local.tm_mon + 1),
            static_cast<uint16_t>(local.tm_mday),
            static_cast<uint16_t>(local.tm_hour),
            static_cast<uint16_t>(local.tm_min),
            static_cast<uint16_t>(local.tm_sec),
            0u
        };
        write_dt(ctx->mem, ctx->r[4], dt);
    }
    ctx->r[2] = 0;
}

void sceRtcGetTick(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    if (!valid_dt(dt)) { ctx->r[2] = 0x80251001u; return; }
    const int64_t days = ymd_to_days(dt.year, dt.month, dt.day);
    const uint64_t secs = static_cast<uint64_t>(days) * 86400ULL +
                          dt.hour * 3600ULL + dt.minute * 60ULL + dt.second;
    write_u64(ctx->mem, ctx->r[5], secs * kTicksPerSec + dt.microsecond);
    ctx->r[2] = 0;
}

void sceRtcSetTick(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = read_u64(ctx->mem, ctx->r[5]);
    const uint64_t us = tick % kTicksPerSec;
    const uint64_t total_sec = tick / kTicksPerSec;
    const int64_t days = static_cast<int64_t>(total_sec / 86400ULL);
    uint64_t rem_sec = total_sec % 86400ULL;
    int32_t y = 1, m = 1, d = 1;
    days_to_ymd(days, y, m, d);
    RtcDateTime dt;
    dt.year = static_cast<uint16_t>(y);
    dt.month = static_cast<uint16_t>(m);
    dt.day = static_cast<uint16_t>(d);
    dt.hour = static_cast<uint16_t>(rem_sec / 3600ULL);
    rem_sec %= 3600ULL;
    dt.minute = static_cast<uint16_t>(rem_sec / 60ULL);
    dt.second = static_cast<uint16_t>(rem_sec % 60ULL);
    dt.microsecond = static_cast<uint32_t>(us);
    write_dt(ctx->mem, ctx->r[4], dt);
    ctx->r[2] = 0;
}

void sceRtcCompareTick(CpuContext* ctx) {
    const uint64_t a = read_u64(ctx->mem, ctx->r[4]);
    const uint64_t b = read_u64(ctx->mem, ctx->r[5]);
    ctx->r[2] = (a < b) ? 0xFFFFFFFFu : (a > b ? 1u : 0u);
}

void sceRtcConvertUtcToLocalTime(CpuContext* ctx) {
    const uint64_t utc = read_u64(ctx->mem, ctx->r[4]);
    write_u64(ctx->mem, ctx->r[5], utc);
    ctx->r[2] = 0;
}

void sceRtcConvertLocalTimeToUTC(CpuContext* ctx) {
    const uint64_t local = read_u64(ctx->mem, ctx->r[4]);
    write_u64(ctx->mem, ctx->r[5], local);
    ctx->r[2] = 0;
}

void sceRtcTickAddTicks(CpuContext* ctx) {
    const uint64_t src = read_u64(ctx->mem, ctx->r[5]);
    const int64_t delta = static_cast<int64_t>(ctx->r[6]) |
                          (static_cast<int64_t>(static_cast<int32_t>(ctx->r[7])) << 32);
    write_u64(ctx->mem, ctx->r[4], static_cast<uint64_t>(static_cast<int64_t>(src) + delta));
    ctx->r[2] = 0;
}

void sceRtcTickAddMicroseconds(CpuContext* ctx) { sceRtcTickAddTicks(ctx); }

void sceRtcIsLeapYear(CpuContext* ctx) {
    ctx->r[2] = is_leap_year(static_cast<int32_t>(ctx->r[4])) ? 1u : 0u;
}

void sceRtcGetDaysInMonth(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(
        days_in_month(static_cast<int32_t>(ctx->r[4]), static_cast<int32_t>(ctx->r[5])));
}

void sceRtcGetDayOfWeek(CpuContext* ctx) {
    const int32_t y = static_cast<int32_t>(ctx->r[4]);
    const int32_t m = static_cast<int32_t>(ctx->r[5]);
    const int32_t d = static_cast<int32_t>(ctx->r[6]);
    // 0001-01-01 was Monday (1). PSP returns 0=Sunday..6=Saturday.
    const int64_t days = ymd_to_days(y, m, d);
    ctx->r[2] = static_cast<uint32_t>((days + 1) % 7);
}

void sceRtcCheckValid(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    ctx->r[2] = valid_dt(dt) ? 0u : 0x80251001u;
}

void sceRtcFormatRFC2822(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5]) {
        const RtcDateTime dt = read_dt(ctx->mem, ctx->r[5]);
        char buf[64]{};
        const int n = std::snprintf(buf, sizeof(buf), "%02u/%02u/%04u %02u:%02u:%02u +0000",
                                    dt.day, dt.month, dt.year, dt.hour, dt.minute, dt.second);
        if (n > 0) ctx->mem->write_block(ctx->r[4], buf, static_cast<size_t>(n + 1));
    }
    ctx->r[2] = 0;
}

void sceRtcFormatRFC3339(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] && ctx->r[5]) {
        const RtcDateTime dt = read_dt(ctx->mem, ctx->r[5]);
        char buf[64]{};
        const int n = std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u.%02uZ",
                                    dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second,
                                    dt.microsecond / 10000u);
        if (n > 0) ctx->mem->write_block(ctx->r[4], buf, static_cast<size_t>(n + 1));
    }
    ctx->r[2] = 0;
}

void sceRtcGetTime_t(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    const int64_t days = ymd_to_days(dt.year, dt.month, dt.day) - kUnixEpochDays;
    const int64_t secs = days * 86400LL + dt.hour * 3600LL + dt.minute * 60LL + dt.second;
    if (ctx->mem && ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(secs & 0xFFFFFFFFLL));
    }
    ctx->r[2] = 0;
}

} // namespace

void register_sce_rtc(nid::NidRegistry& reg) {
    reg.register_by_name("sceRtc", "sceRtcGetTickResolution", &sceRtcGetTickResolution, true);
    reg.register_by_name("sceRtc", "sceRtcGetCurrentTick", &sceRtcGetCurrentTick, true);
    reg.register_by_name("sceRtc", "sceRtcGetCurrentClock", &sceRtcGetCurrentClock, true);
    reg.register_by_name("sceRtc", "sceRtcGetCurrentClockLocalTime", &sceRtcGetCurrentClockLocalTime, true);
    reg.register_by_name("sceRtc", "sceRtcGetTick", &sceRtcGetTick, true);
    reg.register_by_name("sceRtc", "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_by_name("sceRtc", "sceRtcCompareTick", &sceRtcCompareTick, true);
    reg.register_by_name("sceRtc", "sceRtcConvertUtcToLocalTime", &sceRtcConvertUtcToLocalTime, true);
    reg.register_by_name("sceRtc", "sceRtcConvertLocalTimeToUTC", &sceRtcConvertLocalTimeToUTC, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddTicks", &sceRtcTickAddTicks, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddMicroseconds", &sceRtcTickAddMicroseconds, true);
    reg.register_by_name("sceRtc", "sceRtcIsLeapYear", &sceRtcIsLeapYear, true);
    reg.register_by_name("sceRtc", "sceRtcGetDaysInMonth", &sceRtcGetDaysInMonth, true);
    reg.register_by_name("sceRtc", "sceRtcGetDayOfWeek", &sceRtcGetDayOfWeek, true);
    reg.register_by_name("sceRtc", "sceRtcCheckValid", &sceRtcCheckValid, true);
    reg.register_by_name("sceRtc", "sceRtcFormatRFC2822", &sceRtcFormatRFC2822, true);
    reg.register_by_name("sceRtc", "sceRtcFormatRFC3339", &sceRtcFormatRFC3339, true);
    reg.register_by_name("sceRtc", "sceRtcGetTime_t", &sceRtcGetTime_t, true);
}

} // namespace anypsp::prx
