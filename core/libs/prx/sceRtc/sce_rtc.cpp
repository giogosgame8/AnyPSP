#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <chrono>
#include <ctime>

namespace anypsp::prx {
namespace {

void sceRtcGetTickResolution(CpuContext* ctx) {
    ctx->r[2] = 1000000u; // 1 MHz (microseconds)
}

void sceRtcGetCurrentTick(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const uint64_t ticks = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now).count());
        ctx->mem->write_u32(ctx->r[4] + 0, static_cast<uint32_t>(ticks & 0xFFFFFFFFu));
        ctx->mem->write_u32(ctx->r[4] + 4, static_cast<uint32_t>((ticks >> 32) & 0xFFFFFFFFu));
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
        const uint32_t p = ctx->r[4];
        ctx->mem->write_u16(p + 0, static_cast<uint16_t>(local.tm_year + 1900));
        ctx->mem->write_u16(p + 2, static_cast<uint16_t>(local.tm_mon + 1));
        ctx->mem->write_u16(p + 4, static_cast<uint16_t>(local.tm_mday));
        ctx->mem->write_u16(p + 6, static_cast<uint16_t>(local.tm_hour));
        ctx->mem->write_u16(p + 8, static_cast<uint16_t>(local.tm_min));
        ctx->mem->write_u16(p + 10, static_cast<uint16_t>(local.tm_sec));
        ctx->mem->write_u32(p + 12, 0);
    }
    ctx->r[2] = 0;
}

} // namespace

void register_sce_rtc(nid::NidRegistry& reg) {
    reg.register_by_name("sceRtc", "sceRtcGetTickResolution", &sceRtcGetTickResolution, true);
    reg.register_by_name("sceRtc", "sceRtcGetCurrentTick", &sceRtcGetCurrentTick, true);
    reg.register_by_name("sceRtc", "sceRtcGetCurrentClockLocalTime", &sceRtcGetCurrentClockLocalTime, true);
}

} // namespace anypsp::prx
