#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <limits>
#include <vector>

#define SFMT_MEXP 19937
#include "SFMT.h"
#if defined(_MSC_VER) && defined(inline)
#undef inline
#endif

namespace anypsp::prx {
namespace {

// Use the reference SFMT state order: 624 words followed by the word index.
// The PSP's exact context layout still needs confirmation against hardware.
constexpr uint32_t kWords = SFMT_N32;
constexpr uint32_t kIndexOffset = kWords * 4;
constexpr size_t kContextSize = kIndexOffset + 4;
constexpr uint32_t kBadAddress = 0x8001000eu;
constexpr uint32_t kBadState = 0x80010016u;

bool valid_range(GuestMemory* mem, uint32_t addr, uint64_t size) {
    if (!mem || !addr || size > std::numeric_limits<size_t>::max()) return false;
    try { mem->host_ptr(addr, static_cast<size_t>(size)); return true; }
    catch (const MemoryAccessError&) { return false; }
}

void load_state(GuestMemory* mem, uint32_t addr, sfmt_t& state) {
    for (uint32_t i = 0; i < kWords; ++i)
        state.state[i / 4].u[i % 4] = mem->read_u32(addr + i * 4);
    state.idx = static_cast<int>(mem->read_u32(addr + kIndexOffset));
}

void store_state(GuestMemory* mem, uint32_t addr, const sfmt_t& state) {
    for (uint32_t i = 0; i < kWords; ++i)
        mem->write_u32(addr + i * 4, state.state[i / 4].u[i % 4]);
    mem->write_u32(addr + kIndexOffset, static_cast<uint32_t>(state.idx));
}

bool valid_context(CpuContext* ctx) {
    if (valid_range(ctx->mem, ctx->r[4], kContextSize)) return true;
    ctx->r[2] = kBadAddress;
    return false;
}

void init_seed(CpuContext* ctx) {
    if (!valid_context(ctx)) return;
    sfmt_t state{};
    sfmt_init_gen_rand(&state, ctx->r[5]);
    store_state(ctx->mem, ctx->r[4], state);
    ctx->r[2] = 0;
}

void init_array(CpuContext* ctx) {
    if (!valid_context(ctx)) return;
    const uint32_t length = ctx->r[6];
    if (length >= static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        (length && !valid_range(ctx->mem, ctx->r[5], uint64_t{length} * 4))) {
        ctx->r[2] = kBadAddress;
        return;
    }
    std::vector<uint32_t> keys(length);
    for (uint32_t i = 0; i < length; ++i) keys[i] = ctx->mem->read_u32(ctx->r[5] + i * 4);
    sfmt_t state{};
    sfmt_init_by_array(&state, keys.data(), static_cast<int>(length));
    store_state(ctx->mem, ctx->r[4], state);
    ctx->r[2] = 0;
}

uint32_t next_word(GuestMemory* mem, uint32_t addr, uint32_t index) {
    if (index == kWords) {
        sfmt_t state{};
        load_state(mem, addr, state);
        sfmt_gen_rand_all(&state);
        state.idx = 0;
        store_state(mem, addr, state);
        index = 0;
    }
    const uint32_t value = mem->read_u32(addr + index * 4);
    mem->write_u32(addr + kIndexOffset, index + 1);
    return value;
}

void next32(CpuContext* ctx) {
    if (!valid_context(ctx)) return;
    const uint32_t index = ctx->mem->read_u32(ctx->r[4] + kIndexOffset);
    if (index > kWords) { ctx->r[2] = kBadState; return; }
    ctx->r[2] = next_word(ctx->mem, ctx->r[4], index);
}

void next64(CpuContext* ctx) {
    ctx->r[3] = 0;
    if (!valid_context(ctx)) return;
    const uint32_t addr = ctx->r[4];
    const uint32_t index = ctx->mem->read_u32(addr + kIndexOffset);
    // The reference generator requires an even index for 64-bit draws.
    if (index > kWords || (index & 1u)) { ctx->r[2] = kBadState; return; }
    ctx->r[2] = next_word(ctx->mem, addr, index);
    ctx->r[3] = next_word(ctx->mem, addr, ctx->mem->read_u32(addr + kIndexOffset));
}

void fill_array(CpuContext* ctx, bool wide) {
    if (!valid_context(ctx)) return;
    const uint32_t count = ctx->r[6];
    const uint32_t min_count = wide ? kWords / 2 : kWords;
    if (count < min_count || count % (wide ? 2u : 4u) ||
        uint64_t{count} * (wide ? 8u : 4u) > std::numeric_limits<uint32_t>::max()) {
        ctx->r[2] = kBadState;
        return;
    }
    if (!valid_range(ctx->mem, ctx->r[5], uint64_t{count} * (wide ? 8u : 4u))) {
        ctx->r[2] = kBadAddress;
        return;
    }
    if (ctx->mem->read_u32(ctx->r[4] + kIndexOffset) != kWords) {
        ctx->r[2] = kBadState;
        return;
    }
    sfmt_t state{};
    load_state(ctx->mem, ctx->r[4], state);
    const uint32_t words = count * (wide ? 2u : 1u);
    std::vector<w128_t> output(words / 4);
    if (wide) sfmt_fill_array64(&state, reinterpret_cast<uint64_t*>(output.data()), static_cast<int>(count));
    else sfmt_fill_array32(&state, &output[0].u[0], static_cast<int>(count));
    for (uint32_t i = 0; i < words; ++i)
        ctx->mem->write_u32(ctx->r[5] + i * 4, output[i / 4].u[i % 4]);
    store_state(ctx->mem, ctx->r[4], state);
    ctx->r[2] = 0;
}

void fill32(CpuContext* ctx) { fill_array(ctx, false); }
void fill64(CpuContext* ctx) { fill_array(ctx, true); }

} // namespace

void register_sce_sfmt(nid::NidRegistry& reg) {
    reg.register_by_name("sceSfmt19937", "sceSfmt19937InitGenRand", &init_seed, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937InitByArray", &init_array, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937GenRand32", &next32, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937GenRand64", &next64, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937FillArray32", &fill32, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937FillArray64", &fill64, true);
}

} // namespace anypsp::prx
