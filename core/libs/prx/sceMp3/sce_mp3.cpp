#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "minimp3.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kInvalidHandle = 0x80671001u;
constexpr uint32_t kBadAddress = 0x80671002u;
constexpr uint32_t kBadSize = 0x80671003u;
constexpr uint32_t kNotInitialized = 0x80671103u;
constexpr uint32_t kNoResource = 0x80671201u;
constexpr uint32_t kBadFrame = 0x80671501u;
constexpr uint32_t kInvalidData = 0x807F00FDu;
constexpr size_t kReadWindow = 8192;
constexpr size_t kMaxSamples = MINIMP3_MAX_SAMPLES_PER_FRAME;
constexpr uint32_t kCheckpointInterval = 32;
constexpr size_t kMaxCheckpoints = 4096;
constexpr size_t kMaxSeekBytes = 64 * 1024 * 1024;

struct DecoderCheckpoint {
    uint64_t offset = 0;
    mp3dec_t decoder{};
    std::vector<uint8_t> compressed;
};

struct Mp3Handle {
    GuestMemory* owner = nullptr;
    uint64_t start = 0, end = 0, next = 0, consumed = 0;
    uint32_t input = 0, input_size = 0, pcm = 0, pcm_size = 0;
    uint32_t read = 0, write = 0, buffered = 0, offered = 0;
    uint32_t frame = 0, samples = 0, total_frames = 0;
    uint32_t discard_until = 0;
    uint32_t sample_rate = 0, bitrate = 0, channels = 0, frame_samples = 0;
    int32_t version = -1, loops = 0;
    bool initialized = false, low_level = false;
    mp3dec_t decoder{};
    std::vector<uint64_t> frame_offsets{0};
    std::vector<DecoderCheckpoint> checkpoints;
    uint32_t cached_frames = 0;
    size_t cached_bytes = 0;
    bool seek_cache_full = false;
};

bool g_resource = false;
int32_t g_next_handle = 1;
std::unordered_map<int32_t, Mp3Handle> g_handles;

bool valid(GuestMemory* mem, uint32_t addr, size_t size) {
    if (!mem || !addr) return false;
    try { mem->host_ptr(addr, size); return true; }
    catch (const MemoryAccessError&) { return false; }
}

uint64_t read64(GuestMemory* mem, uint32_t addr) {
    return uint64_t(mem->read_u32(addr)) | (uint64_t(mem->read_u32(addr + 4)) << 32);
}

Mp3Handle* get(CpuContext* ctx) {
    auto it = g_handles.find(static_cast<int32_t>(ctx->r[4]));
    return it != g_handles.end() && it->second.owner == ctx->mem ? &it->second : nullptr;
}

std::vector<uint8_t> peek(const Mp3Handle& h) {
    const uint32_t size = std::min(h.buffered, static_cast<uint32_t>(kReadWindow));
    std::vector<uint8_t> data(size);
    const uint32_t first = std::min(size, h.input_size - h.read);
    if (first) h.owner->read_block(h.input + h.read, data.data(), first);
    if (size > first) h.owner->read_block(h.input, data.data() + first, size - first);
    return data;
}

void consume(Mp3Handle& h, uint32_t bytes) {
    h.read = (h.read + bytes) % h.input_size;
    h.buffered -= bytes;
    h.consumed += bytes;
}

void rewind_to(Mp3Handle& h, uint32_t frame, uint64_t offset) {
    h.read = h.write = h.buffered = h.offered = 0;
    h.next = h.start + offset;
    h.consumed = offset;
    h.frame = frame;
    h.discard_until = frame;
    h.samples = frame * h.frame_samples;
    h.decoder = {};
    mp3dec_init(&h.decoder);
}

// Output PSP's stereo PCM, expanding mono frames.
size_t stereo_pcm(const int16_t* src, int samples, int channels, std::array<int16_t, kMaxSamples>& dst) {
    if (samples <= 0 || samples > 1152 || (channels != 1 && channels != 2)) return 0;
    if (channels == 2) std::copy_n(src, samples * 2, dst.begin());
    else for (int i = 0; i < samples; ++i) dst[2 * i] = dst[2 * i + 1] = src[i];
    return static_cast<size_t>(samples) * 4;
}

void write_pcm(GuestMemory* mem, uint32_t address, const std::array<int16_t, kMaxSamples>& pcm, size_t bytes) {
    std::array<uint8_t, kMaxSamples * 2> little_endian{};
    for (size_t i = 0; i < bytes / 2; ++i) {
        const uint16_t sample = static_cast<uint16_t>(pcm[i]);
        little_endian[2 * i] = static_cast<uint8_t>(sample);
        little_endian[2 * i + 1] = static_cast<uint8_t>(sample >> 8);
    }
    mem->write_block(address, little_endian.data(), bytes);
}

void init_resource(CpuContext* ctx) { g_resource = true; ctx->r[2] = 0; }
void term_resource(CpuContext* ctx) { g_handles.clear(); g_resource = false; ctx->r[2] = 0; }

void reserve(CpuContext* ctx) {
    if (!g_resource) { ctx->r[2] = kNoResource; return; }
    const uint32_t p = ctx->r[4];
    if (!valid(ctx->mem, p, 32)) { ctx->r[2] = kBadAddress; return; }
    Mp3Handle h;
    h.owner = ctx->mem;
    h.start = read64(h.owner, p);
    h.end = read64(h.owner, p + 8);
    h.next = h.start;
    h.input = h.owner->read_u32(p + 16);
    h.input_size = h.owner->read_u32(p + 20);
    h.pcm = h.owner->read_u32(p + 24);
    h.pcm_size = h.owner->read_u32(p + 28);
    if (h.start >= h.end || h.input_size < 8192 || h.pcm_size < 9216) {
        ctx->r[2] = kBadSize; return;
    }
    if (!valid(h.owner, h.input, h.input_size) || !valid(h.owner, h.pcm, h.pcm_size)) {
        ctx->r[2] = kBadAddress; return;
    }
    while (g_handles.contains(g_next_handle)) {
        if (g_next_handle == std::numeric_limits<int32_t>::max()) { ctx->r[2] = kNoResource; return; }
        ++g_next_handle;
    }
    const int32_t id = g_next_handle;
    g_handles.emplace(id, std::move(h));
    if (g_next_handle < std::numeric_limits<int32_t>::max()) ++g_next_handle;
    ctx->r[2] = static_cast<uint32_t>(id);
}

void release(CpuContext* ctx) {
    if (!get(ctx)) { ctx->r[2] = kInvalidHandle; return; }
    g_handles.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}

void init(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    auto data = peek(*h);
    if (data.size() < 5) { ctx->r[2] = kInvalidData; return; }
    mp3dec_t probe{};
    mp3dec_frame_info_t info{};
    const int samples = mp3dec_decode_frame(&probe, data.data(), static_cast<int>(data.size()), nullptr, &info);
    if (!samples || info.layer != 3 || !info.bitrate_kbps || !info.hz) {
        ctx->r[2] = kInvalidData; return;
    }
    h->sample_rate = static_cast<uint32_t>(info.hz);
    h->bitrate = static_cast<uint32_t>(info.bitrate_kbps);
    h->channels = static_cast<uint32_t>(info.channels);
    h->frame_samples = static_cast<uint32_t>(samples);
    h->version = (data[info.frame_offset + 1] >> 3) & 3;
    const uint64_t bytes_per_sec = uint64_t(h->bitrate) * 125;
    const uint64_t duration = h->end - h->start;
    const long double frames = static_cast<long double>(duration) * h->sample_rate /
                               (bytes_per_sec * h->frame_samples);
    h->total_frames = static_cast<uint32_t>(std::min<long double>(frames, UINT32_MAX));
    h->initialized = true;
    ctx->r[2] = 0;
}

void term(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h) { ctx->r[2] = kInvalidHandle; return; }
    h->initialized = false;
    ctx->r[2] = 0;
}

void info_to_add(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    if (!valid(ctx->mem, ctx->r[5], 4) || !valid(ctx->mem, ctx->r[6], 4) ||
        !valid(ctx->mem, ctx->r[7], 4)) { ctx->r[2] = kBadAddress; return; }
    if (!h->buffered && h->next >= h->end && h->loops != 0) {
        if (h->loops > 0) --h->loops;
        rewind_to(*h, 0, 0);
    }
    const uint64_t remaining = h->end - h->next;
    const uint32_t room = std::min(h->input_size - h->buffered, h->input_size - h->write);
    h->offered = static_cast<uint32_t>(std::min<uint64_t>(room, remaining));
    ctx->mem->write_u32(ctx->r[5], h->input + h->write);
    ctx->mem->write_u32(ctx->r[6], h->offered);
    ctx->mem->write_u32(ctx->r[7], static_cast<uint32_t>(h->next));
    ctx->r[2] = 0;
}

void notify(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    const uint32_t added = ctx->r[5];
    if (added > h->offered) { ctx->r[2] = kBadSize; return; }
    h->write = (h->write + added) % h->input_size;
    h->buffered += added;
    h->next += added;
    h->offered = 0;
    ctx->r[2] = 0;
}

void decode(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    if (!h->initialized) { ctx->r[2] = kNotInitialized; return; }
    if (!valid(ctx->mem, ctx->r[5], 4)) { ctx->r[2] = kBadAddress; return; }
    // Replayed frames rebuild the bit reservoir after a seek.
    for (unsigned attempt = 0; attempt < 128 && h->buffered >= 5; ++attempt) {
        auto data = peek(*h);
        std::array<int16_t, kMaxSamples> raw{}, stereo{};
        mp3dec_frame_info_t info{};
        mp3dec_t next_decoder = h->decoder;
        const int samples = mp3dec_decode_frame(&next_decoder, data.data(), static_cast<int>(data.size()), raw.data(), &info);
        if (!info.channels || !info.frame_bytes) {
            // Preserve a possible incomplete frame at the end of the window.
            if (data.size() > kReadWindow / 2) {
                consume(*h, static_cast<uint32_t>(data.size() - kReadWindow / 2));
                continue;
            }
            // A trailing tag or truncated frame cannot be completed at EOF.
            if (h->next == h->end && data.size() == h->buffered)
                consume(*h, h->buffered);
            ctx->r[2] = 0; return;
        }
        const size_t bytes = stereo_pcm(raw.data(), samples, info.channels, stereo);
        if (bytes > h->pcm_size || (bytes && !valid(ctx->mem, h->pcm, bytes))) {
            ctx->r[2] = kBadAddress; return;
        }
        const uint64_t frame_offset = h->consumed + static_cast<unsigned>(info.frame_offset);
        // Keep compressed data between sparse decoder snapshots. This lets a
        // seek restore the exact decoder state while requesting the target
        // frame's source offset from the guest.
        if (!h->seek_cache_full && h->frame == h->cached_frames) {
            if (h->checkpoints.empty() ||
                (h->frame % kCheckpointInterval == 0 && h->checkpoints.size() == h->frame / kCheckpointInterval)) {
                if (h->checkpoints.size() == kMaxCheckpoints) h->seek_cache_full = true;
                else h->checkpoints.push_back({h->consumed, h->decoder, {}});
            }
            const size_t count = static_cast<size_t>(info.frame_bytes);
            if (count > kMaxSeekBytes - h->cached_bytes) h->seek_cache_full = true;
            if (!h->seek_cache_full) {
                auto& compressed = h->checkpoints.back().compressed;
                compressed.insert(compressed.end(), data.begin(), data.begin() + count);
                h->cached_bytes += count;
                if (samples > 0) ++h->cached_frames;
            }
        }
        h->decoder = next_decoder;
        consume(*h, static_cast<uint32_t>(info.frame_bytes));
        if (!bytes) continue; // A frame may need earlier bit-reservoir data.
        if (h->frame_offsets.size() <= h->frame && h->frame < 1000000)
            h->frame_offsets.push_back(frame_offset);
        if (h->frame < h->discard_until) {
            ++h->frame;
            continue;
        }
        write_pcm(ctx->mem, h->pcm, stereo, bytes);
        ctx->mem->write_u32(ctx->r[5], h->pcm);
        ++h->frame;
        h->samples += static_cast<uint32_t>(samples);
        ctx->r[2] = static_cast<uint32_t>(bytes);
        return;
    }
    if (h->next == h->end && h->buffered < 5) consume(*h, h->buffered);
    ctx->r[2] = 0;
}

void check_needed(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    ctx->r[2] = (h->buffered <= h->input_size / 2 && h->next < h->end) ||
                 (!h->buffered && h->next >= h->end && h->loops != 0);
}

void reset(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    if (!h->initialized) { ctx->r[2] = kNotInitialized; return; }
    rewind_to(*h, 0, 0);
    ctx->r[2] = 0;
}

void reset_frame(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    if (!h->initialized) { ctx->r[2] = kNotInitialized; return; }
    const uint32_t frame = ctx->r[5];
    if (frame >= h->frame_offsets.size() || h->checkpoints.empty()) { ctx->r[2] = kBadFrame; return; }
    if (frame < h->cached_frames) {
        const size_t index = frame / kCheckpointInterval;
        const auto& checkpoint = h->checkpoints[index];
        mp3dec_t decoder = checkpoint.decoder;
        size_t cursor = 0;
        uint32_t current = static_cast<uint32_t>(index) * kCheckpointInterval;
        std::array<int16_t, kMaxSamples> scratch{};
        while (current < frame && cursor < checkpoint.compressed.size()) {
            mp3dec_frame_info_t info{};
            const int samples = mp3dec_decode_frame(&decoder, checkpoint.compressed.data() + cursor,
                static_cast<int>(checkpoint.compressed.size() - cursor), scratch.data(), &info);
            if (info.frame_bytes <= 0 || static_cast<size_t>(info.frame_bytes) > checkpoint.compressed.size() - cursor)
                break;
            cursor += static_cast<size_t>(info.frame_bytes);
            if (samples > 0) ++current;
        }
        if (current == frame) {
            rewind_to(*h, frame, h->frame_offsets[frame]);
            h->decoder = decoder;
            ctx->r[2] = 0;
            return;
        }
    }
    const size_t index = std::min<size_t>(frame / kCheckpointInterval, h->checkpoints.size() - 1);
    const auto& checkpoint = h->checkpoints[index];
    rewind_to(*h, static_cast<uint32_t>(index) * kCheckpointInterval, checkpoint.offset);
    h->decoder = checkpoint.decoder;
    h->discard_until = frame;
    h->samples = frame * h->frame_samples;
    ctx->r[2] = 0;
}

void set_loop(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h) { ctx->r[2] = kInvalidHandle; return; }
    h->loops = static_cast<int32_t>(ctx->r[5]);
    if (h->loops < 0) h->loops = -1;
    ctx->r[2] = 0;
}

void get_loop(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = h ? uint32_t(h->loops) : kInvalidHandle; }
void get_frame(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = h ? h->total_frames : kInvalidHandle; }
void get_samples(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = h ? h->samples : kInvalidHandle; }
void get_rate(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = !h ? kInvalidHandle : h->initialized ? h->sample_rate : kNotInitialized; }
void get_bitrate(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = !h ? kInvalidHandle : h->initialized ? h->bitrate : kNotInitialized; }
void get_channels(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = !h ? kInvalidHandle : h->initialized ? h->channels : kNotInitialized; }
void get_max_samples(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = !h ? kInvalidHandle : h->initialized ? h->frame_samples : kNotInitialized; }
void get_version(CpuContext* ctx) { auto* h = get(ctx); ctx->r[2] = !h ? kInvalidHandle : h->initialized ? uint32_t(h->version) : kNotInitialized; }
void entry(CpuContext* ctx) { ctx->r[2] = 0; }

void low_init(CpuContext* ctx) {
    if (!ctx->mem || static_cast<int32_t>(ctx->r[4]) < 0) { ctx->r[2] = kInvalidHandle; return; }
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    auto it = g_handles.find(id);
    if (it != g_handles.end() && (!it->second.low_level || it->second.owner != ctx->mem)) {
        ctx->r[2] = kInvalidHandle; return;
    }
    Mp3Handle h;
    h.owner = ctx->mem;
    h.low_level = h.initialized = true;
    mp3dec_init(&h.decoder);
    g_handles[id] = std::move(h);
    ctx->r[2] = 0;
}

void low_decode(CpuContext* ctx) {
    auto* h = get(ctx);
    if (!h || !h->low_level) { ctx->r[2] = kInvalidHandle; return; }
    // The fifth argument is passed on the MIPS o32 stack.
    if (!valid(ctx->mem, ctx->r[29], 20)) { ctx->r[2] = kBadAddress; return; }
    const uint32_t size_out = ctx->mem->read_u32(ctx->r[29] + 16);
    if (!valid(ctx->mem, ctx->r[5], 5) || !valid(ctx->mem, ctx->r[6], 4) ||
        !valid(ctx->mem, ctx->r[7], 4) || !valid(ctx->mem, size_out, 4)) {
        ctx->r[2] = kBadAddress; return;
    }
    size_t low = 5, high = 4096;
    while (low < high) {
        const size_t mid = low + (high - low + 1) / 2;
        if (valid(ctx->mem, ctx->r[5], mid)) low = mid;
        else high = mid - 1;
    }
    const size_t size = low;
    std::vector<uint8_t> data(size);
    ctx->mem->read_block(ctx->r[5], data.data(), size);
    std::array<int16_t, kMaxSamples> raw{}, stereo{};
    mp3dec_frame_info_t info{};
    mp3dec_t next_decoder = h->decoder;
    const int samples = mp3dec_decode_frame(&next_decoder, data.data(), static_cast<int>(size), raw.data(), &info);
    const size_t bytes = stereo_pcm(raw.data(), samples, info.channels, stereo);
    if (!bytes || !valid(ctx->mem, ctx->r[7], bytes)) { ctx->r[2] = kInvalidData; return; }
    h->decoder = next_decoder;
    write_pcm(ctx->mem, ctx->r[7], stereo, bytes);
    ctx->mem->write_u32(ctx->r[6], static_cast<uint32_t>(info.frame_bytes));
    ctx->mem->write_u32(size_out, static_cast<uint32_t>(bytes));
    ctx->r[2] = 0;
}

} // namespace

void register_sce_mp3(nid::NidRegistry& reg) {
    reg.register_by_name("sceMp3", "sceMp3InitResource", &init_resource, true);
    reg.register_by_name("sceMp3", "sceMp3TermResource", &term_resource, true);
    reg.register_by_name("sceMp3", "sceMp3ReserveMp3Handle", &reserve, true);
    reg.register_by_name("sceMp3", "sceMp3ReleaseMp3Handle", &release, true);
    reg.register_by_name("sceMp3", "sceMp3Init", &init, true);
    reg.register_by_name("sceMp3", "sceMp3Term", &term, true);
    reg.register_by_name("sceMp3", "sceMp3Decode", &decode, true);
    reg.register_by_name("sceMp3", "sceMp3GetInfoToAddStreamData", &info_to_add, true);
    reg.register_by_name("sceMp3", "sceMp3NotifyAddStreamData", &notify, true);
    reg.register_by_name("sceMp3", "sceMp3CheckStreamDataNeeded", &check_needed, true);
    reg.register_by_name("sceMp3", "sceMp3GetSamplingRate", &get_rate, true);
    reg.register_by_name("sceMp3", "sceMp3GetBitRate", &get_bitrate, true);
    reg.register_by_name("sceMp3", "sceMp3GetMp3ChannelNum", &get_channels, true);
    reg.register_by_name("sceMp3", "sceMp3GetMaxOutputSample", &get_max_samples, true);
    reg.register_by_name("sceMp3", "sceMp3ResetPlayPosition", &reset, true);
    reg.register_by_name("sceMp3", "sceMp3SetLoopNum", &set_loop, true);
    reg.register_by_name("sceMp3", "sceMp3EndEntry", &entry, true);
    reg.register_by_name("sceMp3", "sceMp3GetFrameNum", &get_frame, true);
    reg.register_by_name("sceMp3", "sceMp3GetLoopNum", &get_loop, true);
    reg.register_by_name("sceMp3", "sceMp3GetMPEGVersion", &get_version, true);
    reg.register_by_name("sceMp3", "sceMp3GetSumDecodedSample", &get_samples, true);
    reg.register_by_name("sceMp3", "sceMp3LowLevelDecode", &low_decode, true);
    reg.register_by_name("sceMp3", "sceMp3LowLevelInit", &low_init, true);
    reg.register_by_name("sceMp3", "sceMp3ResetPlayPositionByFrame", &reset_frame, true);
    reg.register_by_name("sceMp3", "sceMp3StartEntry", &entry, true);
}

} // namespace anypsp::prx
