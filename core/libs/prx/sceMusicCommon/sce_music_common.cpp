#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

namespace anypsp::prx {
namespace {

constexpr uint32_t kInvalidAddress = 0x800200D3u;

// The PSP names in PSPLibDoc encode the C++ parameter types. This models
// the logical values of the accessors, without constructing a PAF widget.
bool valid_object(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) return false;
    try {
        ctx->mem->host_ptr(ctx->r[4], 1);
        return true;
    } catch (const MemoryAccessError&) {
        return false;
    }
}

uint32_t object_key(CpuContext* ctx) { return GuestMemory::mask_addr(ctx->r[4]); }

void set_time(CpuContext* ctx) {
    if (!valid_object(ctx)) { ctx->r[2] = kInvalidAddress; return; }
    auto& state = ctx->mem->music_alarm_times()[object_key(ctx)];
    state.hour = static_cast<uint16_t>(ctx->r[5]);
    state.minute = static_cast<uint16_t>(ctx->r[6]);
    ctx->r[2] = 0;
}

void get_time(CpuContext* ctx) {
    if (!valid_object(ctx) || !ctx->r[5] || !ctx->r[6] || ((ctx->r[5] | ctx->r[6]) & 1u)) {
        ctx->r[2] = kInvalidAddress; return;
    }
    try {
        // Check both outputs before writing either one.
        ctx->mem->host_ptr(ctx->r[5], 2);
        ctx->mem->host_ptr(ctx->r[6], 2);
        const auto& state = ctx->mem->music_alarm_times()[object_key(ctx)];
        ctx->mem->write_u16(ctx->r[5], state.hour);
        ctx->mem->write_u16(ctx->r[6], state.minute);
        ctx->r[2] = 0;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = kInvalidAddress;
    }
}

void set_on_off(CpuContext* ctx) {
    if (!valid_object(ctx)) { ctx->r[2] = kInvalidAddress; return; }
    ctx->mem->music_alarm_times()[object_key(ctx)].enabled = (ctx->r[5] & 0xFFu) != 0;
    ctx->r[2] = 0;
}

void get_on_off(CpuContext* ctx) {
    if (!valid_object(ctx) || !ctx->r[5]) { ctx->r[2] = kInvalidAddress; return; }
    try {
        ctx->mem->host_ptr(ctx->r[5], 1);
        const auto& state = ctx->mem->music_alarm_times()[object_key(ctx)];
        ctx->mem->write_u8(ctx->r[5], state.enabled ? 1u : 0u);
        ctx->r[2] = 0;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = kInvalidAddress;
    }
}

} // namespace

void register_music_common_alarm_accessors(nid::NidRegistry& reg) {
    reg.register_handler("music_common", 0x3C362698u, "_ZN3paf14MusicAlarmTime8SetOnOffEb", &set_on_off, true);
    reg.register_handler("music_common", 0x61BDC636u, "_ZN3paf14MusicAlarmTime7GetTimeERtS1_", &get_time, true);
    reg.register_handler("music_common", 0x923A75FFu, "_ZN3paf14MusicAlarmTime8GetOnOffERb", &get_on_off, true);
    reg.register_handler("music_common", 0xC98344EEu, "_ZN3paf14MusicAlarmTime7SetTimeEtt", &set_time, true);
}

} // namespace anypsp::prx
