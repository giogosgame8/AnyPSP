#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>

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

constexpr uint32_t kInvalidValue = 0x800001FEu;
constexpr uint32_t kUnreadableText = 0xFFFFFFFFu;

bool rtc_range(GuestMemory* mem, uint32_t addr, size_t size) {
    if (!mem || !addr) return false;
    try { (void)mem->host_ptr(addr, size); return true; }
    catch (const MemoryAccessError&) { return false; }
}

RtcDateTime date_of(uint64_t tick) {
    const uint64_t seconds = tick / kTicksPerSec, rem = seconds % 86400;
    int32_t y, m, d;
    days_to_ymd(static_cast<int64_t>(seconds / 86400), y, m, d);
    return {static_cast<uint16_t>(y), static_cast<uint16_t>(m), static_cast<uint16_t>(d),
            static_cast<uint16_t>(rem / 3600), static_cast<uint16_t>((rem / 60) % 60),
            static_cast<uint16_t>(rem % 60), static_cast<uint32_t>(tick % kTicksPerSec)};
}

bool tick_to_date(uint64_t tick, RtcDateTime& dt) {
    const uint64_t seconds = tick / kTicksPerSec;
    int32_t y, m, d;
    days_to_ymd(static_cast<int64_t>(seconds / 86400), y, m, d);
    if (y < 1 || y > 9999) return false;
    dt = date_of(tick);
    return true;
}

bool offset_tick(uint64_t tick, int32_t minutes, uint64_t& result) {
    const int64_t delta = static_cast<int64_t>(minutes) * 60 * static_cast<int64_t>(kTicksPerSec);
    if (delta < 0 && tick < static_cast<uint64_t>(-delta)) return false;
    if (delta > 0 && tick > std::numeric_limits<uint64_t>::max() - static_cast<uint64_t>(delta)) return false;
    result = delta < 0 ? tick - static_cast<uint64_t>(-delta) : tick + static_cast<uint64_t>(delta);
    return true;
}

void sceRtcGetTickResolution(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(kTicksPerSec);
}

uint64_t current_tick() {
    return static_cast<uint64_t>(kUnixEpochDays) * 86400ULL * kTicksPerSec + host_date_us();
}

void sceRtcGetCurrentTick(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        write_u64(ctx->mem, ctx->r[4], current_tick());
    }
    ctx->r[2] = 0;
}

void sceRtcGetCurrentClock(CpuContext* ctx) {
    if (!rtc_range(ctx->mem, ctx->r[4], 16)) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = current_tick();
    const int64_t zone_minutes = static_cast<int32_t>(ctx->r[5]);
    write_dt(ctx->mem, ctx->r[4], date_of(tick + static_cast<uint64_t>(zone_minutes) * 60 * kTicksPerSec));
    ctx->r[2] = 0;
}

// What the menu has just set. Before that it is what its settings say, and without a menu the computer's zone.
std::optional<int32_t> g_time_zone;

std::optional<int32_t> set_time_zone() { return g_time_zone ? g_time_zone : chosen_time_zone(); }

std::filesystem::path clock_file() { return system_settings_folder() / "anypsp_clock.txt"; }

// When somebody last set the clock, and when it last started anew because the battery was empty. Until the clock has been
// set these are fixed dates of long ago, as in PPSSPP: some games do not go on when the clock was changed a moment ago.
constexpr uint64_t yearly_tick(uint64_t years) {
    return (static_cast<uint64_t>(kUnixEpochDays) + years * 365u) * 86400ULL * kTicksPerSec;
}
constexpr uint64_t kFirstAdjusted = yearly_tick(41), kLastReincarnated = yearly_tick(40);
uint64_t g_last_adjusted = kFirstAdjusted;

/// The clock goes on as it was set, like that of a PSP.
void load_clock() {
    g_time_zone.reset();
    int64_t shift = 0;
    std::ifstream file(clock_file());
    if (!(file >> shift)) shift = 0;
    file.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    if (!(file >> g_last_adjusted)) g_last_adjusted = kFirstAdjusted;
    constexpr int64_t kThousandYears = 1000LL * 366 * 86400 * 1000000;
    host_date_set_shift(shift > -kThousandYears && shift < kThousandYears ? shift : 0);
}

/// sceRtcSetCurrentTick(tick in UTC)
void sceRtcSetCurrentTick(CpuContext* ctx) {
    constexpr uint64_t kEpoch = static_cast<uint64_t>(kUnixEpochDays) * 86400ULL * kTicksPerSec;
    RtcDateTime date;
    if (!rtc_range(ctx->mem, ctx->r[4], 8)) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = read_u64(ctx->mem, ctx->r[4]);
    if (tick < kEpoch || !tick_to_date(tick, date)) { ctx->r[2] = kInvalidValue; return; }
    host_date_set_shift(host_date_shift() + static_cast<int64_t>(tick - current_tick()));
    std::error_code ec;
    std::filesystem::create_directories(clock_file().parent_path(), ec);
    g_last_adjusted = tick;
    std::ofstream(clock_file()) << host_date_shift() << " microseconds ahead of the computer's clock\n"
                                << g_last_adjusted << " is when it was set\n";
    ctx->r[2] = 0;
}

/// sceRtcSetConf(date format, time format, time zone, summer time), both of the last in minutes.
void sceRtcSetConf(CpuContext* ctx) {
    constexpr int32_t kDay = 24 * 60;
    const auto zone = static_cast<int32_t>(ctx->r[6]), summer = static_cast<int32_t>(ctx->r[7]);
    if (zone > -kDay && zone < kDay && summer >= 0 && summer < kDay) g_time_zone = zone + summer;
    ctx->r[2] = 0;
}

void sceRtcGetCurrentClockLocalTime(CpuContext* ctx) {
    if (const auto zone = set_time_zone(); zone && ctx->mem && ctx->r[4] != 0) {
        uint64_t local;
        if (offset_tick(current_tick(), *zone, local)) write_dt(ctx->mem, ctx->r[4], date_of(local));
    } else if (ctx->mem && ctx->r[4] != 0) {
        const uint64_t now = host_date_us();
        const auto t = static_cast<std::time_t>(now / 1000000u);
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
            static_cast<uint32_t>(now % 1000000u)
        };
        write_dt(ctx->mem, ctx->r[4], dt);
    }
    ctx->r[2] = 0;
}

void sceRtcGetTick(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    RtcDateTime checked = dt;
    checked.microsecond = 0; // more than a second is added as it is
    if (!valid_dt(checked)) { ctx->r[2] = kInvalidValue; return; }
    const int64_t days = ymd_to_days(dt.year, dt.month, dt.day);
    const uint64_t secs = static_cast<uint64_t>(days) * 86400ULL +
                          dt.hour * 3600ULL + dt.minute * 60ULL + dt.second;
    write_u64(ctx->mem, ctx->r[5], secs * kTicksPerSec + dt.microsecond);
    ctx->r[2] = 0;
}

void sceRtcSetTick(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0x80251001u; return; }
    write_dt(ctx->mem, ctx->r[4], date_of(read_u64(ctx->mem, ctx->r[5])));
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

/// Writes a tick that is some minutes away from another one.
void convert_by(CpuContext* ctx, int32_t minutes) {
    uint64_t tick;
    if (!offset_tick(read_u64(ctx->mem, ctx->r[4]), minutes, tick)) { ctx->r[2] = 0x80251001u; return; }
    write_u64(ctx->mem, ctx->r[5], tick);
    ctx->r[2] = 0;
}

void sceRtcConvertUtcToLocalTime(CpuContext* ctx) {
    if (!rtc_tick_pointers(ctx)) { ctx->r[2] = 0x80251001u; return; }
    if (const auto zone = set_time_zone()) return convert_by(ctx, *zone);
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
    if (const auto zone = set_time_zone()) return convert_by(ctx, -*zone);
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
    if (!rtc_tick_pointers(ctx)) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t src = read_u64(ctx->mem, ctx->r[5]);
    const uint64_t delta = static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32);
    write_u64(ctx->mem, ctx->r[4], src + delta);
    ctx->r[2] = 0;
}


void sceRtcIsLeapYear(CpuContext* ctx) {
    ctx->r[2] = is_leap_year(static_cast<int32_t>(ctx->r[4])) ? 1u : 0u;
}

void sceRtcGetDaysInMonth(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(
        days_in_month(static_cast<int32_t>(ctx->r[4]), static_cast<int32_t>(ctx->r[5])));
}

void sceRtcGetDayOfWeek(CpuContext* ctx) {
    // Months that do not exist also have an answer on a PSP. PPSSPP (GPL 2 or later) found the rule in the recordings: 0 counts
    // like August, and after December come 31, 31, 30, 31 and 30 days, again and again.
    uint32_t month = ctx->r[5] == 0u ? 8u : ctx->r[5];
    int64_t day = ctx->r[6];
    if (month > 12u) {
        constexpr std::array<int64_t, 5> kDaysBefore = {0, 31, 62, 92, 123};
        day += (month - 12u) / 5u * int64_t{153} + kDaysBefore[(month - 12u) % 5u];
        month = 12u;
    }
    // 0001-01-01 was a Monday. Sunday is 0.
    const int64_t days = ymd_to_days(static_cast<int32_t>(ctx->r[4]), static_cast<int32_t>(month), 1) + day;
    ctx->r[2] = static_cast<uint32_t>((days % 7 + 7) % 7);
}

void sceRtcCheckValid(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    int32_t result = 0; // or the number of the first wrong field, negative
    if (dt.year < 1 || dt.year > 9999) result = -1;
    else if (dt.month < 1 || dt.month > 12) result = -2;
    else if (dt.day < 1 || dt.day > days_in_month(dt.year, dt.month)) result = -3;
    else if (dt.hour > 23) result = -4;
    else if (dt.minute > 59) result = -5;
    else if (dt.second > 59) result = -6;
    else if (dt.microsecond > 999999u) result = -7;
    ctx->r[2] = static_cast<uint32_t>(result);
}

bool local_offset(uint64_t tick, int32_t& minutes) {
    if (const auto zone = set_time_zone()) {
        minutes = *zone;
        return true;
    }
    const int64_t seconds = static_cast<int64_t>(tick / kTicksPerSec) - kUnixEpochDays * 86400;
    const time_t t = static_cast<time_t>(seconds);
    std::tm local{};
    if (static_cast<int64_t>(t) != seconds || !host_local_time(t, local)) return false;
    const int64_t local_seconds = ymd_to_days(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) * 86400 +
                                  local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
    const int64_t utc_seconds = static_cast<int64_t>(tick / kTicksPerSec);
    const int64_t offset = (local_seconds - utc_seconds) / 60;
    if (offset < -1439 || offset > 1439) return false;
    minutes = static_cast<int32_t>(offset);
    return true;
}

void format_rfc(CpuContext* ctx, bool rfc3339, bool local) {
    if (!rtc_range(ctx->mem, ctx->r[5], 8)) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = read_u64(ctx->mem, ctx->r[5]);
    int32_t zone = static_cast<int32_t>(ctx->r[6]);
    if (local && !local_offset(tick, zone)) { ctx->r[2] = 0x80251001u; return; }
    uint64_t shifted;
    RtcDateTime dt;
    if (zone < -1439 || zone > 1439 || !offset_tick(tick, zone, shifted) || !tick_to_date(shifted, dt)) {
        ctx->r[2] = 0x80251001u; return;
    }
    const int32_t magnitude = zone < 0 ? -zone : zone;
    char out[64]{};
    int n;
    if (rfc3339) {
        char suffix[8] = "Z";
        if (zone) std::snprintf(suffix, sizeof(suffix), "%c%02d:%02d", zone < 0 ? '-' : '+', magnitude / 60, magnitude % 60);
        n = std::snprintf(out, sizeof(out), "%04u-%02u-%02uT%02u:%02u:%02u.%02u%s",
                          dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second, dt.microsecond / 10000, suffix);
    } else {
        static constexpr const char* weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        static constexpr const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        const auto day = static_cast<size_t>((ymd_to_days(dt.year, dt.month, dt.day) + 1) % 7);
        n = std::snprintf(out, sizeof(out), "%s, %02u %s %04u %02u:%02u:%02u %c%02d%02d",
                          weekdays[day], dt.day, months[dt.month - 1], dt.year, dt.hour, dt.minute, dt.second,
                          zone < 0 ? '-' : '+', magnitude / 60, magnitude % 60);
    }
    if (n < 0 || static_cast<size_t>(n) >= sizeof(out) || !rtc_range(ctx->mem, ctx->r[4], static_cast<size_t>(n) + 1)) {
        ctx->r[2] = 0x80251001u; return;
    }
    ctx->mem->write_block(ctx->r[4], out, static_cast<size_t>(n) + 1);
    ctx->r[2] = 0;
}

void sceRtcFormatRFC2822(CpuContext* ctx) { format_rfc(ctx, false, false); }
void sceRtcFormatRFC3339(CpuContext* ctx) { format_rfc(ctx, true, false); }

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

void tick_add_scaled(CpuContext* ctx, uint64_t scale, bool wide = false) {
    if (!rtc_tick_pointers(ctx)) {
        ctx->r[2] = 0x80251001u;
        return;
    }
    const uint64_t src = read_u64(ctx->mem, ctx->r[5]);
    const uint64_t amount = wide
        ? uint64_t{ctx->r[6]} | (uint64_t{ctx->r[7]} << 32)
        : static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(ctx->r[6])));
    write_u64(ctx->mem, ctx->r[4], src + amount * scale);
    ctx->r[2] = 0;
}

void sceRtcTickAddMicroseconds(CpuContext* ctx) { tick_add_scaled(ctx, 1, true); }
void sceRtcTickAddSeconds(CpuContext* ctx) { tick_add_scaled(ctx, kTicksPerSec, true); }
void sceRtcTickAddMinutes(CpuContext* ctx) { tick_add_scaled(ctx, kTicksPerSec * 60, true); }
void sceRtcTickAddHours(CpuContext* ctx) { tick_add_scaled(ctx, kTicksPerSec * 3600); }
void sceRtcTickAddDays(CpuContext* ctx) { tick_add_scaled(ctx, kTicksPerSec * 86400); }
void sceRtcTickAddWeeks(CpuContext* ctx) { tick_add_scaled(ctx, kTicksPerSec * 86400 * 7); }

void tick_add_months(CpuContext* ctx, int64_t delta_months) {
    if (!rtc_tick_pointers(ctx)) { ctx->r[2] = 0x80251001u; return; }
    const uint64_t tick = read_u64(ctx->mem, ctx->r[5]);
    const uint64_t us = tick % kTicksPerSec;
    const uint64_t total_sec = tick / kTicksPerSec;
    int32_t y = 1, m = 1, d = 1;
    days_to_ymd(static_cast<int64_t>(total_sec / 86400ULL), y, m, d);
    const uint64_t rem_sec = total_sec % 86400ULL;
    int64_t total_m = (static_cast<int64_t>(y) - 1) * 12 + (m - 1) + delta_months;
    if (total_m < 0 || total_m >= 9999 * 12) { ctx->r[2] = 0; return; } // nothing is written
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
void sceRtcTickAddYears(CpuContext* ctx) { tick_add_months(ctx, static_cast<int64_t>(static_cast<int32_t>(ctx->r[6])) * 12); }

void sceRtcFormatRFC2822LocalTime(CpuContext* ctx) { format_rfc(ctx, false, true); }
void sceRtcFormatRFC3339LocalTime(CpuContext* ctx) { format_rfc(ctx, true, true); }

void sceRtcGetTime64_t(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    const int64_t days = ymd_to_days(dt.year, dt.month, dt.day) - kUnixEpochDays;
    const int64_t secs = days * 86400LL + dt.hour * 3600LL + dt.minute * 60LL + dt.second;
    if (ctx->mem && ctx->r[5] != 0) write_u64(ctx->mem, ctx->r[5], static_cast<uint64_t>(secs));
    ctx->r[2] = 0;
}

void write_dt_from_unix(GuestMemory* mem, uint32_t dt_addr, int64_t secs) {
    // Counted in microseconds of 64 bits, which times far in the future overflow.
    const uint64_t tick = (static_cast<uint64_t>(kUnixEpochDays) * 86400u + static_cast<uint64_t>(secs)) * kTicksPerSec;
    write_dt(mem, dt_addr, date_of(tick));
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
    if (dt.year < 1980 || dt.year > 2107) {
        ctx->r[2] = 0xffffffffu;
        return;
    }
    if (ctx->mem && ctx->r[5] != 0) {
        const uint16_t dos_time = static_cast<uint16_t>(
            ((dt.hour & 0x1F) << 11) | ((dt.minute & 0x3F) << 5) | ((dt.second / 2) & 0x1F));
        const uint16_t dos_date = static_cast<uint16_t>(((dt.year - 1980) << 9) |
                                                        ((dt.month & 0x0F) << 5) | (dt.day & 0x1F));
        ctx->mem->write_u32(ctx->r[5], (static_cast<uint32_t>(dos_date) << 16) | dos_time);
    }
    ctx->r[2] = 0;
}

void sceRtcSetDosTime(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint32_t dos = ctx->r[5];
        const uint16_t dos_date = static_cast<uint16_t>(dos >> 16);
        const uint16_t dos_time = static_cast<uint16_t>(dos & 0xFFFFu);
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

// Windows counts steps of 100 ns from 1601-01-01.
constexpr uint64_t kWin32Epoch = 584388ULL * 86400 * kTicksPerSec;

void sceRtcGetWin32FileTime(CpuContext* ctx) {
    const RtcDateTime dt = read_dt(ctx->mem, ctx->r[4]);
    if (!rtc_range(ctx->mem, ctx->r[5], 8)) { ctx->r[2] = kInvalidValue; return; }
    // The 31st of a shorter month is the first of the next.
    const bool valid = dt.year >= 1601 && dt.month >= 1 && dt.month <= 12 && dt.day >= 1;
    uint64_t time = 0;
    if (valid) {
        const uint64_t seconds = static_cast<uint64_t>(ymd_to_days(dt.year, dt.month, dt.day)) * 86400 +
                                 dt.hour * 3600u + dt.minute * 60u + dt.second;
        time = (seconds * kTicksPerSec + dt.microsecond - kWin32Epoch) * 10;
    }
    write_u64(ctx->mem, ctx->r[5], time);
    ctx->r[2] = valid ? 0u : kInvalidValue;
}

/// $a0: date to fill in, $a2/$a3: the time itself.
void sceRtcSetWin32FileTime(CpuContext* ctx) {
    const uint64_t time = ctx->r[6] | (uint64_t{ctx->r[7]} << 32);
    if (ctx->mem && ctx->r[4] != 0) write_dt(ctx->mem, ctx->r[4], date_of(time / 10 + kWin32Epoch));
    ctx->r[2] = 0;
}

void sceRtcParseRFC3339(CpuContext* ctx);

void sceRtcParseDateTime(CpuContext* ctx) {
    constexpr uint32_t error = kUnreadableText;
    if (!rtc_range(ctx->mem, ctx->r[4], 8) || !rtc_range(ctx->mem, ctx->r[5], 1)) {
        ctx->r[2] = error; return;
    }
    std::string input;
    try { input = ctx->mem->read_cstr(ctx->r[5], 128); }
    catch (const MemoryAccessError&) { ctx->r[2] = error; return; }
    if (input.size() >= 128) { ctx->r[2] = error; return; }
    if (input.size() >= 5 && input[4] == '-') { sceRtcParseRFC3339(ctx); return; }
    const size_t comma = input.find(',');
    // The day of the week is needed, and there is one space between the parts.
    if (comma == std::string::npos || input.find("  ") != std::string::npos) { ctx->r[2] = error; return; }
    input = input.substr(comma + 1);
    std::istringstream stream(input);
    stream.imbue(std::locale::classic());
    std::tm date{};
    std::string zone, extra;
    stream >> std::get_time(&date, "%d %b %Y %H:%M:%S") >> zone;
    if (!stream || (stream >> extra)) { ctx->r[2] = error; return; }
    int32_t offset = 0;
    if (zone != "GMT" && zone != "UT" && zone != "Z") {
        if (zone.size() != 5 || (zone[0] != '+' && zone[0] != '-')) { ctx->r[2] = error; return; }
        for (size_t i = 1; i < 5; ++i) {
            if (zone[i] < '0' || zone[i] > '9') { ctx->r[2] = error; return; }
        }
        const int hours = (zone[1] - '0') * 10 + zone[2] - '0';
        const int mins = (zone[3] - '0') * 10 + zone[4] - '0';
        if (hours > 23 || mins > 59) { ctx->r[2] = error; return; }
        offset = (hours * 60 + mins) * (zone[0] == '-' ? -1 : 1);
    }
    const int year = date.tm_year + 1900;
    if (year < 1 || year > 9999) { ctx->r[2] = error; return; }
    const RtcDateTime dt{static_cast<uint16_t>(year), static_cast<uint16_t>(date.tm_mon + 1),
                         static_cast<uint16_t>(date.tm_mday), static_cast<uint16_t>(date.tm_hour),
                         static_cast<uint16_t>(date.tm_min), static_cast<uint16_t>(date.tm_sec), 0};
    if (!valid_dt(dt)) { ctx->r[2] = error; return; }
    const uint64_t seconds = static_cast<uint64_t>(ymd_to_days(year, dt.month, dt.day)) * 86400 +
                             dt.hour * 3600 + dt.minute * 60 + dt.second;
    uint64_t tick;
    RtcDateTime check;
    if (!offset_tick(seconds * kTicksPerSec, -offset, tick) || !tick_to_date(tick, check)) {
        ctx->r[2] = error; return;
    }
    write_u64(ctx->mem, ctx->r[4], tick);
    ctx->r[2] = 0;
}

void sceRtcParseRFC3339(CpuContext* ctx) {
    constexpr uint32_t error = kUnreadableText;
    if (!rtc_range(ctx->mem, ctx->r[4], 8) || !rtc_range(ctx->mem, ctx->r[5], 1)) {
        ctx->r[2] = error; return;
    }
    std::string input;
    try { input = ctx->mem->read_cstr(ctx->r[5], 128); }
    catch (const MemoryAccessError&) { ctx->r[2] = error; return; }
    size_t pos = 0;
    auto digits = [&](size_t count, unsigned& value) {
        if (count > input.size() - pos) return false;
        value = 0;
        for (size_t i = 0; i < count; ++i) {
            const char c = input[pos++];
            if (c < '0' || c > '9') return false;
            value = value * 10 + static_cast<unsigned>(c - '0');
        }
        return true;
    };
    auto take = [&](char c) {
        if (pos >= input.size() || input[pos] != c) return false;
        ++pos; return true;
    };
    unsigned y, m, d, h, min, sec;
    if (!digits(4, y) || !take('-') || !digits(2, m) || !take('-') || !digits(2, d) ||
        !(take('T') || take('t')) || !digits(2, h) || !take(':') || !digits(2, min) ||
        !take(':') || !digits(2, sec)) { ctx->r[2] = error; return; }
    uint32_t fraction = 0;
    if (take('.')) {
        size_t count = 0;
        while (pos < input.size() && input[pos] >= '0' && input[pos] <= '9') {
            if (count < 6) fraction = fraction * 10 + static_cast<unsigned>(input[pos] - '0');
            ++count; ++pos;
        }
        if (!count) { ctx->r[2] = error; return; }
        while (count++ < 6) fraction *= 10;
    }
    int32_t zone = 0;
    if (!(take('Z') || take('z'))) {
        const bool negative = take('-');
        if (!negative && !take('+')) { ctx->r[2] = error; return; }
        unsigned zh, zm;
        if (!digits(2, zh) || !take(':') || !digits(2, zm) || zh > 23 || zm > 59) {
            ctx->r[2] = error; return;
        }
        zone = static_cast<int32_t>(zh * 60 + zm) * (negative ? -1 : 1);
    }
    if (pos != input.size() || input.size() >= 128 || y < 1 || y > 9999 || m < 1 || m > 12 ||
        d < 1 || d > static_cast<unsigned>(days_in_month(y, m)) || h > 23 || min > 59 || sec > 59) {
        ctx->r[2] = error; return;
    }
    const uint64_t seconds = static_cast<uint64_t>(ymd_to_days(y, m, d)) * 86400 + h * 3600 + min * 60 + sec;
    const uint64_t local_tick = seconds * kTicksPerSec + fraction;
    uint64_t tick;
    RtcDateTime check;
    if (!offset_tick(local_tick, -zone, tick) || !tick_to_date(tick, check)) { ctx->r[2] = error; return; }
    write_u64(ctx->mem, ctx->r[4], tick);
    ctx->r[2] = 0;
}
/// The time as a server told it. Nothing here asks one, and uOFW (rtc.c) has this for a PSP that has not either.
void sceRtcGetCurrentNetworkTick(CpuContext* ctx) {
    constexpr uint32_t kNotPermitted = 0x80010001u;
    write_u64(ctx->mem, ctx->r[4], 0);
    ctx->r[2] = kNotPermitted;
}
const auto rtc_start = std::chrono::steady_clock::now();
void sceRtcGetAccumulativeTime(CpuContext* ctx) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - rtc_start).count();
    const auto ticks = static_cast<uint64_t>(elapsed + host_clock_ahead_us());
    ctx->r[2] = static_cast<uint32_t>(ticks);
    ctx->r[3] = static_cast<uint32_t>(ticks >> 32);
}
void sceRtcGetLastAdjustedTime(CpuContext* ctx) {
    write_u64(ctx->mem, ctx->r[4], g_last_adjusted);
    ctx->r[2] = 0;
}
void sceRtcGetLastReincarnatedTime(CpuContext* ctx) {
    write_u64(ctx->mem, ctx->r[4], kLastReincarnated);
    ctx->r[2] = 0;
}
void sceRtcGetAlarmTick(CpuContext* ctx) {
    constexpr uint32_t kInvalidPointer = 0x80000103u;
    if (ctx->r[4] == 0) { ctx->r[2] = kInvalidPointer; return; }
    write_u64(ctx->mem, ctx->r[4], g_alarm_tick);
    ctx->r[2] = 0;
}
/// Without a time there is no alarm any more (uOFW, rtc.c).
void sceRtcSetAlarmTick(CpuContext* ctx) {
    g_alarm_tick = read_u64(ctx->mem, ctx->r[4]);
    ctx->r[2] = 0;
}
void sceRtcIsAlarmed(CpuContext* ctx) { ctx->r[2] = g_alarm_tick != 0 && current_tick() >= g_alarm_tick; }

} // namespace

void register_sce_rtc(nid::NidRegistry& reg) {
    load_clock();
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
    reg.register_by_name("sceRtc_driver", "sceRtcGetTick", &sceRtcGetTick, true);
    reg.register_by_name("sceRtc_driver", "sceRtcConvertLocalTimeToUTC", &sceRtcConvertLocalTimeToUTC, true);
    reg.register_by_name("sceRtc_driver", "sceRtcSetWin32FileTime", &sceRtcSetWin32FileTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcFormatRFC2822LocalTime", &sceRtcFormatRFC2822LocalTime, true);
    reg.register_by_name("sceRtc_driver", "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_handler("sceRtc_driver", 0x9763C138u, "sceRtcSetCurrentTick", &sceRtcSetCurrentTick, true);
    reg.register_handler("sceRtc_driver", 0x929620CEu, "sceRtcSetCurrentTick", &sceRtcSetCurrentTick, true);
    reg.register_handler("sceRtc_driver", 0x759937C5u, "sceRtcSetConf", &sceRtcSetConf, true);
    reg.register_handler("sceRtc_driver", 0xDFF30673u, "sceRtcSetConf", &sceRtcSetConf, true);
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
    // Firmware 6.60 driver exports from the public ARK-4 sceRtc_driver NID table.
    reg.register_handler("sceRtc_driver", 0x281144FEu, "sceRtcCompareTick", &sceRtcCompareTick,
                         true);
    reg.register_handler("sceRtc_driver", 0x3E66CB7Eu, "sceRtcConvertLocalTimeToUTC",
                         &sceRtcConvertLocalTimeToUTC, true);
    reg.register_handler("sceRtc_driver", 0x4E267E02u, "sceRtcConvertUtcToLocalTime",
                         &sceRtcConvertUtcToLocalTime, true);
    reg.register_handler("sceRtc_driver", 0x1A86F5FDu, "sceRtcFormatRFC2822", &sceRtcFormatRFC2822,
                         true);
    reg.register_handler("sceRtc_driver", 0x27FAEC90u, "sceRtcFormatRFC2822LocalTime",
                         &sceRtcFormatRFC2822LocalTime, true);
    reg.register_handler("sceRtc_driver", 0x1FCE9E23u, "sceRtcFormatRFC3339", &sceRtcFormatRFC3339,
                         true);
    reg.register_handler("sceRtc_driver", 0x8DED141Au, "sceRtcFormatRFC3339LocalTime",
                         &sceRtcFormatRFC3339LocalTime, true);
    reg.register_handler("sceRtc_driver", 0x366669D6u, "sceRtcGetAlarmTick", &sceRtcGetAlarmTick,
                         true);
    reg.register_handler("sceRtc_driver", 0x9012B140u, "sceRtcGetCurrentClockLocalTime",
                         &sceRtcGetCurrentClockLocalTime, true);
    reg.register_handler("sceRtc_driver", 0x321A839Au, "sceRtcGetDayOfWeek", &sceRtcGetDayOfWeek,
                         true);
    reg.register_handler("sceRtc_driver", 0x1DAB3CF3u, "sceRtcGetDaysInMonth",
                         &sceRtcGetDaysInMonth, true);
    reg.register_handler("sceRtc_driver", 0xA4A5BF1Bu, "sceRtcGetDosTime", &sceRtcGetDosTime, true);
    reg.register_handler("sceRtc_driver", 0x94225550u, "sceRtcGetTime64_t", &sceRtcGetTime64_t,
                         true);
    reg.register_handler("sceRtc_driver", 0xE86D8FC0u, "sceRtcGetTime_t", &sceRtcGetTime_t, true);
    reg.register_handler("sceRtc_driver", 0xB2B6578Cu, "sceRtcGetWin32FileTime",
                         &sceRtcGetWin32FileTime, true);
    reg.register_handler("sceRtc_driver", 0x00F66D06u, "sceRtcIsLeapYear", &sceRtcIsLeapYear, true);
    reg.register_handler("sceRtc_driver", 0xC3A806EEu, "sceRtcParseDateTime", &sceRtcParseDateTime,
                         true);
    reg.register_handler("sceRtc_driver", 0xBDA60897u, "sceRtcParseRFC3339", &sceRtcParseRFC3339,
                         true);
    reg.register_handler("sceRtc_driver", 0xE09880CFu, "sceRtcSetAlarmTick", &sceRtcSetAlarmTick,
                         true);
    reg.register_handler("sceRtc_driver", 0x74772CCCu, "sceRtcSetDosTime", &sceRtcSetDosTime, true);
    reg.register_handler("sceRtc_driver", 0xCF4E0EE0u, "sceRtcSetTime64_t", &sceRtcSetTime64_t,
                         true);
    reg.register_handler("sceRtc_driver", 0x40B07E72u, "sceRtcSetTime_t", &sceRtcSetTime_t, true);
    reg.register_handler("sceRtc_driver", 0xCEF8FE8Eu, "sceRtcSetWin32FileTime",
                         &sceRtcSetWin32FileTime, true);
    reg.register_handler("sceRtc_driver", 0xCB0538FDu, "sceRtcTickAddDays", &sceRtcTickAddDays,
                         true);
    reg.register_handler("sceRtc_driver", 0x8413CADCu, "sceRtcTickAddHours", &sceRtcTickAddHours,
                         true);
    reg.register_handler("sceRtc_driver", 0xB84AC7D7u, "sceRtcTickAddMicroseconds",
                         &sceRtcTickAddMicroseconds, true);
    reg.register_handler("sceRtc_driver", 0x77138347u, "sceRtcTickAddMinutes",
                         &sceRtcTickAddMinutes, true);
    reg.register_handler("sceRtc_driver", 0xE45726F6u, "sceRtcTickAddMonths", &sceRtcTickAddMonths,
                         true);
    reg.register_handler("sceRtc_driver", 0x80F21937u, "sceRtcTickAddWeeks", &sceRtcTickAddWeeks,
                         true);
    reg.register_handler("sceRtc_driver", 0xAAAE90FFu, "sceRtcTickAddYears", &sceRtcTickAddYears,
                         true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceRtc_driver", 0xC0F36B91u, "sceRtcGetAccumlativeTime",
                         &sceRtcGetAccumulativeTime, true);
    reg.register_handler("sceRtc_driver", 0xBB63A22Du, "sceRtcGetTickResolution",
                         &sceRtcGetTickResolution, true);
    reg.register_handler("sceRtc_driver", 0xC66D9686u, "sceRtcGetTickResolution",
                         &sceRtcGetTickResolution, true);
    reg.register_handler("sceRtc_driver", 0xE7F1DBE3u, "sceRtcGetTickResolution",
                         &sceRtcGetTickResolution, true);
    reg.register_handler("sceRtc_driver", 0x43F38ED8u, "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_handler("sceRtc_driver", 0x99037763u, "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_handler("sceRtc_driver", 0xC3143D3Bu, "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_handler("sceRtc_driver", 0xE7B3ABF4u, "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_handler("sceRtc_driver", 0xF68B186Du, "sceRtcSetTick", &sceRtcSetTick, true);
    reg.register_handler("sceRtc_driver", 0x89FA4262u, "sceRtcTickAddSeconds",
                         &sceRtcTickAddSeconds, true);
    reg.register_handler("sceRtc_driver", 0xC2C55D5Cu, "sceRtcTickAddSeconds",
                         &sceRtcTickAddSeconds, true);
    reg.register_handler("sceRtc_driver", 0xF6E4C8A6u, "sceRtcTickAddSeconds",
                         &sceRtcTickAddSeconds, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceRtc_driver", "sceRtcCompareTick", &sceRtcCompareTick,
                          {0x25CAA5DFu, 0x3EAE3C38u, 0x5B3066CEu, 0x6948B7FCu, 0x797B5418u,
                           0x9A6967CDu, 0xC5FC536Cu, 0xE2BE9595u});
    reg.register_variants("sceRtc_driver", "sceRtcConvertLocalTimeToUTC",
                          &sceRtcConvertLocalTimeToUTC,
                          {0x0174FDC7u, 0x0AE53A81u, 0x4BCD44C6u, 0x6A41FE5Eu, 0x8A33F7F7u,
                           0x8A66E608u, 0x9FAADB5Au, 0xF7F90654u});
    reg.register_variants("sceRtc_driver", "sceRtcConvertUtcToLocalTime",
                          &sceRtcConvertUtcToLocalTime,
                          {0x2F20DAF0u, 0x490DE552u, 0x7A7FC8DDu, 0x88FB3AB0u, 0xA56EF4FDu,
                           0xB55B2E56u, 0xFA9EA291u, 0xFF530D9Fu});
    reg.register_variants("sceRtc_driver", "sceRtcFormatRFC2822", &sceRtcFormatRFC2822,
                          {0x108E9C68u, 0x1D060B71u, 0x2CF257D1u, 0x572B8CBFu, 0x8DB18FADu,
                           0xA92452C6u, 0xBCB94EAAu, 0xDD31FDAAu});
    reg.register_variants("sceRtc_driver", "sceRtcFormatRFC2822LocalTime",
                          &sceRtcFormatRFC2822LocalTime,
                          {0x0D89B645u, 0x159A037Cu, 0x23A51249u, 0xB1E3C114u, 0xEEA04107u,
                           0xEF224AB2u, 0xF3DCF13Eu, 0xF96624B7u});
    reg.register_variants("sceRtc_driver", "sceRtcFormatRFC3339", &sceRtcFormatRFC3339,
                          {0x05487F6Au, 0x0F820408u, 0x2E770A29u, 0x3C820CE0u, 0x4EAAC4C4u,
                           0x8FFE941Cu, 0x9C4D880Eu, 0xCE045F01u});
    reg.register_variants("sceRtc_driver", "sceRtcFormatRFC3339LocalTime",
                          &sceRtcFormatRFC3339LocalTime,
                          {0x1F0BED41u, 0x5D6735B0u, 0x5F93BBF1u, 0x760AB616u, 0xC1065387u,
                           0xC653F46Fu, 0xF53A4626u, 0xFDF94ECEu});
    reg.register_variants("sceRtc_driver", "sceRtcGetAlarmTick", &sceRtcGetAlarmTick,
                          {0x19C3C426u, 0x63B7E163u, 0x642544CDu, 0x72C7578Fu, 0x81931136u,
                           0xBDC6FCC7u, 0xE225354Du, 0xF6A4E9F4u});
    reg.register_variants("sceRtc_driver", "sceRtcGetCurrentClockLocalTime",
                          &sceRtcGetCurrentClockLocalTime,
                          {0x0287B1C2u, 0x1CAC7E9Cu, 0x1D90BCF2u, 0x64D8AD31u, 0x6A06446Au,
                           0x8ED5F3B4u, 0xA0B3BF0Fu, 0xA19F9CEBu});
    reg.register_variants("sceRtc_driver", "sceRtcGetDayOfWeek", &sceRtcGetDayOfWeek,
                          {0x1D887B2Eu, 0x27C1B679u, 0x5B318E25u, 0x6D7CEA71u, 0x6F2FC44Bu,
                           0xA7716919u, 0xDD5E471Au, 0xE9BA8E5Du});
    reg.register_variants("sceRtc_driver", "sceRtcGetDaysInMonth", &sceRtcGetDaysInMonth,
                          {0x47E66184u, 0x4F7AD54Du, 0x5D6ECA22u, 0x8859D3BFu, 0x94CBD13Au,
                           0xA99453A4u, 0xBA49B6F7u, 0xD51B02B1u});
    reg.register_variants("sceRtc_driver", "sceRtcGetDosTime", &sceRtcGetDosTime,
                          {0x0AC64851u, 0x3C2F31B4u, 0xB87DA667u, 0xBAB904EBu, 0xD42E555Fu,
                           0xDA941BC2u, 0xE9B6C08Au, 0xF66CAAF1u});
    reg.register_variants("sceRtc_driver", "sceRtcGetTime64_t", &sceRtcGetTime64_t,
                          {0x0C8E0D5Cu, 0x37E3B6F0u, 0x4F9F0E2Cu, 0x53B45DE9u, 0xCB65A3F2u,
                           0xCC4BBE7Eu, 0xD5D76B55u, 0xFF99CCA9u});
    reg.register_variants("sceRtc_driver", "sceRtcGetTime_t", &sceRtcGetTime_t,
                          {0x196F58A5u, 0x5DDA96C2u, 0x6EF9F2EEu, 0x75256EC9u, 0x7B463901u,
                           0x812DDBDBu, 0x9A57351Bu, 0xD2CCB1A6u});
    reg.register_variants("sceRtc_driver", "sceRtcGetWin32FileTime", &sceRtcGetWin32FileTime,
                          {0x120ED794u, 0x1E47B825u, 0x7A669963u, 0x84DF2A56u, 0x9C7EC49Fu,
                           0x9D2687CAu, 0xA6638C1Cu, 0xD614AAA9u});
    reg.register_variants("sceRtc_driver", "sceRtcIsLeapYear", &sceRtcIsLeapYear,
                          {0x0C533352u, 0x2510903Au, 0x263967E8u, 0x2894B167u, 0x62AEA063u,
                           0xC42D8FD5u, 0xDD5C39CDu, 0xF9AA5B68u});
    reg.register_variants("sceRtc_driver", "sceRtcParseDateTime", &sceRtcParseDateTime,
                          {0x2A7A5D67u, 0x63736127u, 0x8A4D4358u, 0xC1645DA8u, 0xEE42E500u,
                           0xF25CC10Eu, 0xFAF3E79Bu, 0xFC555073u});
    reg.register_variants("sceRtc_driver", "sceRtcParseRFC3339", &sceRtcParseRFC3339,
                          {0x0B1F9034u, 0x87EA3D9Fu, 0x8806828Du, 0x9BAD7278u, 0xAE7F75D9u,
                           0xCD834C32u, 0xD5FBF00Du, 0xDDC10EEEu});
    reg.register_variants("sceRtc_driver", "sceRtcSetAlarmTick", &sceRtcSetAlarmTick,
                          {0x2E422A2Bu, 0x329E8E3Au, 0x54B9C589u, 0x55AC1C23u, 0x68AED59Au,
                           0x827BCB3Fu, 0xADAF231Fu, 0xF15D5D7Bu});
    reg.register_variants("sceRtc_driver", "sceRtcSetDosTime", &sceRtcSetDosTime,
                          {0x3A78AD91u, 0x3B3FE75Fu, 0x6ADD70FAu, 0x7F493A10u, 0x91476E3Bu,
                           0xB9B1CD57u, 0xC34F73EBu, 0xFB0E4338u});
    reg.register_variants("sceRtc_driver", "sceRtcSetTime64_t", &sceRtcSetTime64_t,
                          {0x21A0B885u, 0x47F08611u, 0x5D7B2149u, 0x6B429FFEu, 0x7E24808Au,
                           0xCD653A7Eu, 0xDACE3710u, 0xEFD97708u});
    reg.register_variants("sceRtc_driver", "sceRtcSetTime_t", &sceRtcSetTime_t,
                          {0x3993DD42u, 0x4A317519u, 0x6D49A806u, 0x6DCAE0BBu, 0xBAB72CFBu,
                           0xC9CEAB40u, 0xD8E28405u, 0xDABA123Cu});
    reg.register_variants("sceRtc_driver", "sceRtcSetWin32FileTime", &sceRtcSetWin32FileTime,
                          {0x260B364Eu, 0x36CB9E04u, 0x4CB97800u, 0x768FFF12u, 0x76C3D1EBu,
                           0xCF20212Eu, 0xE8E3D9CBu, 0xF188632Du});
    reg.register_variants("sceRtc_driver", "sceRtcTickAddDays", &sceRtcTickAddDays,
                          {0x12096792u, 0x258213AFu, 0x405A9884u, 0x8A4BBB76u, 0x8AD3AF35u,
                           0x9A837A89u, 0xC39EC1C2u, 0xC5189980u});
    reg.register_variants("sceRtc_driver", "sceRtcTickAddHours", &sceRtcTickAddHours,
                          {0x3D9A259Au, 0x63EF93F0u, 0x994BA17Eu, 0xBCB7EFBCu, 0xC70202E7u,
                           0xCB653139u, 0xCC5C2591u, 0xE709472Du});
    reg.register_variants("sceRtc_driver", "sceRtcTickAddMicroseconds", &sceRtcTickAddMicroseconds,
                          {0x12265180u, 0x3BFB5E74u, 0x5EF1D882u, 0x7DDFB70Bu, 0x8807D616u,
                           0x8CC6D696u, 0xCF363677u, 0xD84DFE1Eu});
    reg.register_variants("sceRtc_driver", "sceRtcTickAddMinutes", &sceRtcTickAddMinutes,
                          {0x13C610F3u, 0x4A2C0756u, 0x7E8BDD07u, 0x8606E5FFu, 0xC59704E1u,
                           0xE1673802u, 0xEDB9EDB9u, 0xF9A8725Bu});
    reg.register_variants("sceRtc_driver", "sceRtcTickAddMonths", &sceRtcTickAddMonths,
                          {0x2D18D771u, 0x383685EAu, 0x823BB89Du, 0x8C581F45u, 0xA472944Cu,
                           0xCE348915u, 0xDC2DCB22u, 0xEB013962u});
    reg.register_variants("sceRtc_driver", "sceRtcTickAddWeeks", &sceRtcTickAddWeeks,
                          {0x0614158Cu, 0x0C47B23Cu, 0x0E4E3341u, 0x48B6C879u, 0x93B110F2u,
                           0x9DEEFED2u, 0xC4A12BFCu, 0xE3DE227Au});
    reg.register_variants("sceRtc_driver", "sceRtcTickAddYears", &sceRtcTickAddYears,
                          {0x35421509u, 0x3A98F8B0u, 0x5BB54061u, 0x65A9E87Au, 0x76C60BEBu,
                           0x9FE36EB7u, 0xC094DCE7u, 0xE25D31B3u});
}

} // namespace anypsp::prx
