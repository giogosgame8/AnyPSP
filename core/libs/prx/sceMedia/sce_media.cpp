#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAudio/sce_audio.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

bool g_mpeg_initialized = false;
int32_t g_next_atrac_id = 0;

struct AtracHandle {
    bool active = false;
    uint32_t buf_addr = 0;
    uint32_t buf_size = 0;
    uint32_t read_size = 0;
    uint32_t channels = 2;
    uint32_t sample_rate = 44100;
    uint32_t bitrate = 128;
    uint32_t max_sample = 2048;
    uint32_t total_samples = 2048;
    uint32_t current_sample = 0;
    int32_t loop_num = 0;
    uint32_t second_buf_addr = 0;
    uint32_t second_buf_size = 0;
};

std::unordered_map<int32_t, AtracHandle> g_atrac_handles;
constexpr uint32_t kAtracErrBadId = 0x80630005u;
constexpr uint32_t kAtracErrAllDataDecoded = 0x80630024u;

inline bool is_valid_guest_ptr(uint32_t addr, uint32_t size = 4u) {
    return addr >= USER_RAM_BASE && size <= USER_RAM_SIZE &&
           (addr - USER_RAM_BASE) <= (USER_RAM_SIZE - size);
}

AtracHandle* get_atrac_handle(int32_t id) {
    auto it = g_atrac_handles.find(id);
    if (it == g_atrac_handles.end() || !it->second.active) {
        return nullptr;
    }
    return &it->second;
}

constexpr uint32_t kMpegInvalid = 0x806101FEu;
constexpr uint32_t kMpegBadVersion = 0x80610002u;
constexpr uint32_t kMpegNoMemory = 0x80610022u;
constexpr uint32_t kMpegNoData = 0x80618001u;
constexpr uint32_t kMpegAvcDecodeFatal = 0x80628002u;
constexpr uint32_t kMpegRequiredMemory = 0x10000u;
constexpr uint32_t kPacketSize = 2048;
constexpr uint32_t kPacketStorage = kPacketSize + 104;
struct MpegContext {
    uint32_t ring = 0;
    uint32_t frame_width = 0;
    uint32_t pixel_mode = 3;
    std::array<bool, 2> avc_buffers{};
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> streams;
};
struct MpegRing {
    uint32_t packets = 0, used = 0, read_pos = 0, write_pos = 0;
    uint32_t data = 0, callback = 0, callback_arg = 0;
};
std::unordered_map<uint32_t, MpegContext> g_mpeg_contexts;
std::unordered_map<uint32_t, MpegRing> g_mpeg_rings;
uint32_t g_next_mpeg_stream = 1;

bool mpeg_range(GuestMemory* mem, uint32_t addr, size_t size) {
    if (!mem || !addr) return false;
    try { (void)mem->host_ptr(addr, size); return true; }
    catch (const MemoryAccessError&) { return false; }
}
MpegContext* mpeg_context(CpuContext* ctx) {
    if (!mpeg_range(ctx->mem, ctx->r[4], 4)) return nullptr;
    const uint32_t handle = ctx->mem->read_u32(ctx->r[4]);
    auto it = g_mpeg_contexts.find(handle);
    return it == g_mpeg_contexts.end() ? nullptr : &it->second;
}
uint32_t read_be32(GuestMemory& mem, uint32_t addr) {
    return (static_cast<uint32_t>(mem.read_u8(addr)) << 24) |
           (static_cast<uint32_t>(mem.read_u8(addr + 1)) << 16) |
           (static_cast<uint32_t>(mem.read_u8(addr + 2)) << 8) | mem.read_u8(addr + 3);
}

void sceMpegInit(CpuContext* ctx) { g_mpeg_initialized = true; ctx->r[2] = 0; }
void sceMpegFinish(CpuContext* ctx) {
    g_mpeg_initialized = false;
    g_mpeg_contexts.clear();
    g_mpeg_rings.clear();
    ctx->r[2] = 0;
}
void sceMpegCreate(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], data = ctx->r[5], size = ctx->r[6], ring = ctx->r[7];
    if (!mpeg_range(ctx->mem, out, 4) || !mpeg_range(ctx->mem, data, kMpegRequiredMemory) ||
        (ring && g_mpeg_rings.find(ring) == g_mpeg_rings.end())) { ctx->r[2] = 0xFFFFFFFFu; return; }
    if (size < kMpegRequiredMemory) { ctx->r[2] = kMpegNoMemory; return; }
    const uint32_t handle = data + 0x30;
    const char signature[] = "LIBMPEG\0" "001";
    ctx->mem->write_block(handle, signature, sizeof(signature));
    ctx->mem->write_u32(handle + 12, 0xFFFFFFFFu);
    ctx->mem->write_u32(handle + 16, ring);
    ctx->mem->write_u32(handle + 20, ring ? g_mpeg_rings.at(ring).data + g_mpeg_rings.at(ring).packets * kPacketSize : 0);
    ctx->mem->write_u32(out, handle);
    if (ring) ctx->mem->write_u32(ring + 40, out);
    MpegContext state;
    state.ring = ring;
    state.frame_width = mpeg_range(ctx->mem, ctx->r[29], 20) ? ctx->mem->read_u32(ctx->r[29] + 16) : 0;
    g_mpeg_contexts[handle] = std::move(state);
    ctx->r[2] = 0;
}
void sceMpegCreateRingbuffer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecode(CpuContext* ctx) {
    // The fourth argument is an output-buffer pointer, not the frame-status pointer.
    // Until a decoder is available, report failure without modifying that buffer.
    if (!mpeg_context(ctx)) { ctx->r[2] = 0xFFFFFFFFu; return; }
    if (mpeg_range(ctx->mem, ctx->r[29], 20)) {
        const uint32_t status = ctx->mem->read_u32(ctx->r[29] + 16);
        if (mpeg_range(ctx->mem, status, 4)) ctx->mem->write_u32(status, 0);
    }
    ctx->r[2] = kMpegAvcDecodeFatal;
}
void sceMpegQueryStreamOffset(CpuContext* ctx) {
    const uint32_t header = ctx->r[5], out = ctx->r[6];
    if (!mpeg_context(ctx) || !mpeg_range(ctx->mem, header, 16) || !mpeg_range(ctx->mem, out, 4)) {
        ctx->r[2] = 0xFFFFFFFFu; return;
    }
    const uint32_t magic = ctx->mem->read_u32(header);
    const uint32_t offset = read_be32(*ctx->mem, header + 8);
    ctx->mem->write_u32(out, 0);
    if (magic != 0x464D5350u) { ctx->r[2] = kMpegInvalid; return; }
    if (ctx->mem->read_u8(header + 4) != '0' || ctx->mem->read_u8(header + 5) != '0' ||
        ctx->mem->read_u8(header + 6) != '1' || ctx->mem->read_u8(header + 7) < '2' ||
        ctx->mem->read_u8(header + 7) > '5') { ctx->r[2] = kMpegBadVersion; return; }
    if (!offset || (offset & 2047u)) { ctx->r[2] = kMpegInvalid; return; }
    ctx->mem->write_u32(out, offset);
    ctx->r[2] = 0;
}
void sceMpegQueryStreamSize(CpuContext* ctx) {
    const uint32_t header = ctx->r[4], out = ctx->r[5];
    if (!mpeg_range(ctx->mem, header, 16) || !mpeg_range(ctx->mem, out, 4)) { ctx->r[2] = 0xFFFFFFFFu; return; }
    const uint32_t magic = ctx->mem->read_u32(header), offset = read_be32(*ctx->mem, header + 8);
    const uint32_t size = read_be32(*ctx->mem, header + 12);
    if (magic != 0x464D5350u || (offset & 2047u)) {
        ctx->mem->write_u32(out, 0); ctx->r[2] = kMpegInvalid; return;
    }
    ctx->mem->write_u32(out, size);
    ctx->r[2] = 0;
}
void sceMpegQueryMemSize(CpuContext* ctx) { ctx->r[2] = kMpegRequiredMemory; }
void sceMpegDelete(CpuContext* ctx) {
    auto* state = mpeg_context(ctx);
    if (!state) { ctx->r[2] = 0xFFFFFFFFu; return; }
    if (state->ring && mpeg_range(ctx->mem, state->ring, 44)) ctx->mem->write_u32(state->ring + 40, 0);
    g_mpeg_contexts.erase(ctx->mem->read_u32(ctx->r[4]));
    ctx->mem->write_u32(ctx->r[4], 0);
    ctx->r[2] = 0;
}
void sceMpegRegistStream(CpuContext* ctx) {
    auto* state = mpeg_context(ctx);
    if (!state) { ctx->r[2] = 0; return; }
    const uint32_t id = g_next_mpeg_stream++;
    state->streams[id] = {ctx->r[5], ctx->r[6]};
    ctx->r[2] = id;
}
void sceMpegUnRegistStream(CpuContext* ctx) {
    auto* state = mpeg_context(ctx);
    if (!state || !state->streams.erase(ctx->r[5])) { ctx->r[2] = 0xFFFFFFFFu; return; }
    ctx->r[2] = 0;
}
void sceMpegMallocAvcEsBuf(CpuContext* ctx) {
    auto* state = mpeg_context(ctx);
    if (!state) { ctx->r[2] = 0; return; }
    for (size_t i = 0; i < state->avc_buffers.size(); ++i) {
        if (!state->avc_buffers[i]) { state->avc_buffers[i] = true; ctx->r[2] = static_cast<uint32_t>(i + 1); return; }
    }
    ctx->r[2] = 0;
}
void sceMpegFreeAvcEsBuf(CpuContext* ctx) {
    auto* state = mpeg_context(ctx);
    if (!state) { ctx->r[2] = 0xFFFFFFFFu; return; }
    const uint32_t id = ctx->r[5];
    if (!id || id > state->avc_buffers.size()) { ctx->r[2] = kMpegInvalid; return; }
    state->avc_buffers[id - 1] = false;
    ctx->r[2] = 0;
}
void sceMpegQueryAtracEsSize(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegInitAu(CpuContext* ctx) {
    if (!mpeg_context(ctx) || !mpeg_range(ctx->mem, ctx->r[6], 24)) { ctx->r[2] = 0xFFFFFFFFu; return; }
    const uint32_t au = ctx->r[6];
    for (uint32_t i = 0; i < 16; i += 4) ctx->mem->write_u32(au + i, 0xFFFFFFFFu);
    ctx->mem->write_u32(au + 16, ctx->r[5]);
    ctx->mem->write_u32(au + 20, 0);
    ctx->r[2] = 0;
}
void sceMpegGetAvcAu(CpuContext* ctx) { ctx->r[2] = mpeg_context(ctx) ? kMpegNoData : 0xFFFFFFFFu; }
void sceMpegGetAtracAu(CpuContext* ctx) { ctx->r[2] = mpeg_context(ctx) ? kMpegNoData : 0xFFFFFFFFu; }
void sceMpegFlushAllStream(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecodeMode(CpuContext* ctx) {
    auto* state = mpeg_context(ctx);
    if (!state || !mpeg_range(ctx->mem, ctx->r[5], 8)) { ctx->r[2] = kMpegInvalid; return; }
    const uint32_t mode = ctx->mem->read_u32(ctx->r[5] + 4);
    if (mode > 3) { ctx->r[2] = kMpegInvalid; return; }
    state->pixel_mode = mode;
    ctx->r[2] = 0;
}
void sceMpegAvcDecodeStop(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAtracDecode(CpuContext* ctx) { ctx->r[2] = mpeg_context(ctx) ? kMpegNoData : 0xFFFFFFFFu; }
void sceMpegRingbufferQueryMemSize(CpuContext* ctx) {
    const uint32_t packets = ctx->r[4];
    ctx->r[2] = packets > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) / kPacketStorage
        ? kMpegInvalid : packets * kPacketStorage;
}
void sceMpegRingbufferConstruct(CpuContext* ctx) {
    const uint32_t addr = ctx->r[4], packets = ctx->r[5], data = ctx->r[6], size = ctx->r[7];
    if (!mpeg_range(ctx->mem, addr, 44) || !mpeg_range(ctx->mem, ctx->r[29], 24)) {
        ctx->r[2] = 0xFFFFFFFFu; return;
    }
    if (!packets || packets > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) / kPacketStorage ||
        size < packets * kPacketStorage || !mpeg_range(ctx->mem, data, size)) {
        ctx->r[2] = kMpegNoMemory; return;
    }
    const uint32_t cb = ctx->mem->read_u32(ctx->r[29] + 16);
    const uint32_t arg = ctx->mem->read_u32(ctx->r[29] + 20);
    MpegRing ring;
    ring.packets = packets; ring.data = data; ring.callback = cb; ring.callback_arg = arg;
    g_mpeg_rings[addr] = ring;
    for (uint32_t i = 0; i < 44; i += 4) ctx->mem->write_u32(addr + i, 0);
    ctx->mem->write_u32(addr, packets);
    ctx->mem->write_u32(addr + 16, kPacketSize);
    ctx->mem->write_u32(addr + 20, data);
    ctx->mem->write_u32(addr + 24, cb);
    ctx->mem->write_u32(addr + 28, arg);
    ctx->mem->write_u32(addr + 36, data + packets * kPacketSize);
    ctx->r[2] = 0;
}
void sceMpegRingbufferDestruct(CpuContext* ctx) {
    auto it = g_mpeg_rings.find(ctx->r[4]);
    if (it == g_mpeg_rings.end()) { ctx->r[2] = 0xFFFFFFFFu; return; }
    if (mpeg_range(ctx->mem, ctx->r[4], 44)) ctx->mem->write_u32(ctx->r[4] + 40, 0);
    g_mpeg_rings.erase(it);
    ctx->r[2] = 0;
}
void sceMpegRingbufferAvailableSize(CpuContext* ctx) {
    auto it = g_mpeg_rings.find(ctx->r[4]);
    ctx->r[2] = it == g_mpeg_rings.end() ? 0xFFFFFFFFu : it->second.packets - it->second.used;
}
void sceMpegRingbufferPut(CpuContext* ctx) {
    const uint32_t addr = ctx->r[4];
    auto it = g_mpeg_rings.find(addr);
    if (it == g_mpeg_rings.end() || static_cast<int32_t>(ctx->r[5]) < 0 || static_cast<int32_t>(ctx->r[6]) < 0) {
        ctx->r[2] = kMpegInvalid; return;
    }
    uint32_t remaining = std::min({ctx->r[5], ctx->r[6], it->second.packets - it->second.used});
    uint32_t added = 0;
    while (remaining) {
        it = g_mpeg_rings.find(addr);
        if (it == g_mpeg_rings.end()) break;
        const MpegRing ring = it->second;
        if (!ring.callback || !mpeg_range(ctx->mem, ring.callback, 4)) {
            if (!added) { ctx->r[2] = kMpegInvalid; return; }
            break;
        }
        const uint32_t count = std::min(remaining, ring.packets - ring.write_pos);
        CpuContext saved = *ctx;
        ctx->r[4] = ring.data + ring.write_pos * kPacketSize;
        ctx->r[5] = count;
        ctx->r[6] = ring.callback_arg;
        ctx->r[31] = 0;
        try { anypsp::dispatch(ctx, ring.callback); }
        catch (...) { *ctx = std::move(saved); throw; }
        const int32_t result = static_cast<int32_t>(ctx->r[2]);
        const uint64_t instructions = ctx->instructions_executed;
        *ctx = std::move(saved);
        ctx->instructions_executed = instructions;
        if (result < 0) { if (!added) ctx->r[2] = static_cast<uint32_t>(result); else ctx->r[2] = added; return; }
        const uint32_t written = std::min(static_cast<uint32_t>(result), count);
        it = g_mpeg_rings.find(addr);
        if (it == g_mpeg_rings.end()) break;
        auto& current = it->second;
        current.used += written;
        current.write_pos = (current.write_pos + written) % current.packets;
        added += written;
        remaining -= written;
        if (mpeg_range(ctx->mem, addr, 44)) {
            ctx->mem->write_u32(addr + 4, current.read_pos);
            ctx->mem->write_u32(addr + 8, current.write_pos);
            ctx->mem->write_u32(addr + 12, current.used);
        }
        if (written < count) break;
    }
    ctx->r[2] = added;
}
void sceMpegGetAvcNalAu(CpuContext* ctx) { ctx->r[2] = mpeg_context(ctx) ? kMpegNoData : 0xFFFFFFFFu; }
void sceMpegAvcDecodeDetail2(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscAvc(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscAvcRange(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseCscVme(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBasePESpacketCopy(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseYCrCbCopy(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegBaseYCrCbCopyVme(CpuContext* ctx) { ctx->r[2] = 0; }

void sceAtracSetDataAndGetID(CpuContext* ctx) {
    const int32_t id = g_next_atrac_id++;
    AtracHandle h{};
    h.active = true;
    h.buf_addr = ctx->r[4];
    h.buf_size = ctx->r[5];
    h.read_size = ctx->r[5];
    h.total_samples = (h.buf_size > 0u) ? std::max<uint32_t>(1024u, (h.buf_size / 384u) * 1024u) : 1024u;
    g_atrac_handles[id] = h;
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceAtracReleaseAtracID(CpuContext* ctx) {
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    AtracHandle* h = get_atrac_handle(id);
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    h->active = false;
    g_atrac_handles.erase(id);
    ctx->r[2] = 0;
}
void sceAtracDecodeData(CpuContext* ctx) {
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    AtracHandle* h = get_atrac_handle(id);
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (h->current_sample >= h->total_samples) {
        if (h->loop_num > 0 || h->loop_num == -1) {
            if (h->loop_num > 0) --h->loop_num;
            h->current_sample = 0;
        } else {
            if (ctx->mem && is_valid_guest_ptr(ctx->r[6])) ctx->mem->write_u32(ctx->r[6], 0u);
            if (ctx->mem && is_valid_guest_ptr(ctx->r[7])) ctx->mem->write_u32(ctx->r[7], 1u);
            ctx->r[2] = kAtracErrAllDataDecoded;
            return;
        }
    }
    const uint32_t rem = h->total_samples - h->current_sample;
    const uint32_t kSamples = std::min<uint32_t>(1024u, rem);
    h->current_sample += kSamples;
    const bool at_end = (h->current_sample >= h->total_samples) && (h->loop_num == 0);
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5], kSamples * 4u)) {
        std::vector<uint8_t> silence(kSamples * 4u, 0);
        ctx->mem->write_block(ctx->r[5], silence.data(), silence.size());
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[6])) ctx->mem->write_u32(ctx->r[6], kSamples);
    if (ctx->mem && is_valid_guest_ptr(ctx->r[7])) ctx->mem->write_u32(ctx->r[7], at_end ? 1u : 0u);
    ctx->r[2] = 0;
}
void sceAtracGetSoundInfo(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->channels);
    ctx->r[2] = 0;
}
void sceAtracSetHalfwayBufferAndGetID(CpuContext* ctx) {
    const int32_t id = g_next_atrac_id++;
    AtracHandle h{};
    h.active = true;
    h.buf_addr = ctx->r[4];
    h.read_size = ctx->r[5];
    h.buf_size = ctx->r[6];
    h.total_samples = (h.buf_size > 0u) ? std::max<uint32_t>(1024u, (h.buf_size / 384u) * 1024u) : 1024u;
    g_atrac_handles[id] = h;
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceAtracGetMaxSample(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->max_sample);
    ctx->r[2] = 0;
}
void sceAtracGetStreamDataInfo(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    const uint32_t writable = (h->buf_size > h->read_size) ? (h->buf_size - h->read_size) : 0u;
    if (ctx->mem) {
        if (is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->buf_addr + h->read_size);
        if (is_valid_guest_ptr(ctx->r[6])) ctx->mem->write_u32(ctx->r[6], writable);
        if (is_valid_guest_ptr(ctx->r[7])) ctx->mem->write_u32(ctx->r[7], h->read_size);
    }
    ctx->r[2] = 0;
}
void sceAtracAddStreamData(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    h->read_size += ctx->r[5];
    if (h->read_size > h->buf_size) h->buf_size = h->read_size;
    ctx->r[2] = 0;
}
void sceAtracResetPlayPosition(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    h->current_sample = std::min<uint32_t>(ctx->r[5], h->total_samples);
    ctx->r[2] = 0;
}
void sceAtracGetBufferInfoForReseting(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    ctx->r[2] = 0;
}
void sceAtracGetRemainFrame(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    const uint32_t rem_samples = (h->total_samples > h->current_sample) ? (h->total_samples - h->current_sample) : 0u;
    const int32_t rem_frames = (rem_samples == 0u) ? 0 : static_cast<int32_t>((rem_samples + 1023u) / 1024u);
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(rem_frames));
    ctx->r[2] = 0;
}
void sceAtracGetNextDecodePosition(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->current_sample);
    ctx->r[2] = 0;
}
void sceAtracGetChannel(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->channels);
    ctx->r[2] = 0;
}
void sceAtracGetSamplingRate(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->sample_rate);
    ctx->r[2] = 0;
}
void sceAtracGetBitrate(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem && is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->bitrate);
    ctx->r[2] = 0;
}
void sceAtracSetLoopNum(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    h->loop_num = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}
void sceAtracSetSecondBuffer(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    h->second_buf_addr = ctx->r[5];
    h->second_buf_size = ctx->r[6];
    ctx->r[2] = 0;
}
void sceAtracGetSecondBufferInfo(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem) {
        if (is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->second_buf_addr);
        if (is_valid_guest_ptr(ctx->r[6])) ctx->mem->write_u32(ctx->r[6], h->second_buf_size);
    }
    ctx->r[2] = 0;
}
void sceAtracGetSoundSample(CpuContext* ctx) {
    AtracHandle* h = get_atrac_handle(static_cast<int32_t>(ctx->r[4]));
    if (!h) {
        ctx->r[2] = kAtracErrBadId;
        return;
    }
    if (ctx->mem) {
        if (is_valid_guest_ptr(ctx->r[5])) ctx->mem->write_u32(ctx->r[5], h->total_samples);
        if (is_valid_guest_ptr(ctx->r[6])) ctx->mem->write_u32(ctx->r[6], 0u);
        if (is_valid_guest_ptr(ctx->r[7])) ctx->mem->write_u32(ctx->r[7], 0u);
    }
    ctx->r[2] = 0;
}
void sceKernelVolatileMemTryLock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelVolatileMemLock(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0x08400000u);
        if (ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0x00400000u);
    }
    ctx->r[2] = 0;
}
void sceKernelVolatileMemUnlock(CpuContext* ctx) { ctx->r[2] = 0; }

void sceAudiocodecInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecDecode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecCheckNeedMem(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecGetEDRAM(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecReleaseEDRAM(CpuContext* ctx) { ctx->r[2] = 0; }
void sceAudiocodecGetInfo(CpuContext* ctx) { ctx->r[2] = 0; }

uint32_t g_backlight_off_time = 0;
uint32_t g_umd_popup = 1;
uint32_t g_impose_changes = 0;
uint32_t g_impose_status = 0;
uint32_t g_special_button_mode = 0;

void sceImposeGetSpecialButtonMode(CpuContext* ctx) {
    ctx->r[2] = g_special_button_mode;
}
void sceImposeSetSpecialButtonMode(CpuContext* ctx) {
    g_special_button_mode = ctx->r[4];
    ctx->r[2] = 0;
}
void sceImposeGetStatus(CpuContext* ctx) {
    ctx->r[2] = g_impose_status;
}
void sceImposeSetStatus(CpuContext* ctx) {
    g_impose_status = ctx->r[4];
    ctx->r[2] = 0;
}

uint32_t g_impose_volume = 30;
bool g_impose_mute = false;
std::unordered_map<uint32_t, uint32_t> g_impose_params;
void sceImposeGetBacklightOffTime(CpuContext* ctx) { ctx->r[2] = g_backlight_off_time; }
void sceImposeSetBacklightOffTime(CpuContext* ctx) {
    g_backlight_off_time = ctx->r[4]; g_impose_changes |= 0x200; ctx->r[2] = 0;
}
void sceImposeGetUMDPopup(CpuContext* ctx) { ctx->r[2] = g_umd_popup; }
void sceImposeSetUMDPopup(CpuContext* ctx) { g_umd_popup = ctx->r[4]; ctx->r[2] = 0; }
void sceImposeHomeButton(CpuContext* ctx) { ctx->r[2] = 0; }

void sceJpegInitMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegCreateMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegCsc(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpegSuccessively(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpegYCbCr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpegYCbCrSuccessively(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecompressAllImage(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegGetOutputInfo(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegMJpegCsc(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegMJpegCscWithColorOption(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDecodeMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegDeleteMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }
void sceJpegFinishMJpeg(CpuContext* ctx) { ctx->r[2] = 0; }

void sceSuspendPowerLock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerUnlock(CpuContext* ctx) { ctx->r[2] = 0; }
void sceSuspendPowerTick(CpuContext* ctx) { ctx->r[2] = 0; }

int32_t g_impose_lang = 1; // English
int32_t g_impose_btn = 1;  // Cross confirm
int32_t g_impose_home = 1;
void sceImposeGetHomePopup(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_impose_home); }
void sceImposeSetHomePopup(CpuContext* ctx) { g_impose_home = static_cast<int32_t>(ctx->r[4]); ctx->r[2] = 0; }
void sceImposeGetLanguageMode(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], static_cast<uint32_t>(g_impose_lang));
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(g_impose_btn));
    }
    ctx->r[2] = 0;
}
void sceImposeSetLanguageMode(CpuContext* ctx) {
    g_impose_lang = static_cast<int32_t>(ctx->r[4]);
    g_impose_btn = static_cast<int32_t>(ctx->r[5]);
    g_impose_changes |= 0x80;
    ctx->r[2] = 0;
}
void sceImposeGetBatteryIconStatus(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4])
            ctx->mem->write_u32(ctx->r[4], battery_charging());
        if (ctx->r[5])
            ctx->mem->write_u32(ctx->r[5], std::min(3u, battery_percent() / 25));
    }
    ctx->r[2] = 0;
}
constexpr uint32_t kImposeInvalidMode = 0x80000107u;
constexpr uint32_t kImposeInvalidValue = 0x800001FEu;

bool impose_known_param(uint32_t param) {
    switch (param) {
    case 1: case 2: case 4: case 8: case 0x10: case 0x20: case 0x40:
    case 0x80: case 0x100: case 0x200: case 0x400:
    case 0x20000000: case 0x40000000: case 0x80000001u: case 0x80000002u:
    case 0x80000003u: case 0x80000004u: case 0x80000005u: case 0x80000006u:
    case 0x80000007u: case 0x80000008u: case 0x80000009u: case 0x8000000Au:
    case 0x8000000Bu: return true;
    default: return false;
    }
}

void sceImposeGetParam(CpuContext* ctx) {
    const uint32_t param = ctx->r[4];
    if (!impose_known_param(param)) { ctx->r[2] = kImposeInvalidMode; return; }
    switch (param) {
    case 1: ctx->r[2] = g_impose_volume; break;
    case 2: ctx->r[2] = static_cast<uint32_t>((get_display_brightness() + 12) / 25); break;
    case 8: ctx->r[2] = g_impose_mute ? 1u : 0u; break;
    case 0x80: ctx->r[2] = static_cast<uint32_t>(g_impose_lang); break;
    case 0x200: ctx->r[2] = g_backlight_off_time; break;
    default: {
        const auto it = g_impose_params.find(param);
        ctx->r[2] = it == g_impose_params.end() ? 0u : it->second;
        break;
    }
    }
}

void sceImposeSetParam(CpuContext* ctx) {
    const uint32_t param = ctx->r[4], value = ctx->r[5];
    if (!impose_known_param(param)) { ctx->r[2] = kImposeInvalidMode; return; }
    if ((param == 1 && value > 30) || (param == 2 && value > 4) ||
        ((param == 8 || param == 0x10 || param == 0x100 || param == 0x80000004u || param == 0x80000006u) && value > 1) ||
        (param == 0x80 && value >= 12)) {
        ctx->r[2] = kImposeInvalidValue; return;
    }
    switch (param) {
    case 1: g_impose_volume = value; set_audio_master_volume(value, g_impose_mute); break;
    case 2: set_display_brightness(static_cast<int32_t>(value * 25)); break;
    case 8: g_impose_mute = value != 0; set_audio_master_volume(g_impose_volume, g_impose_mute); break;
    case 0x80: g_impose_lang = static_cast<int32_t>(value); break;
    case 0x200: g_backlight_off_time = value; break;
    default: g_impose_params[param] = value; break;
    }
    if (param != 0x80000006u && param != 0x80000007u) {
        g_impose_changes |= param;
        if (param == 8 || param == 0x10) g_impose_changes |= 1;
    }
    ctx->r[2] = 0;
}

void sceImposeChanges(CpuContext* ctx) {
    ctx->r[2] = g_impose_changes;
    g_impose_changes = 0;
}

void sceNetAdhocInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocTerm(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_impose_state(nid::NidRegistry& reg) {
    for (uint32_t nid : {0x531C9778u, 0xDC3BECFFu, 0x4B02F047u})
        reg.register_handler("sceImpose_driver", nid, "sceImposeGetParam", &sceImposeGetParam, true);
    for (uint32_t nid : {0x810FB7FBu, 0x3C318569u, 0xD1E9019Fu})
        reg.register_handler("sceImpose_driver", nid, "sceImposeSetParam", &sceImposeSetParam, true);
    for (uint32_t nid : {0xB415FC59u, 0x0F067E16u, 0x0BBCA0BFu})
        reg.register_handler("sceImpose_driver", nid, "sceImposeChanges", &sceImposeChanges, true);
    reg.register_by_name("sceImpose", "sceImposeChanges", &sceImposeChanges, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("sceImpose", 0x7084E72Cu, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose", 0x9DBCE0C4u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x257ECCE2u, "sceImposeChanges", &sceImposeChanges,
                         true);
    reg.register_handler("sceImpose_driver", 0x44F17A7Au, "sceImposeChanges", &sceImposeChanges,
                         true);
    reg.register_handler("sceImpose_driver", 0x55864BD7u, "sceImposeChanges", &sceImposeChanges,
                         true);
    reg.register_handler("sceImpose_driver", 0xB658F454u, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xBB27480Du, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xC54F98F6u, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xE1A76241u, "sceImposeGetBacklightOffTime",
                         &sceImposeGetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x2FA77627u, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0x4D849B71u, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0x5557F4E2u, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0xEBC850ACu, "sceImposeGetBatteryIconStatus",
                         &sceImposeGetBatteryIconStatus, true);
    reg.register_handler("sceImpose_driver", 0x67544934u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xD99F01C4u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xE8004C90u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xE9A42056u, "sceImposeGetHomePopup",
                         &sceImposeGetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0x7C972622u, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0x842309DDu, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xC2D844B3u, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xD33D92AFu, "sceImposeGetLanguageMode",
                         &sceImposeGetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0x4C4DF719u, "sceImposeGetParam", &sceImposeGetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xC94AC8E2u, "sceImposeGetParam", &sceImposeGetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xFF62F893u, "sceImposeGetParam", &sceImposeGetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0x0D5F811Du, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x6C41D4D6u, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x7084E72Cu, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x90AB6874u, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0xD84F2983u, "sceImposeGetSpecialButtonMode",
                         &sceImposeGetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x1B6E3400u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x1E4FCC78u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x6886A3B9u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xB3EAE8F0u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xDC6B1382u, "sceImposeGetStatus", &sceImposeGetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x454CB346u, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xCFA708BDu, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xEF4D1BC5u, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xF13EE477u, "sceImposeGetUMDPopup",
                         &sceImposeGetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0x37F3F1D2u, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x8C6BEAF3u, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x9954A241u, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0xB7315A5Du, "sceImposeSetBacklightOffTime",
                         &sceImposeSetBacklightOffTime, true);
    reg.register_handler("sceImpose_driver", 0x5D93BBE4u, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0x5EF5BAF2u, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xA33B9CB9u, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0xC08C41EFu, "sceImposeSetHomePopup",
                         &sceImposeSetHomePopup, true);
    reg.register_handler("sceImpose_driver", 0x475FE7CAu, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xB376EF7Fu, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xBF34567Bu, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0xEC3F0727u, "sceImposeSetLanguageMode",
                         &sceImposeSetLanguageMode, true);
    reg.register_handler("sceImpose_driver", 0x72524BDBu, "sceImposeSetParam", &sceImposeSetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xBC407F63u, "sceImposeSetParam", &sceImposeSetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0xC5EA0BACu, "sceImposeSetParam", &sceImposeSetParam,
                         true);
    reg.register_handler("sceImpose_driver", 0x013C56B8u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x08362264u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x6A35E462u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x9DBCE0C4u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0xBCF1D254u, "sceImposeSetSpecialButtonMode",
                         &sceImposeSetSpecialButtonMode, true);
    reg.register_handler("sceImpose_driver", 0x01EF0650u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x2462EFE4u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x9C8C6C81u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xBB12F974u, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0xE1D3FCFAu, "sceImposeSetStatus", &sceImposeSetStatus,
                         true);
    reg.register_handler("sceImpose_driver", 0x08492741u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0x6513E3B5u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0x9FF64142u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);
    reg.register_handler("sceImpose_driver", 0xD8CCF6D2u, "sceImposeSetUMDPopup",
                         &sceImposeSetUMDPopup, true);

    // Public firmware export families from pspdev/psplibdoc e8b1ff0.
    // Group matching library symbols via obfuscation_pairs.csv, keeping
    // version IDs recorded by obfuscations.csv and existing catalog entries.
    reg.register_variants("sceImpose_driver", "sceImposeChanges", &sceImposeChanges,
                          {0x47A995DDu, 0xCD1291FDu, 0xD4FDA428u});
    reg.register_variants("sceImpose_driver", "sceImposeGetBacklightOffTime",
                          &sceImposeGetBacklightOffTime,
                          {0x2413311Cu, 0x47DA1E30u, 0x91D4021Fu, 0xF221D60Au});
    reg.register_variants("sceImpose_driver", "sceImposeGetBatteryIconStatus",
                          &sceImposeGetBatteryIconStatus,
                          {0x869EB4A8u, 0x9ACEC936u, 0xA516434Bu, 0xFC9B1843u});
    reg.register_variants("sceImpose_driver", "sceImposeGetHomePopup", &sceImposeGetHomePopup,
                          {0x3C395C0Bu, 0x600992E6u, 0x8D100C90u, 0xEC2E241Au});
    reg.register_variants("sceImpose_driver", "sceImposeGetLanguageMode", &sceImposeGetLanguageMode,
                          {0x36707BD5u, 0x70B12C2Du, 0x76AD06A6u, 0x7D660C9Au});
    reg.register_variants("sceImpose_driver", "sceImposeGetParam", &sceImposeGetParam,
                          {0x21D3EA22u, 0x6F502C0Au, 0x86ADB666u});
    reg.register_variants("sceImpose_driver", "sceImposeGetSpecialButtonMode",
                          &sceImposeGetSpecialButtonMode,
                          {0x7EAACCF7u, 0xAE5DA3B8u, 0xD4117742u, 0xE0F9D379u});
    reg.register_variants("sceImpose_driver", "sceImposeGetStatus", &sceImposeGetStatus,
                          {0x04BC5517u, 0x2EC0246Du, 0x5B7331D7u, 0xE5CC539Fu});
    reg.register_variants("sceImpose_driver", "sceImposeGetUMDPopup", &sceImposeGetUMDPopup,
                          {0x02F748C1u, 0x107F906Cu, 0x486967FCu, 0xAB72B49Au});
    reg.register_variants("sceImpose_driver", "sceImposeSetBacklightOffTime",
                          &sceImposeSetBacklightOffTime,
                          {0x0C010C7Cu, 0x12718063u, 0x1C90DB25u, 0x65ADCB7Cu});
    reg.register_variants("sceImpose_driver", "sceImposeSetHomePopup", &sceImposeSetHomePopup,
                          {0x37911EABu, 0x54141452u, 0x5B9B23DDu, 0xDEA0D7C6u});
    reg.register_variants("sceImpose_driver", "sceImposeSetLanguageMode", &sceImposeSetLanguageMode,
                          {0x098A66AEu, 0x0E690543u, 0xCC7E6B67u, 0xF474243Bu});
    reg.register_variants("sceImpose_driver", "sceImposeSetParam", &sceImposeSetParam,
                          {0x035968CEu, 0x3EB90AF4u, 0x9EB8A57Bu});
    reg.register_variants("sceImpose_driver", "sceImposeSetSpecialButtonMode",
                          &sceImposeSetSpecialButtonMode,
                          {0xD17C33FBu, 0xD1F5724Au, 0xDDAD54E1u, 0xFDBE164Fu});
    reg.register_variants("sceImpose_driver", "sceImposeSetStatus", &sceImposeSetStatus,
                          {0x4EFE93B1u, 0x8434B075u, 0xC10C3D39u, 0xC860DB52u});
    reg.register_variants("sceImpose_driver", "sceImposeSetUMDPopup", &sceImposeSetUMDPopup,
                          {0x994E13E1u, 0xDA0B4BB1u, 0xE23A1EE6u, 0xFA2D0AFFu});
    reg.register_variants("sceVshBridge", "vshImposeChanges", &sceImposeChanges, {0x5894C339u});
    reg.register_variants("sceVshBridge", "vshImposeGetParam", &sceImposeGetParam, {0x639C3CB3u});
    reg.register_variants("sceVshBridge", "vshImposeGetSpecialButtonMode",
                          &sceImposeGetSpecialButtonMode,
                          {0x29DC2504u, 0x316CE7AEu, 0x31B2D587u, 0x513CF858u, 0x532C8F6Cu,
                           0x6234B2F2u, 0x68997AF5u, 0x6B66201Au, 0xAF4CEDD7u, 0xE1BC62A4u});
    reg.register_variants("sceVshBridge", "vshImposeGetStatus", &sceImposeGetStatus, {0xCA719C34u});
    reg.register_variants("sceVshBridge", "vshImposeSetParam", &sceImposeSetParam, {0x4A596D2Du});
    reg.register_variants("sceVshBridge", "vshImposeSetSpecialButtonMode",
                          &sceImposeSetSpecialButtonMode,
                          {0x2C402AE9u, 0x72D4B3A8u, 0x75A94195u, 0x842D4983u, 0x96B6AA9Fu,
                           0x9DE0434Cu, 0xB374EF4Cu, 0xC27161C0u, 0xC3BDD761u, 0xFAD7E474u});
    reg.register_variants("sceVshBridge", "vshImposeSetStatus", &sceImposeSetStatus, {0x4E4E4DA3u});
}

void register_sce_media(nid::NidRegistry& reg) {
    // Video / MPEG
    reg.register_by_name("sceMpeg", "sceMpegInit", &sceMpegInit, true);
    reg.register_by_name("sceMpeg", "sceMpegFinish", &sceMpegFinish, true);
    reg.register_by_name("sceMpeg", "sceMpegCreate", &sceMpegCreate, true);
    reg.register_by_name("sceMpeg", "sceMpegCreateRingbuffer", &sceMpegCreateRingbuffer, true);
    // 2026-12-28 verdict: the five implemented=false sceMpeg entries below
    // (AvcDecode 0E3C2E9D, GetAvcAu FE246728, GetAtracAu E1CE83A7,
    // AtracDecode 800C44DF, GetAvcNalAu 11F95CF1; NIDs in niddb) stay
    // pending: handlers return documented kMpegAvcDecodeFatal/kMpegNoData;
    // a real solve needs an MPEG-PS demux + AVC/ATRAC3plus decode that does
    // not exist yet. Do not flip implemented without a decoder.
    reg.register_by_name("sceMpeg", "sceMpegAvcDecode", &sceMpegAvcDecode, false);
    reg.register_by_name("sceMpeg", "sceMpegQueryStreamOffset", &sceMpegQueryStreamOffset, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryStreamSize", &sceMpegQueryStreamSize, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryMemSize", &sceMpegQueryMemSize, true);
    reg.register_by_name("sceMpeg", "sceMpegDelete", &sceMpegDelete, true);
    reg.register_by_name("sceMpeg", "sceMpegRegistStream", &sceMpegRegistStream, true);
    reg.register_by_name("sceMpeg", "sceMpegUnRegistStream", &sceMpegUnRegistStream, true);
    reg.register_by_name("sceMpeg", "sceMpegMallocAvcEsBuf", &sceMpegMallocAvcEsBuf, true);
    reg.register_by_name("sceMpeg", "sceMpegFreeAvcEsBuf", &sceMpegFreeAvcEsBuf, true);
    reg.register_by_name("sceMpeg", "sceMpegQueryAtracEsSize", &sceMpegQueryAtracEsSize, true);
    reg.register_by_name("sceMpeg", "sceMpegInitAu", &sceMpegInitAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcAu", &sceMpegGetAvcAu, false);
    reg.register_by_name("sceMpeg", "sceMpegGetAtracAu", &sceMpegGetAtracAu, false);
    reg.register_by_name("sceMpeg", "sceMpegFlushAllStream", &sceMpegFlushAllStream, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeMode", &sceMpegAvcDecodeMode, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeStop", &sceMpegAvcDecodeStop, true);
    reg.register_by_name("sceMpeg", "sceMpegAtracDecode", &sceMpegAtracDecode, false);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferQueryMemSize", &sceMpegRingbufferQueryMemSize, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferConstruct", &sceMpegRingbufferConstruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferDestruct", &sceMpegRingbufferDestruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferPut", &sceMpegRingbufferPut, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferAvailableSize", &sceMpegRingbufferAvailableSize, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcNalAu", &sceMpegGetAvcNalAu, false);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeDetail2", &sceMpegAvcDecodeDetail2, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscAvc", &sceMpegBaseCscAvc, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscAvcRange", &sceMpegBaseCscAvcRange, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscInit", &sceMpegBaseCscInit, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseCscVme", &sceMpegBaseCscVme, true);
    reg.register_by_name("sceMpegbase", "sceMpegBasePESpacketCopy", &sceMpegBasePESpacketCopy, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseYCrCbCopy", &sceMpegBaseYCrCbCopy, true);
    reg.register_by_name("sceMpegbase", "sceMpegBaseYCrCbCopyVme", &sceMpegBaseYCrCbCopyVme, true);

    // ATRAC3plus
    reg.register_by_name("sceAtrac3plus", "sceAtracSetDataAndGetID", &sceAtracSetDataAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetHalfwayBufferAndGetID", &sceAtracSetHalfwayBufferAndGetID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracReleaseAtracID", &sceAtracReleaseAtracID, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracDecodeData", &sceAtracDecodeData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSoundInfo", &sceAtracGetSoundInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetMaxSample", &sceAtracGetMaxSample, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetStreamDataInfo", &sceAtracGetStreamDataInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracAddStreamData", &sceAtracAddStreamData, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracResetPlayPosition", &sceAtracResetPlayPosition, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetBufferInfoForReseting", &sceAtracGetBufferInfoForReseting, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetRemainFrame", &sceAtracGetRemainFrame, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetNextDecodePosition", &sceAtracGetNextDecodePosition, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetChannel", &sceAtracGetChannel, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSamplingRate", &sceAtracGetSamplingRate, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetBitrate", &sceAtracGetBitrate, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetLoopNum", &sceAtracSetLoopNum, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracSetSecondBuffer", &sceAtracSetSecondBuffer, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSecondBufferInfo", &sceAtracGetSecondBufferInfo, true);
    reg.register_by_name("sceAtrac3plus", "sceAtracGetSoundSample", &sceAtracGetSoundSample, true);

    // Audio codecs
    reg.register_by_name("sceAudiocodec", "sceAudiocodecInit", &sceAudiocodecInit, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecDecode", &sceAudiocodecDecode, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecCheckNeedMem", &sceAudiocodecCheckNeedMem, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecGetEDRAM", &sceAudiocodecGetEDRAM, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecReleaseEDRAM", &sceAudiocodecReleaseEDRAM, true);
    reg.register_by_name("sceAudiocodec", "sceAudiocodecGetInfo", &sceAudiocodecGetInfo, true);

    // JPEG
    reg.register_by_name("sceJpeg", "sceJpegInitMJpeg", &sceJpegInitMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegCreateMJpeg", &sceJpegCreateMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpeg", &sceJpegDecodeMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegDeleteMJpeg", &sceJpegDeleteMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegFinishMJpeg", &sceJpegFinishMJpeg, true);
    reg.register_by_name("sceJpeg", "sceJpegCsc", &sceJpegCsc, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegSuccessively", &sceJpegDecodeMJpegSuccessively, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegYCbCr", &sceJpegDecodeMJpegYCbCr, true);
    reg.register_by_name("sceJpeg", "sceJpegDecodeMJpegYCbCrSuccessively", &sceJpegDecodeMJpegYCbCrSuccessively, true);
    reg.register_by_name("sceJpeg", "sceJpegDecompressAllImage", &sceJpegDecompressAllImage, true);
    reg.register_by_name("sceJpeg", "sceJpegGetOutputInfo", &sceJpegGetOutputInfo, true);
    reg.register_by_name("sceJpeg", "sceJpegMJpegCsc", &sceJpegMJpegCsc, true);
    reg.register_by_name("sceJpeg", "sceJpegMJpegCscWithColorOption", &sceJpegMJpegCscWithColorOption, true);

    // Suspend / Impose
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerLock", &sceSuspendPowerLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerUnlock", &sceSuspendPowerUnlock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelPowerTick", &sceSuspendPowerTick, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemTryLock", &sceKernelVolatileMemTryLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemLock", &sceKernelVolatileMemLock, true);
    reg.register_by_name("sceSuspendForUser", "sceKernelVolatileMemUnlock", &sceKernelVolatileMemUnlock, true);
    reg.register_by_name("sceImpose", "sceImposeGetHomePopup", &sceImposeGetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetHomePopup", &sceImposeSetHomePopup, true);
    reg.register_by_name("sceImpose", "sceImposeGetLanguageMode", &sceImposeGetLanguageMode, true);
    reg.register_by_name("sceImpose", "sceImposeSetLanguageMode", &sceImposeSetLanguageMode, true);
    reg.register_by_name("sceImpose", "sceImposeGetBatteryIconStatus", &sceImposeGetBatteryIconStatus, true);
    reg.register_by_name("sceImpose", "sceImposeGetParam", &sceImposeGetParam, true);
    reg.register_by_name("sceImpose", "sceImposeSetParam", &sceImposeSetParam, true);
    reg.register_by_name("sceImpose", "sceImposeGetBacklightOffTime", &sceImposeGetBacklightOffTime, true);
    reg.register_by_name("sceImpose", "sceImposeSetBacklightOffTime", &sceImposeSetBacklightOffTime, true);
    reg.register_by_name("sceImpose", "sceImposeGetUMDPopup", &sceImposeGetUMDPopup, true);
    reg.register_by_name("sceImpose", "sceImposeSetUMDPopup", &sceImposeSetUMDPopup, true);
    reg.register_by_name("sceImpose", "sceImposeHomeButton", &sceImposeHomeButton, true);

    // Higher-level networking (clean offline HLE; sceHttp/sceSsl live in sce_http.cpp)
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocInit", &sceNetAdhocInit, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocTerm", &sceNetAdhocTerm, true);
}

} // namespace anypsp::prx
