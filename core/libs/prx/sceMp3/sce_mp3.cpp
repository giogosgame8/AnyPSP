// sceMp3: plays MP3 files that the program loads piece by piece into a buffer.
// Error codes, buffer handling and seeking as recorded on hardware (pspautotests audio/mp3).
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceMp3/mp3_frame.hpp"
#include "minimp3.h"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kBadHandle = 0x80671001u;
constexpr uint32_t kBadAddress = 0x80671002u;
constexpr uint32_t kBadSize = 0x80671003u;
constexpr uint32_t kNoStream = 0x80671102u;
constexpr uint32_t kNotInitialized = 0x80671103u;
constexpr uint32_t kNoFreeHandle = 0x80671201u;
constexpr uint32_t kUnsupportedVersion = 0x80671301u;
constexpr uint32_t kUnsupportedRate = 0x80671302u;
constexpr uint32_t kBadFrame = 0x80671501u;
constexpr uint32_t kInvalidData = 0x807F00FDu;

constexpr uint32_t kReservedBytes = 0x5C0; // at the start of the input buffer
constexpr uint32_t kHeaderSearchBytes = 1440;
constexpr uint32_t kReadWindow = 4096;
constexpr uint32_t kSdkAllRates = 0x03090500u, kSdkAllVersions = 0x06000000u;
constexpr uint64_t kDecodeMicroseconds = 1500, kSetupMicroseconds = 200;

struct Handle {
    enum class Kind { Free, Reserved, Stream, LowLevel };
    Kind kind = Kind::Free;
    GuestMemory* owner = nullptr;

    // The part of the file to play.
    int64_t start = 0, end = 0;
    // The input buffer is filled in two halves, one after the other. All positions count from
    // `origin`, the place in the stream of the last start or jump.
    uint32_t input = 0, half = 0;
    int64_t origin = 0, written = 0, consumed = 0;
    uint32_t pcm = 0, pcm_bytes = 0;
    bool second_pcm_half = false;

    std::optional<Mp3FrameHeader> format; ///< known after sceMp3Init
    int32_t loops = -1;
    uint32_t samples = 0;
    mp3dec_t decoder{};

    uint32_t capacity() const { return half * 2u; }
    int64_t position() const { return start + origin + written; }
    /// A half can be filled again when all of it was used.
    int64_t room() const { return capacity() + consumed / half * half - written; }
    int64_t available() const { return std::min(written, end - start - origin) - consumed; }
    bool all_loaded() const { return position() >= end; }

    void jump(int64_t offset) {
        origin = offset;
        written = consumed = 0;
        mp3dec_init(&decoder);
    }
};

bool g_resource = false;
std::array<Handle, 2> g_handles;

bool valid(GuestMemory* mem, uint32_t addr, size_t size) {
    if (!mem || !addr) return false;
    try { mem->host_ptr(addr, size); return true; }
    catch (const MemoryAccessError&) { return false; }
}

void put(CpuContext* ctx, uint32_t address, uint32_t value) {
    if (valid(ctx->mem, address, 4u)) ctx->mem->write_u32(address, value);
}

int64_t read64(GuestMemory* mem, uint32_t addr) {
    return static_cast<int64_t>(uint64_t(mem->read_u32(addr)) | (uint64_t(mem->read_u32(addr + 4)) << 32));
}

/// Lets other threads run while the Media Engine works, and keeps the result.
void finish(CpuContext* ctx, uint32_t result, uint64_t microseconds = kSetupMicroseconds) {
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, microseconds);
    ctx->r[2] = result;
}

/// The handle in $a0, or null with the error in $v0.
Handle* find(CpuContext* ctx) {
    if (ctx->r[4] >= g_handles.size()) {
        ctx->r[2] = kBadHandle;
        return nullptr;
    }
    auto& handle = g_handles[ctx->r[4]];
    if (handle.kind != Handle::Kind::Free && handle.owner != ctx->mem) handle = {};
    ctx->r[2] = 0;
    return &handle;
}

Handle* find_stream(CpuContext* ctx) {
    auto* handle = find(ctx);
    if (!handle || handle->kind == Handle::Kind::Stream) return handle;
    ctx->r[2] = kNoStream;
    return nullptr;
}

Handle* find_initialized(CpuContext* ctx) {
    auto* handle = find_stream(ctx);
    if (!handle || handle->format) return handle;
    ctx->r[2] = kNotInitialized;
    return nullptr;
}

/// The next bytes of the stream, at most a window.
std::vector<uint8_t> peek(const Handle& h) {
    const auto size = static_cast<uint32_t>(std::clamp<int64_t>(h.available(), 0, kReadWindow));
    const auto at = static_cast<uint32_t>(h.consumed % h.capacity());
    const uint32_t first = std::min(size, h.capacity() - at);
    if (!valid(h.owner, h.input, h.capacity())) return {};
    std::vector<uint8_t> data(size);
    h.owner->read_block(h.input + at, data.data(), first);
    if (size > first) h.owner->read_block(h.input, data.data() + first, size - first);
    return data;
}

struct FoundFrame {
    size_t offset = 0;
    uint32_t bytes = 0; ///< 0: there is no frame header
    bool complete = false;
};

FoundFrame find_frame(const std::vector<uint8_t>& data, const Mp3FrameHeader& format) {
    for (size_t i = 0; i + 4u <= data.size(); ++i) {
        const auto header = Mp3FrameHeader::parse(&data[i]);
        if (!header || !header->valid() || !header->same_stream(format)) continue;
        const uint32_t bytes = header->frame_bytes();
        return {i, bytes, i + bytes <= data.size()};
    }
    return {data.size() >= 3u ? data.size() - 3u : 0u, 0u, false};
}

/// Writes a decoded frame as stereo.
uint32_t write_pcm(GuestMemory* mem, uint32_t address, const mp3d_sample_t* pcm, uint32_t samples, uint32_t channels) {
    std::array<int16_t, MINIMP3_MAX_SAMPLES_PER_FRAME> stereo{};
    for (uint32_t i = 0; i < samples; ++i) {
        stereo[2 * i] = pcm[i * channels];
        stereo[2 * i + 1] = pcm[i * channels + channels - 1u];
    }
    const uint32_t bytes = samples * 4u;
    mem->write_block(address, stereo.data(), bytes);
    return bytes;
}

void sceMp3InitResource(CpuContext* ctx) {
    if (g_resource) { ctx->r[2] = 0; return; }
    g_resource = true;
    finish(ctx, 0);
}

void sceMp3TermResource(CpuContext* ctx) {
    g_handles = {};
    if (!g_resource) { ctx->r[2] = 0; return; }
    g_resource = false;
    finish(ctx, 0);
}

void sceMp3ReserveMp3Handle(CpuContext* ctx) {
    Handle h;
    h.owner = ctx->mem;
    h.kind = Handle::Kind::Reserved;
    if (const uint32_t p = ctx->r[4]) {
        if (!valid(ctx->mem, p, 32)) { ctx->r[2] = kBadAddress; return; }
        h.kind = Handle::Kind::Stream;
        h.start = read64(h.owner, p);
        h.end = read64(h.owner, p + 8);
        const uint32_t input = h.owner->read_u32(p + 16), pcm = h.owner->read_u32(p + 24);
        const auto input_bytes = static_cast<int32_t>(h.owner->read_u32(p + 20));
        const auto pcm_bytes = static_cast<int32_t>(h.owner->read_u32(p + 28));
        if (!input || !pcm) { ctx->r[2] = kBadAddress; return; }
        if (h.start < 0 || h.start >= h.end || input_bytes < 8192 || pcm_bytes < 9216) {
            ctx->r[2] = kBadSize;
            return;
        }
        h.input = input + kReservedBytes;
        h.half = (static_cast<uint32_t>(input_bytes) - kReservedBytes) / 2u;
        h.pcm = pcm;
        h.pcm_bytes = static_cast<uint32_t>(pcm_bytes);
        mp3dec_init(&h.decoder);
    }
    if (g_resource) {
        for (uint32_t id = 0; id < g_handles.size(); ++id) {
            if (g_handles[id].kind != Handle::Kind::Free && g_handles[id].owner == ctx->mem) continue;
            g_handles[id] = h;
            ctx->r[2] = id;
            return;
        }
    }
    ctx->r[2] = kNoFreeHandle;
}

void sceMp3ReleaseMp3Handle(CpuContext* ctx) {
    if (auto* h = find(ctx)) *h = {};
}

/// Finds out the format from the first frame header in the buffer.
uint32_t read_format(Handle& h) {
    if (!valid(h.owner, h.input, kHeaderSearchBytes + 4u)) return kInvalidData;
    const uint8_t* data = h.owner->host_ptr(h.input, kHeaderSearchBytes + 4u);
    for (uint32_t i = 0; i < kHeaderSearchBytes; ++i) {
        const auto header = Mp3FrameHeader::parse(data + i);
        if (!header) continue;
        if (header->layer != 1u || !header->valid_rates()) return kInvalidData;
        const uint32_t sdk = compiled_sdk_version();
        if (!header->mpeg1() && sdk < kSdkAllVersions) return kUnsupportedVersion;
        if (header->version == 1u) return kInvalidData;
        if (header->sample_rate() != 44100u && sdk < kSdkAllRates) return kUnsupportedRate;
        h.format = header;
        return 0u;
    }
    return kInvalidData;
}

void sceMp3Init(CpuContext* ctx) {
    if (auto* h = find_stream(ctx)) finish(ctx, read_format(*h));
}

void sceMp3Term(CpuContext* ctx) {
    if (auto* h = find_stream(ctx)) h->format.reset();
}

void sceMp3GetInfoToAddStreamData(CpuContext* ctx) {
    auto* h = find_stream(ctx);
    if (!h) return;
    uint32_t address = 0, bytes = 0, position = 0;
    if (!h->all_loaded() && h->room() > 0) {
        const int64_t at = ((h->written % h->capacity()) + h->capacity()) % h->capacity();
        address = h->input + static_cast<uint32_t>(at);
        bytes = static_cast<uint32_t>(h->written < 0 ? h->room() : std::min(h->room(), h->capacity() - at));
        position = static_cast<uint32_t>(h->position());
    }
    put(ctx, ctx->r[5], address);
    put(ctx, ctx->r[6], bytes);
    put(ctx, ctx->r[7], position);
}

void sceMp3NotifyAddStreamData(CpuContext* ctx) {
    if (auto* h = find_stream(ctx)) h->written += static_cast<int32_t>(ctx->r[5]);
}

void sceMp3CheckStreamDataNeeded(CpuContext* ctx) {
    if (auto* h = find_stream(ctx)) ctx->r[2] = !h->all_loaded() && h->room() >= h->half ? 1u : 0u;
}

void sceMp3Decode(CpuContext* ctx) {
    auto* h = find_initialized(ctx);
    if (!h) return;
    const uint32_t output = h->pcm + (h->second_pcm_half ? h->pcm_bytes / 2u : 0u);
    put(ctx, ctx->r[5], output);
    std::vector<uint8_t> data;
    FoundFrame frame;
    for (;;) {
        data = peek(*h);
        frame = find_frame(data, *h->format);
        if (frame.complete) break;
        h->consumed += static_cast<int64_t>(frame.offset);
        // The rest of the frame, or the next one, may be behind the window.
        if (frame.offset == 0u || data.size() < kReadWindow) {
            if (h->all_loaded()) h->consumed += std::max<int64_t>(h->available(), 0);
            finish(ctx, 0);
            return;
        }
    }

    const auto header = *Mp3FrameHeader::parse(&data[frame.offset]);
    std::array<mp3d_sample_t, MINIMP3_MAX_SAMPLES_PER_FRAME> pcm{};
    mp3dec_frame_info_t info{};
    // A frame that needs data from before the start or a jump stays silent.
    if (mp3dec_decode_frame(&h->decoder, &data[frame.offset], static_cast<int>(frame.bytes), pcm.data(), &info) <= 0)
        pcm.fill(0);
    h->consumed += static_cast<int64_t>(frame.offset) + frame.bytes;

    h->second_pcm_half = !h->second_pcm_half;
    if (!valid(ctx->mem, output, size_t{header.samples()} * 4u)) { ctx->r[2] = kBadAddress; return; }
    const uint32_t bytes = write_pcm(ctx->mem, output, pcm.data(), header.samples(), header.channels());
    h->samples += header.samples();

    // After its last frame the stream starts again, unless that was the last time.
    if (h->all_loaded() && h->loops != 0 && h->available() < kReadWindow && !find_frame(peek(*h), *h->format).complete) {
        if (h->loops > 0) --h->loops;
        h->samples = 0;
        h->jump(0);
    }
    finish(ctx, bytes, kDecodeMicroseconds);
}

void sceMp3ResetPlayPosition(CpuContext* ctx) {
    auto* h = find_initialized(ctx);
    if (!h) return;
    h->jump(0);
    h->samples = 0;
}

uint32_t frame_count(const Handle& h) {
    const auto bytes = static_cast<uint32_t>(h.end - h.start);
    const auto& f = *h.format;
    return static_cast<uint32_t>(uint64_t{bytes} * f.sample_rate() / (uint64_t{f.kilobits()} * 125u * f.samples()));
}

void sceMp3ResetPlayPositionByFrame(CpuContext* ctx) {
    auto* h = find_initialized(ctx);
    if (!h) return;
    const uint32_t frame = ctx->r[5];
    if (frame >= frame_count(*h)) { ctx->r[2] = kBadFrame; return; }
    const auto& f = *h->format;
    // One byte early, so that rounding never skips the frame.
    const uint64_t offset = uint64_t{frame} * f.samples() * f.kilobits() * 125u / f.sample_rate();
    h->jump(frame == 0u ? 0 : static_cast<int64_t>(offset) - 1);
    h->samples = frame * f.samples();
}

void sceMp3SetLoopNum(CpuContext* ctx) {
    if (auto* h = find_stream(ctx)) h->loops = std::max(static_cast<int32_t>(ctx->r[5]), -1);
}

void sceMp3GetLoopNum(CpuContext* ctx) {
    if (const auto* h = find_stream(ctx)) ctx->r[2] = static_cast<uint32_t>(h->loops);
}

void sceMp3GetSumDecodedSample(CpuContext* ctx) {
    if (const auto* h = find_stream(ctx)) ctx->r[2] = h->samples;
}

/// Answers a question about the format. It is not known while decoding single frames.
template <class Question>
void answer(CpuContext* ctx, uint32_t error, Question question) {
    const auto* h = find(ctx);
    if (!h || h->kind == Handle::Kind::LowLevel) return;
    ctx->r[2] = h->format ? question(*h->format) : error;
}

void sceMp3GetFrameNum(CpuContext* ctx) {
    const auto* h = find(ctx);
    if (h) ctx->r[2] = h->format ? frame_count(*h) : kNotInitialized;
}
void sceMp3GetSamplingRate(CpuContext* ctx) {
    answer(ctx, kNotInitialized, [](const Mp3FrameHeader& f) { return f.sample_rate(); });
}
void sceMp3GetBitRate(CpuContext* ctx) {
    answer(ctx, kNotInitialized, [](const Mp3FrameHeader& f) { return f.kilobits(); });
}
void sceMp3GetMp3ChannelNum(CpuContext* ctx) {
    answer(ctx, kNotInitialized, [](const Mp3FrameHeader& f) { return f.channels(); });
}
void sceMp3GetMaxOutputSample(CpuContext* ctx) {
    answer(ctx, kNotInitialized, [](const Mp3FrameHeader& f) { return f.samples(); });
}
void sceMp3GetMPEGVersion(CpuContext* ctx) {
    answer(ctx, kNoStream, [](const Mp3FrameHeader& f) { return uint32_t{f.version}; });
}
void sceMp3Entry(CpuContext* ctx) { ctx->r[2] = 0; }

// Decoding without a stream: the program hands over single frames.

void sceMp3LowLevelInit(CpuContext* ctx) {
    auto* h = find(ctx);
    if (!h) return;
    if (h->kind == Handle::Kind::Free) { ctx->r[2] = kNoStream; return; }
    h->kind = Handle::Kind::LowLevel;
    h->format.reset();
    mp3dec_init(&h->decoder);
    finish(ctx, 0);
}

void sceMp3LowLevelDecode(CpuContext* ctx) {
    auto* h = find(ctx);
    if (!h) return;
    if (h->kind != Handle::Kind::LowLevel) { ctx->r[2] = kNotInitialized; return; }
    const uint32_t source = ctx->r[5], pcm_out = ctx->r[7];
    if (!valid(ctx->mem, source, 4u)) { ctx->r[2] = kBadAddress; return; }
    const auto header = Mp3FrameHeader::parse(ctx->mem->host_ptr(source, 4u));
    if (!header || !header->valid()) { finish(ctx, kInvalidData); return; }
    const uint32_t bytes = header->frame_bytes();
    if (!valid(ctx->mem, source, bytes) || !valid(ctx->mem, pcm_out, size_t{header->samples()} * 4u)) {
        ctx->r[2] = kBadAddress;
        return;
    }
    std::array<mp3d_sample_t, MINIMP3_MAX_SAMPLES_PER_FRAME> pcm{};
    mp3dec_frame_info_t info{};
    if (mp3dec_decode_frame(&h->decoder, ctx->mem->host_ptr(source, bytes), static_cast<int>(bytes), pcm.data(),
                            &info) <= 0)
        pcm.fill(0);
    put(ctx, ctx->r[6], bytes);
    put(ctx, ctx->r[8], write_pcm(ctx->mem, pcm_out, pcm.data(), header->samples(), header->channels()));
    finish(ctx, 0, kDecodeMicroseconds);
}

} // namespace

void register_sce_mp3(nid::NidRegistry& reg) {
    reg.register_by_name("sceMp3", "sceMp3InitResource", &sceMp3InitResource, true);
    reg.register_by_name("sceMp3", "sceMp3TermResource", &sceMp3TermResource, true);
    reg.register_by_name("sceMp3", "sceMp3ReserveMp3Handle", &sceMp3ReserveMp3Handle, true);
    reg.register_by_name("sceMp3", "sceMp3ReleaseMp3Handle", &sceMp3ReleaseMp3Handle, true);
    reg.register_by_name("sceMp3", "sceMp3Init", &sceMp3Init, true);
    reg.register_by_name("sceMp3", "sceMp3Term", &sceMp3Term, true);
    reg.register_by_name("sceMp3", "sceMp3Decode", &sceMp3Decode, true);
    reg.register_by_name("sceMp3", "sceMp3GetInfoToAddStreamData", &sceMp3GetInfoToAddStreamData, true);
    reg.register_by_name("sceMp3", "sceMp3NotifyAddStreamData", &sceMp3NotifyAddStreamData, true);
    reg.register_by_name("sceMp3", "sceMp3CheckStreamDataNeeded", &sceMp3CheckStreamDataNeeded, true);
    reg.register_by_name("sceMp3", "sceMp3GetSamplingRate", &sceMp3GetSamplingRate, true);
    reg.register_by_name("sceMp3", "sceMp3GetBitRate", &sceMp3GetBitRate, true);
    reg.register_by_name("sceMp3", "sceMp3GetMp3ChannelNum", &sceMp3GetMp3ChannelNum, true);
    reg.register_by_name("sceMp3", "sceMp3GetMaxOutputSample", &sceMp3GetMaxOutputSample, true);
    reg.register_by_name("sceMp3", "sceMp3ResetPlayPosition", &sceMp3ResetPlayPosition, true);
    reg.register_by_name("sceMp3", "sceMp3SetLoopNum", &sceMp3SetLoopNum, true);
    reg.register_by_name("sceMp3", "sceMp3GetFrameNum", &sceMp3GetFrameNum, true);
    reg.register_by_name("sceMp3", "sceMp3GetLoopNum", &sceMp3GetLoopNum, true);
    reg.register_by_name("sceMp3", "sceMp3GetMPEGVersion", &sceMp3GetMPEGVersion, true);
    reg.register_by_name("sceMp3", "sceMp3GetSumDecodedSample", &sceMp3GetSumDecodedSample, true);
    reg.register_by_name("sceMp3", "sceMp3LowLevelDecode", &sceMp3LowLevelDecode, true);
    reg.register_by_name("sceMp3", "sceMp3LowLevelInit", &sceMp3LowLevelInit, true);
    reg.register_by_name("sceMp3", "sceMp3ResetPlayPositionByFrame", &sceMp3ResetPlayPositionByFrame, true);
    reg.register_by_name("sceMp3", "sceMp3StartEntry", &sceMp3Entry, true);
    reg.register_by_name("sceMp3", "sceMp3EndEntry", &sceMp3Entry, true);
}

} // namespace anypsp::prx
