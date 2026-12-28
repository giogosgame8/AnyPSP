// sceAac: plays AAC files with ADTS headers that the program loads piece by piece into a buffer.
// It works like sceMp3, but no recordings from hardware exist for it: buffer handling and error
// codes are those of sceMp3 with the library's own number.
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceMp3/input_stream.hpp"
#include "media/decoders.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kBadHandle = 0x80691001u, kBadAddress = 0x80691002u, kBadParameter = 0x80691003u;
constexpr uint32_t kNoStream = 0x80691102u, kNoFreeHandle = 0x80691201u;

constexpr uint32_t kReservedBytes = 1600; // at the start of the input buffer
constexpr uint32_t kSmallestBuffer = 8192, kFrameSamples = 1024;
constexpr uint32_t kLongestFrame = 8191, kHeaderBytes = 7;
constexpr uint64_t kSetupMicroseconds = 200, kDecodeMicroseconds = 1500;
constexpr size_t kMaxHandles = 2;

struct Handle : InputStream {
    uint32_t pcm = 0, pcm_bytes = 0;
    bool second_pcm_half = false;
    uint32_t sample_rate = 0;
    int32_t loops = -1;
    uint32_t samples = 0;
    std::unique_ptr<media::AacDecoder> decoder;

    void restart() {
        jump(0);
        samples = 0;
        decoder = std::make_unique<media::AacDecoder>(sample_rate, 2, true);
    }
};

bool g_resource = false;
std::array<std::unique_ptr<Handle>, kMaxHandles> g_handles;

bool valid(GuestMemory* mem, uint32_t address, size_t size) {
    if (!mem || address == 0) return false;
    try {
        mem->host_ptr(address, size);
        return true;
    } catch (const MemoryAccessError&) {
        return false;
    }
}
void put(CpuContext* ctx, uint32_t address, uint32_t value) {
    if (valid(ctx->mem, address, 4)) ctx->mem->write_u32(address, value);
}
void finish(CpuContext* ctx, uint32_t result, uint64_t microseconds = kSetupMicroseconds) {
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, microseconds);
    ctx->r[2] = result;
}

/// The handle in $a0, or null with the error in $v0.
Handle* find(CpuContext* ctx) {
    ctx->r[2] = kBadHandle;
    if (ctx->r[4] >= g_handles.size()) return nullptr;
    auto& handle = g_handles[ctx->r[4]];
    if (handle && handle->owner != ctx->mem) handle.reset();
    ctx->r[2] = handle ? 0 : kNoStream;
    return handle.get();
}

void sceAacInitResource(CpuContext* ctx) {
    g_resource = true;
    finish(ctx, 0);
}
void sceAacTermResource(CpuContext* ctx) {
    g_resource = false;
    g_handles = {};
    finish(ctx, 0);
}

/// ({start, end (64 bits each), input, its size, output, its size, sample rate, 0})
void sceAacInit(CpuContext* ctx) {
    const uint32_t data = ctx->r[4];
    ctx->r[2] = kBadAddress;
    if (!valid(ctx->mem, data, 40)) return;
    const auto field = [&](uint32_t offset) { return ctx->mem->read_u32(data + offset); };
    const auto long_field = [&](uint32_t offset) {
        return static_cast<int64_t>(uint64_t{field(offset)} | uint64_t{field(offset + 4)} << 32);
    };
    auto handle = std::make_unique<Handle>();
    handle->owner = ctx->mem;
    handle->start = long_field(0);
    handle->end = long_field(8);
    const uint32_t input = field(16), input_bytes = field(20);
    handle->pcm = field(24);
    handle->pcm_bytes = field(28);
    handle->sample_rate = field(32);
    if (!valid(ctx->mem, input, input_bytes) || !valid(ctx->mem, handle->pcm, handle->pcm_bytes)) return;
    ctx->r[2] = kBadParameter;
    constexpr std::array<uint32_t, 4> kRates{24000, 32000, 44100, 48000};
    if (handle->start < 0 || handle->start >= handle->end || input_bytes < kSmallestBuffer ||
        handle->pcm_bytes < kSmallestBuffer ||
        std::find(kRates.begin(), kRates.end(), handle->sample_rate) == kRates.end()) {
        return;
    }
    handle->input = input + kReservedBytes;
    handle->half = (input_bytes - kReservedBytes) / 2;
    handle->restart();
    for (uint32_t id = 0; g_resource && id < g_handles.size(); ++id) {
        if (g_handles[id] && g_handles[id]->owner == ctx->mem) continue;
        g_handles[id] = std::move(handle);
        finish(ctx, id);
        return;
    }
    ctx->r[2] = kNoFreeHandle;
}
void sceAacExit(CpuContext* ctx) {
    if (find(ctx)) g_handles[ctx->r[4]].reset();
}

void sceAacGetInfoToAddStreamData(CpuContext* ctx) {
    const Handle* const handle = find(ctx);
    if (!handle) return;
    const auto part = handle->free_part();
    put(ctx, ctx->r[5], part.address);
    put(ctx, ctx->r[6], part.bytes);
    put(ctx, ctx->r[7], part.position);
}
void sceAacNotifyAddStreamData(CpuContext* ctx) {
    if (Handle* const handle = find(ctx)) handle->written += static_cast<int32_t>(ctx->r[5]);
}
void sceAacCheckStreamDataNeeded(CpuContext* ctx) {
    if (const Handle* const handle = find(ctx)) ctx->r[2] = handle->needs_data() ? 1 : 0;
}

/// Moves to the next frame and returns it. Empty when it is not completely there.
std::vector<uint8_t> next_frame(Handle& handle) {
    std::vector<uint8_t> data = handle.peek(kLongestFrame + kHeaderBytes);
    for (size_t at = 0; at + kHeaderBytes <= data.size(); ++at) {
        if (data[at] != 0xFF || (data[at + 1] & 0xF6) != 0xF0) continue;
        const size_t bytes = size_t{data[at + 3] & 3u} << 11 | size_t{data[at + 4]} << 3 | data[at + 5] >> 5;
        if (bytes <= kHeaderBytes) continue;
        handle.consumed += static_cast<int64_t>(at);
        if (at + bytes > data.size()) return {};
        return {data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + bytes)};
    }
    if (data.size() >= kHeaderBytes) handle.consumed += static_cast<int64_t>(data.size() - kHeaderBytes + 1);
    return {};
}

void sceAacDecode(CpuContext* ctx) {
    Handle* const handle = find(ctx);
    if (!handle) return;
    const uint32_t output = handle->pcm + (handle->second_pcm_half ? handle->pcm_bytes / 2 : 0);
    put(ctx, ctx->r[5], output);
    auto frame = next_frame(*handle);
    if (frame.empty() && handle->all_loaded()) {
        // The end: the stream starts again, unless that was the last time.
        handle->consumed += std::max<int64_t>(handle->available(), 0);
        if (handle->loops != 0) {
            if (handle->loops > 0) --handle->loops;
            handle->restart();
        }
    }
    if (frame.empty()) {
        finish(ctx, 0);
        return;
    }
    std::vector<int16_t> samples;
    // A damaged frame stays silent.
    if (!handle->decoder->decode(frame, samples)) samples.assign(kFrameSamples * 2, 0);
    handle->consumed += static_cast<int64_t>(frame.size());
    samples.resize(std::min<size_t>(samples.size(), handle->pcm_bytes / 4)); // half of the buffer
    ctx->mem->write_block(output, samples.data(), samples.size() * 2);
    handle->second_pcm_half = !handle->second_pcm_half;
    handle->samples += static_cast<uint32_t>(samples.size() / 2);
    finish(ctx, static_cast<uint32_t>(samples.size() * 2), kDecodeMicroseconds);
}

void sceAacResetPlayPosition(CpuContext* ctx) {
    if (Handle* const handle = find(ctx)) handle->restart();
}
void sceAacSetLoopNum(CpuContext* ctx) {
    if (Handle* const handle = find(ctx)) handle->loops = std::max(static_cast<int32_t>(ctx->r[5]), -1);
}
void sceAacGetLoopNum(CpuContext* ctx) {
    if (const Handle* const handle = find(ctx)) ctx->r[2] = static_cast<uint32_t>(handle->loops);
}
void sceAacGetSumDecodedSample(CpuContext* ctx) {
    if (const Handle* const handle = find(ctx)) ctx->r[2] = handle->samples;
}
void sceAacGetMaxOutputSample(CpuContext* ctx) {
    if (find(ctx)) ctx->r[2] = kFrameSamples;
}

void not_done(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_aac(nid::NidRegistry& reg) {
    g_handles = {};
    g_resource = false;
    reg.register_by_name("sceAac", "sceAacInitResource", &sceAacInitResource, true);
    reg.register_by_name("sceAac", "sceAacTermResource", &sceAacTermResource, true);
    reg.register_by_name("sceAac", "sceAacInit", &sceAacInit, true);
    reg.register_by_name("sceAac", "sceAacExit", &sceAacExit, true);
    reg.register_by_name("sceAac", "sceAacDecode", &sceAacDecode, true);
    reg.register_by_name("sceAac", "sceAacCheckStreamDataNeeded", &sceAacCheckStreamDataNeeded, true);
    reg.register_by_name("sceAac", "sceAacGetInfoToAddStreamData", &sceAacGetInfoToAddStreamData, true);
    reg.register_by_name("sceAac", "sceAacNotifyAddStreamData", &sceAacNotifyAddStreamData, true);
    reg.register_by_name("sceAac", "sceAacResetPlayPosition", &sceAacResetPlayPosition, true);
    reg.register_by_name("sceAac", "sceAacGetLoopNum", &sceAacGetLoopNum, true);
    reg.register_by_name("sceAac", "sceAacSetLoopNum", &sceAacSetLoopNum, true);
    reg.register_by_name("sceAac", "sceAacGetSumDecodedSample", &sceAacGetSumDecodedSample, true);
    reg.register_by_name("sceAac", "sceAacGetMaxOutputSample", &sceAacGetMaxOutputSample, true);
    // Not done yet: they return 0 and do nothing, so that programs can go on.
    reg.register_by_name("sceAac", "sceAacLowLevelInit", &not_done, true);
    reg.register_by_name("sceAac", "sceAacLowLevelDecode", &not_done, true);
}

} // namespace anypsp::prx
