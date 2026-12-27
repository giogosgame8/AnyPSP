#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <limits>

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
            static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                now.time_since_epoch()).count() % 1000000)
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
            static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                now.time_since_epoch()).count() % 1000000)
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

bool rtc_tick_pointers(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) return false;
    try { (void)ctx->mem->host_ptr(ctx->r[4], 8); (void)ctx->mem->host_ptr(ctx->r[5], 8); }
    catch (const MemoryAccessError&) { return false; }
    return true;
}

bool host_local_time(time_t t, std::tm& result) {
#ifdef _WIN32
    return localtime_s(&result, &t) == 0;
#else
    return localtime_r(&t, &result) != nullptr;
#endif
}

void sceRtcConvertUtcToLocalTime(CpuContext* ctx) {
    if (!rtc_tick_pointers(ctx)) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = read_u64(ctx->mem, ctx->r[4]);
    const uint64_t seconds = tick / kTicksPerSec;
    const int64_t unix_seconds = static_cast<int64_t>(seconds) - kUnixEpochDays * 86400;
    const time_t t = static_cast<time_t>(unix_seconds);
    std::tm local{};
    if (static_cast<int64_t>(t) != unix_seconds || !host_local_time(t, local)) {
        ctx->r[2] = 0x80251001u; return;
    }
    const int64_t days = ymd_to_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const int64_t local_seconds = days * 86400 + local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
    if (local_seconds < 0 || static_cast<uint64_t>(local_seconds) >
        (std::numeric_limits<uint64_t>::max() - tick % kTicksPerSec) / kTicksPerSec) {
        ctx->r[2] = 0x80251001u; return;
    }
    write_u64(ctx->mem, ctx->r[5], static_cast<uint64_t>(local_seconds) * kTicksPerSec + tick % kTicksPerSec);
    ctx->r[2] = 0;
}

void sceRtcConvertLocalTimeToUTC(CpuContext* ctx) {
    if (!rtc_tick_pointers(ctx)) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = read_u64(ctx->mem, ctx->r[4]);
    const uint64_t seconds = tick / kTicksPerSec;
    int32_t year, month, day;
    days_to_ymd(static_cast<int64_t>(seconds / 86400), year, month, day);
    if (year < 1 || year > 9999) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t rem = seconds % 86400;
    std::tm local{};
    local.tm_year = year - 1900; local.tm_mon = month - 1; local.tm_mday = day;
    local.tm_hour = static_cast<int>(rem / 3600); local.tm_min = static_cast<int>((rem / 60) % 60);
    local.tm_sec = static_cast<int>(rem % 60); local.tm_isdst = -1;
    const time_t t = std::mktime(&local);
    std::tm check{};
    if (!host_local_time(t, check) || check.tm_year != year - 1900 || check.tm_mon != month - 1 ||
        check.tm_mday != day || check.tm_hour != static_cast<int>(rem / 3600) ||
        check.tm_min != static_cast<int>((rem / 60) % 60) || check.tm_sec != static_cast<int>(rem % 60)) {
        ctx->r[2] = 0x80251001u; return;
    }
    const int64_t utc_seconds = static_cast<int64_t>(t) + kUnixEpochDays * 86400;
    if (utc_seconds < 0 || static_cast<uint64_t>(utc_seconds) >
        (std::numeric_limits<uint64_t>::max() - tick % kTicksPerSec) / kTicksPerSec) {
        ctx->r[2] = 0x80251001u; return;
    }
    write_u64(ctx->mem, ctx->r[5], static_cast<uint64_t>(utc_seconds) * kTicksPerSec + tick % kTicksPerSec);
    ctx->r[2] = 0;
}

void sceRtcTickAddTicks(CpuContext* ctx) {
    const uint64_t src = read_u64(ctx->mem, ctx->r[5]);
    const uint64_t delta = static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32);
    write_u64(ctx->mem, ctx->r[4], src + delta);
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

uint64_t g_alarm_tick = 0;

void tick_add_scaled(CpuContext* ctx, int64_t scale) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) {
        ctx->r[2] = 0x80251001u;
        return;
    }
    const uint64_t src = read_u64(ctx->mem, ctx->r[5]);
    const int32_t amount = static_cast<int32_t>(ctx->r[6]);
    write_u64(ctx->mem, ctx->r[4], static_cast<uint64_t>(static_cast<int64_t>(src) + static_cast<int64_t>(amount) * scale));
    ctx->r[2] = 0;
}

void sceRtcTickAddSeconds(CpuContext* ctx) { tick_add_scaled(ctx, static_cast<int64_t>(kTicksPerSec)); }
void sceRtcTickAddMinutes(CpuContext* ctx) { tick_add_scaled(ctx, static_cast<int64_t>(kTicksPerSec) * 60LL); }
void sceRtcTickAddHours(CpuContext* ctx) { tick_add_scaled(ctx, static_cast<int64_t>(kTicksPerSec) * 3600LL); }
void sceRtcTickAddDays(CpuContext* ctx) { tick_add_scaled(ctx, static_cast<int64_t>(kTicksPerSec) * 86400LL); }
void sceRtcTickAddWeeks(CpuContext* ctx) { tick_add_scaled(ctx, static_cast<int64_t>(kTicksPerSec) * 86400LL * 7LL); }

void tick_add_months(CpuContext* ctx, int32_t delta_months) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = read_u64(ctx->mem, ctx->r[5]);
    const uint64_t us = tick % kTicksPerSec;
    const uint64_t total_sec = tick / kTicksPerSec;
    int32_t y = 1, m = 1, d = 1;
    days_to_ymd(static_cast<int64_t>(total_sec / 86400ULL), y, m, d);
    const uint64_t rem_sec = total_sec % 86400ULL;
    int64_t total_m = (static_cast<int64_t>(y) - 1) * 12 + (m - 1) + delta_months;
    if (total_m < 0) total_m = 0;
    y = static_cast<int32_t>(total_m / 12 + 1);
    m = static_cast<int32_t>(total_m % 12 + 1);
    const int32_t max_d = days_in_month(y, m);
    if (d > max_d) d = max_d;
    const uint64_t out = static_cast<uint64_t>(ymd_to_days(y, m, d)) * 86400ULL * kTicksPerSec +
                         rem_sec * kTicksPerSec + us;
    write_u64(ctx->mem, ctx->r[4], out);
    ctx->r[2] = 0;
}

void sceRtcTickAddMonths(CpuContext* ctx) { tick_add_months(ctx, static_cast<int32_t>(ctx->r[6])); }
void sceRtcTickAddYears(CpuContext* ctx) { tick_add_months(ctx, static_cast<int32_t>(ctx->r[6]) * 12); }

void sceRtcFormatRFC2822LocalTime(CpuContext* ctx) { sceRtcFormatRFC2822(ctx); }
void sceRtcFormatRFC3339LocalTime(CpuContext* ctx) { sceRtcFormatRFC3339(ctx); }

void sceRtcGetTime64_t(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    const int64_t days = ymd_to_days(dt.year, dt.month, dt.day) - kUnixEpochDays;
    const int64_t secs = days * 86400LL + dt.hour * 3600LL + dt.minute * 60LL + dt.second;
    if (ctx->mem && ctx->r[5] != 0) write_u64(ctx->mem, ctx->r[5], static_cast<uint64_t>(secs));
    ctx->r[2] = 0;
}

void write_dt_from_unix(GuestMemory* mem, uint32_t dt_addr, int64_t secs) {
    const int64_t days = kUnixEpochDays + (secs >= 0 ? (secs / 86400LL) : ((secs - 86399LL) / 86400LL));
    int64_t rem = secs % 86400LL;
    if (rem < 0) rem += 86400LL;
    int32_t y = 1970, m = 1, d = 1;
    days_to_ymd(days, y, m, d);
    RtcDateTime dt{
        static_cast<uint16_t>(y), static_cast<uint16_t>(m), static_cast<uint16_t>(d),
        static_cast<uint16_t>(rem / 3600LL), static_cast<uint16_t>((rem % 3600LL) / 60LL),
        static_cast<uint16_t>(rem % 60LL), 0u
    };
    write_dt(mem, dt_addr, dt);
}

void sceRtcSetTime_t(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        write_dt_from_unix(ctx->mem, ctx->r[4], static_cast<int64_t>(static_cast<int32_t>(ctx->r[5])));
    }
    ctx->r[2] = 0;
}

void sceRtcSetTime64_t(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const int64_t secs = static_cast<int64_t>(ctx->r[6]) |
                             (static_cast<int64_t>(static_cast<int32_t>(ctx->r[7])) << 32);
        write_dt_from_unix(ctx->mem, ctx->r[4], secs);
    }
    ctx->r[2] = 0;
}

void sceRtcGetDosTime(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    if (ctx->mem && ctx->r[5] != 0) {
        const uint16_t dos_time = static_cast<uint16_t>(((dt.hour & 0x1F) << 11) |
                                                        ((dt.minute & 0x3F) << 5) |
                                                        ((dt.second / 2) & 0x1F));
        const uint16_t dos_date = static_cast<uint16_t>((((dt.year >= 1980 ? dt.year - 1980 : 0) & 0x7F) << 9) |
                                                        ((dt.month & 0x0F) << 5) |
                                                        (dt.day & 0x1F));
        ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(dos_date) | (static_cast<uint32_t>(dos_time) << 16));
    }
    ctx->r[2] = 0;
}

void sceRtcSetDosTime(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint32_t dos = ctx->r[5];
        const uint16_t dos_date = static_cast<uint16_t>(dos & 0xFFFFu);
        const uint16_t dos_time = static_cast<uint16_t>((dos >> 16) & 0xFFFFu);
        RtcDateTime dt;
        dt.year = static_cast<uint16_t>(((dos_date >> 9) & 0x7Fu) + 1980u);
        dt.month = static_cast<uint16_t>((dos_date >> 5) & 0x0Fu);
        dt.day = static_cast<uint16_t>(dos_date & 0x1Fu);
        dt.hour = static_cast<uint16_t>((dos_time >> 11) & 0x1Fu);
        dt.minute = static_cast<uint16_t>((dos_time >> 5) & 0x3Fu);
        dt.second = static_cast<uint16_t>((dos_time & 0x1Fu) * 2u);
        dt.microsecond = 0u;
        write_dt(ctx->mem, ctx->r[4], dt);
    }
    ctx->r[2] = 0;
}

// 1601-01-01 to 0001-01-01 in days = 584388
constexpr int64_t kWin32EpochDays = 584388LL;

void sceRtcGetWin32FileTime(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    const int64_t days = ymd_to_days(dt.year, dt.month, dt.day) - kWin32EpochDays;
    const uint64_t secs = static_cast<uint64_t>(days) * 86400ULL +
                          dt.hour * 3600ULL + dt.minute * 60ULL + dt.second;
    if (ctx->mem && ctx->r[5] != 0) {
        write_u64(ctx->mem, ctx->r[5], (secs * kTicksPerSec + dt.microsecond) * 10ULL);
    }
    ctx->r[2] = 0;
}

void sceRtcSetWin32FileTime(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0 && ctx->r[5] != 0) {
        const uint64_t ft = read_u64(ctx->mem, ctx->r[5]);
        const uint64_t total_us = ft / 10ULL;
        const uint64_t us = total_us % kTicksPerSec;
        const uint64_t total_sec = total_us / kTicksPerSec;
        const int64_t days = kWin32EpochDays + static_cast<int64_t>(total_sec / 86400ULL);
        uint64_t rem = total_sec % 86400ULL;
        int32_t y = 1601, m = 1, d = 1;
        days_to_ymd(days, y, m, d);
        RtcDateTime dt{
            static_cast<uint16_t>(y), static_cast<uint16_t>(m), static_cast<uint16_t>(d),
            static_cast<uint16_t>(rem / 3600ULL), static_cast<uint16_t>((rem % 3600ULL) / 60ULL),
            static_cast<uint16_t>(rem % 60ULL), static_cast<uint32_t>(us)
        };
        write_dt(ctx->mem, ctx->r[4], dt);
    }
    ctx->r[2] = 0;
}

void sceRtcParseDateTime(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0x80251001u; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[5], 64);
    unsigned y = 1970, mo = 1, d = 1, h = 0, mi = 0, se = 0;
    std::sscanf(s.c_str(), "%u-%u-%uT%u:%u:%u", &y, &mo, &d, &h, &mi, &se);
    const int64_t days = ymd_to_days(static_cast<int32_t>(y), static_cast<int32_t>(mo), static_cast<int32_t>(d));
    const uint64_t tick = (static_cast<uint64_t>(days) * 86400ULL + h * 3600ULL + mi * 60ULL + se) * kTicksPerSec;
    write_u64(ctx->mem, ctx->r[4], tick);
    ctx->r[2] = 0;
}

void sceRtcParseRFC3339(CpuContext* ctx) { sceRtcParseDateTime(ctx); }
void sceRtcGetCurrentNetworkTick(CpuContext* ctx) { sceRtcGetCurrentTick(ctx); }
void sceRtcGetAccumulativeTime(CpuContext* ctx) { sceRtcGetCurrentTick(ctx); }
void sceRtcGetLastAdjustedTime(CpuContext* ctx) { sceRtcGetCurrentTick(ctx); }
void sceRtcGetLastReincarnatedTime(CpuContext* ctx) { sceRtcGetCurrentTick(ctx); }
void sceRtcGetAlarmTick(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) write_u64(ctx->mem, ctx->r[4], g_alarm_tick);
    ctx->r[2] = 0;
}
void sceRtcSetAlarmTick(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) g_alarm_tick = read_u64(ctx->mem, ctx->r[4]);
    ctx->r[2] = 0;
}
void sceRtcIsAlarmed(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRtcRegisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }
void sceRtcUnregisterCallback(CpuContext* ctx) { ctx->r[2] = 0; }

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
    reg.register_by_name("sceRtc", "sceRtcFormatRFC2822LocalTime", &sceRtcFormatRFC2822LocalTime, true);
    reg.register_by_name("sceRtc", "sceRtcFormatRFC3339LocalTime", &sceRtcFormatRFC3339LocalTime, true);
    reg.register_by_name("sceRtc", "sceRtcGetAccumlativeTime", &sceRtcGetAccumulativeTime, true);
    reg.register_by_name("sceRtc", "sceRtcGetAccumulativeTime", &sceRtcGetAccumulativeTime, true);
    reg.register_by_name("sceRtc", "sceRtcGetAlarmTick", &sceRtcGetAlarmTick, true);
    reg.register_by_name("sceRtc", "sceRtcGetCurrentNetworkTick", &sceRtcGetCurrentNetworkTick, true);
    reg.register_by_name("sceRtc", "sceRtcGetDosTime", &sceRtcGetDosTime, true);
    reg.register_by_name("sceRtc", "sceRtcGetLastAdjustedTime", &sceRtcGetLastAdjustedTime, true);
    reg.register_by_name("sceRtc", "sceRtcGetLastReincarnatedTime", &sceRtcGetLastReincarnatedTime, true);
    reg.register_by_name("sceRtc", "sceRtcGetTime64_t", &sceRtcGetTime64_t, true);
    reg.register_by_name("sceRtc", "sceRtcGetWin32FileTime", &sceRtcGetWin32FileTime, true);
    reg.register_by_name("sceRtc", "sceRtcIsAlarmed", &sceRtcIsAlarmed, true);
    reg.register_by_name("sceRtc", "sceRtcParseDateTime", &sceRtcParseDateTime, true);
    reg.register_by_name("sceRtc", "sceRtcParseRFC3339", &sceRtcParseRFC3339, true);
    reg.register_by_name("sceRtc", "sceRtcRegisterCallback", &sceRtcRegisterCallback, true);
    reg.register_by_name("sceRtc", "sceRtcSetAlarmTick", &sceRtcSetAlarmTick, true);
    reg.register_by_name("sceRtc", "sceRtcSetDosTime", &sceRtcSetDosTime, true);
    reg.register_by_name("sceRtc", "sceRtcSetTime64_t", &sceRtcSetTime64_t, true);
    reg.register_by_name("sceRtc", "sceRtcSetTime_t", &sceRtcSetTime_t, true);
    reg.register_by_name("sceRtc", "sceRtcSetWin32FileTime", &sceRtcSetWin32FileTime, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddDays", &sceRtcTickAddDays, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddHours", &sceRtcTickAddHours, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddMinutes", &sceRtcTickAddMinutes, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddMonths", &sceRtcTickAddMonths, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddSeconds", &sceRtcTickAddSeconds, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddWeeks", &sceRtcTickAddWeeks, true);
    reg.register_by_name("sceRtc", "sceRtcTickAddYears", &sceRtcTickAddYears, true);
    reg.register_by_name("sceRtc", "sceRtcUnregisterCallback", &sceRtcUnregisterCallback, true);
    // sceRtc_driver (44 exact matches wired to real sceRtc implementation)
    reg.register_by_name("sceRtc_driver", "sceRtcGetAccumulativeTime", &sceRtcGetAccumulativeTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetAccumlativeTime", &sceRtcGetAccumulativeTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcFormatRFC3339", &sceRtcFormatRFC3339, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetDaysInMonth", &sceRtcGetDaysInMonth, true);
    reg.register_by_name("sceRtc_driver", "sceRtcSetTime64_t", &sceRtcSetTime64_t, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetLastReincarnatedTime", &sceRtcGetLastReincarnatedTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddMicroseconds", &sceRtcTickAddMicroseconds, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddHours", &sceRtcTickAddHours, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetTime_t", &sceRtcGetTime_t, true);
    reg.register_by_name("sceRtc_driver", "sceRtcFormatRFC3339LocalTime", &sceRtcFormatRFC3339LocalTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcParseRFC3339", &sceRtcParseRFC3339, true);
    reg.register_by_name("sceRtc_driver", "sceRtcConvertUtcToLocalTime", &sceRtcConvertUtcToLocalTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetDosTime", &sceRtcGetDosTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcSetTime_t", &sceRtcSetTime_t, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetCurrentTick", &sceRtcGetCurrentTick, true);
    reg.register_by_name("sceRtc_driver", "sceRtcIsLeapYear", &sceRtcIsLeapYear, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddYears", &sceRtcTickAddYears, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddTicks", &sceRtcTickAddTicks, true);
    reg.register_by_name("sceRtc_driver", "sceRtcCheckValid", &sceRtcCheckValid, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetCurrentClock", &sceRtcGetCurrentClock, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetDayOfWeek", &sceRtcGetDayOfWeek, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetLastAdjustedTime", &sceRtcGetLastAdjustedTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcUnregisterCallback", &sceRtcUnregisterCallback, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetTick", &sceRtcGetTick, true);
    reg.register_by_name("sceRtc_driver", "sceRtcConvertLocalTimeToUTC", &sceRtcConvertLocalTimeToUTC, true);
    reg.register_by_name("sceRtc_driver", "sceRtcSetWin32FileTime", &sceRtcSetWin32FileTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcFormatRFC2822LocalTime", &sceRtcFormatRFC2822LocalTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_by_name("sceRtc_driver", "sceRtcIsAlarmed", &sceRtcIsAlarmed, true);
    reg.register_by_name("sceRtc_driver", "sceRtcCompareTick", &sceRtcCompareTick, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetAlarmTick", &sceRtcGetAlarmTick, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetTickResolution", &sceRtcGetTickResolution, true);
    reg.register_by_name("sceRtc_driver", "sceRtcFormatRFC2822", &sceRtcFormatRFC2822, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddWeeks", &sceRtcTickAddWeeks, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetWin32FileTime", &sceRtcGetWin32FileTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddMonths", &sceRtcTickAddMonths, true);
    reg.register_by_name("sceRtc_driver", "sceRtcParseDateTime", &sceRtcParseDateTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetTime64_t", &sceRtcGetTime64_t, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddDays", &sceRtcTickAddDays, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddMinutes", &sceRtcTickAddMinutes, true);
    reg.register_by_name("sceRtc_driver", "sceRtcGetCurrentClockLocalTime", &sceRtcGetCurrentClockLocalTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcSetDosTime", &sceRtcSetDosTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcTickAddSeconds", &sceRtcTickAddSeconds, true);
    reg.register_by_name("sceRtc_driver", "sceRtcRegisterCallback", &sceRtcRegisterCallback, true);
}

} // namespace anypsp::prx
