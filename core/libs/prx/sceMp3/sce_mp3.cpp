#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrMp3InvalidHandle = 0x80671001u;
constexpr uint32_t kFrameSamples = 1152u;
constexpr uint32_t kFrameBytes = kFrameSamples * 4u; // stereo int16 PCM

struct Mp3Handle {
    uint32_t mp3_buf = 0;
    uint32_t mp3_buf_size = 0;
    uint32_t pcm_buf = 0;
    uint32_t pcm_buf_size = 0;
    uint32_t stream_filled = 0;
    uint32_t frame_num = 0;
    uint32_t sum_decoded_samples = 0;
    int32_t loop_num = 0;
    uint32_t sample_rate = 44100u;
    uint32_t bitrate = 128u;
    uint32_t channels = 2u;
    bool initialized = false;
};

int32_t g_next_mp3_handle = 1;
bool g_mp3_resource_inited = false;
std::unordered_map<int32_t, Mp3Handle> g_mp3_handles;

Mp3Handle* get_handle(CpuContext* ctx) {
    auto it = g_mp3_handles.find(static_cast<int32_t>(ctx->r[4]));
    return (it != g_mp3_handles.end()) ? &it->second : nullptr;
}

void sceMp3InitResource(CpuContext* ctx) {
    g_mp3_resource_inited = true;
    ctx->r[2] = 0;
}

void sceMp3TermResource(CpuContext* ctx) {
    g_mp3_handles.clear();
    g_mp3_resource_inited = false;
    ctx->r[2] = 0;
}

void sceMp3ReserveMp3Handle(CpuContext* ctx) {
    const int32_t id = g_next_mp3_handle++;
    Mp3Handle h;
    // SceMp3InitArg at r4: +0 streamStart(u64), +8 streamEnd(u64),
    // +16 mp3Buf(u32), +20 mp3BufSize(u32), +24 pcmBuf(u32), +28 pcmBufSize(u32)
    if (ctx->mem && ctx->r[4] >= USER_RAM_BASE && ctx->r[4] + 32u <= USER_RAM_BASE + USER_RAM_SIZE) {
        h.mp3_buf = ctx->mem->read_u32(ctx->r[4] + 16u);
        h.mp3_buf_size = ctx->mem->read_u32(ctx->r[4] + 20u);
        h.pcm_buf = ctx->mem->read_u32(ctx->r[4] + 24u);
        h.pcm_buf_size = ctx->mem->read_u32(ctx->r[4] + 28u);
    }
    g_mp3_handles[id] = h;
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceMp3ReleaseMp3Handle(CpuContext* ctx) {
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = (g_mp3_handles.erase(id) > 0) ? 0u : kErrMp3InvalidHandle;
}

void sceMp3Init(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    h->initialized = true;
    h->frame_num = 0;
    h->sum_decoded_samples = 0;
    ctx->r[2] = 0;
}

void sceMp3Term(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    h->initialized = false;
    ctx->r[2] = 0;
}

void sceMp3Decode(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    // r4=handle, r5=dst_ptr_addr (writes silence frame of 1152 stereo int16 samples)
    if (ctx->mem && ctx->r[5] != 0) {
        uint32_t out_addr = ctx->mem->read_u32(ctx->r[5]);
        if (out_addr == 0 && h->pcm_buf != 0) {
            out_addr = h->pcm_buf;
            ctx->mem->write_u32(ctx->r[5], out_addr);
        }
        if (out_addr != 0) {
            std::vector<uint8_t> silence(kFrameBytes, 0);
            ctx->mem->write_block(out_addr, silence.data(), silence.size());
        }
    }
    ++h->frame_num;
    h->sum_decoded_samples += kFrameSamples;
    if (h->stream_filled >= 417u) h->stream_filled -= 417u;
    else h->stream_filled = 0;
    ctx->r[2] = kFrameBytes;
}

void sceMp3GetInfoToAddStreamData(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    const uint32_t free_space = (h->mp3_buf_size > h->stream_filled)
                                    ? (h->mp3_buf_size - h->stream_filled)
                                    : 0u;
    if (ctx->mem) {
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], h->mp3_buf + h->stream_filled);
        if (ctx->r[6]) ctx->mem->write_u32(ctx->r[6], free_space);
        if (ctx->r[7]) ctx->mem->write_u32(ctx->r[7], 0u);
    }
    ctx->r[2] = 0;
}

void sceMp3NotifyAddStreamData(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    const uint32_t added = ctx->r[5];
    h->stream_filled = std::min(h->mp3_buf_size, h->stream_filled + added);
    ctx->r[2] = 0;
}

void sceMp3CheckStreamDataNeeded(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    ctx->r[2] = (h->stream_filled * 2u < h->mp3_buf_size) ? 1u : 0u;
}

void sceMp3GetSamplingRate(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    ctx->r[2] = h ? h->sample_rate : kErrMp3InvalidHandle;
}
void sceMp3GetBitRate(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    ctx->r[2] = h ? h->bitrate : kErrMp3InvalidHandle;
}
void sceMp3GetMp3ChannelNum(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    ctx->r[2] = h ? h->channels : kErrMp3InvalidHandle;
}
void sceMp3GetMaxOutputSample(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    ctx->r[2] = h ? kFrameSamples : kErrMp3InvalidHandle;
}
void sceMp3ResetPlayPosition(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    h->frame_num = 0;
    h->sum_decoded_samples = 0;
    ctx->r[2] = 0;
}
void sceMp3ResetPlayPositionByFrame(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    h->frame_num = ctx->r[5];
    h->sum_decoded_samples = h->frame_num * kFrameSamples;
    ctx->r[2] = 0;
}
void sceMp3SetLoopNum(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    if (!h) { ctx->r[2] = kErrMp3InvalidHandle; return; }
    h->loop_num = static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}
void sceMp3GetLoopNum(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    ctx->r[2] = h ? static_cast<uint32_t>(h->loop_num) : kErrMp3InvalidHandle;
}
void sceMp3GetFrameNum(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    ctx->r[2] = h ? h->frame_num : kErrMp3InvalidHandle;
}
void sceMp3GetSumDecodedSample(CpuContext* ctx) {
    auto* h = get_handle(ctx);
    ctx->r[2] = h ? h->sum_decoded_samples : kErrMp3InvalidHandle;
}
void sceMp3GetMPEGVersion(CpuContext* ctx) { ctx->r[2] = 1; } // MPEG-1
void sceMp3StartEntry(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3EndEntry(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3LowLevelInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3LowLevelDecode(CpuContext* ctx) { ctx->r[2] = 0; }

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
    reg.register_by_name("sceMp3", "sceMp3EndEntry", &sceMp3EndEntry, true);
    reg.register_by_name("sceMp3", "sceMp3GetFrameNum", &sceMp3GetFrameNum, true);
    reg.register_by_name("sceMp3", "sceMp3GetLoopNum", &sceMp3GetLoopNum, true);
    reg.register_by_name("sceMp3", "sceMp3GetMPEGVersion", &sceMp3GetMPEGVersion, true);
    reg.register_by_name("sceMp3", "sceMp3GetSumDecodedSample", &sceMp3GetSumDecodedSample, true);
    reg.register_by_name("sceMp3", "sceMp3LowLevelDecode", &sceMp3LowLevelDecode, true);
    reg.register_by_name("sceMp3", "sceMp3LowLevelInit", &sceMp3LowLevelInit, true);
    reg.register_by_name("sceMp3", "sceMp3ResetPlayPositionByFrame", &sceMp3ResetPlayPositionByFrame, true);
    reg.register_by_name("sceMp3", "sceMp3StartEntry", &sceMp3StartEntry, true);
}

} // namespace anypsp::prx
