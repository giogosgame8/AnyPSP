#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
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

void sceMpegInit(CpuContext* ctx) { g_mpeg_initialized = true; ctx->r[2] = 0; }
void sceMpegFinish(CpuContext* ctx) { g_mpeg_initialized = false; ctx->r[2] = 0; }
void sceMpegCreate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegCreateRingbuffer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecode(CpuContext* ctx) {
    if (ctx->mem && ctx->r[7] != 0) {
        ctx->mem->write_u32(ctx->r[7], 0); // frames decoded = 0
    }
    ctx->r[2] = 0;
}
void sceMpegQueryStreamOffset(CpuContext* ctx) {
    if (ctx->mem && ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], 0);
    ctx->r[2] = 0;
}
void sceMpegQueryStreamSize(CpuContext* ctx) {
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], 0);
    ctx->r[2] = 0;
}
void sceMpegQueryMemSize(CpuContext* ctx) { ctx->r[2] = 0x10000u; }
void sceMpegDelete(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRegistStream(CpuContext* ctx) { ctx->r[2] = 1; }
void sceMpegUnRegistStream(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegMallocAvcEsBuf(CpuContext* ctx) { ctx->r[2] = 1; }
void sceMpegFreeAvcEsBuf(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegQueryAtracEsSize(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegInitAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegGetAvcAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegGetAtracAu(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegFlushAllStream(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecodeMode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAvcDecodeStop(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegAtracDecode(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferQueryMemSize(CpuContext* ctx) { ctx->r[2] = 0x10000u; }
void sceMpegRingbufferConstruct(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferDestruct(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferPut(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegRingbufferAvailableSize(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMpegGetAvcNalAu(CpuContext* ctx) { ctx->r[2] = 0; }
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
void sceImposeGetBacklightOffTime(CpuContext* ctx) { ctx->r[2] = g_backlight_off_time; }
void sceImposeSetBacklightOffTime(CpuContext* ctx) { g_backlight_off_time = ctx->r[4]; ctx->r[2] = 0; }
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
    ctx->r[2] = 0;
}
void sceImposeGetBatteryIconStatus(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[4]) ctx->mem->write_u32(ctx->r[4], 0); // not charging
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], 3); // full bars
    }
    ctx->r[2] = 0;
}
void sceImposeGetParam(CpuContext* ctx) { ctx->r[2] = 0; }
void sceImposeSetParam(CpuContext* ctx) { ctx->r[2] = 0; }

void sceNetAdhocInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocTerm(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_media(nid::NidRegistry& reg) {
    // Video / MPEG
    reg.register_by_name("sceMpeg", "sceMpegInit", &sceMpegInit, true);
    reg.register_by_name("sceMpeg", "sceMpegFinish", &sceMpegFinish, true);
    reg.register_by_name("sceMpeg", "sceMpegCreate", &sceMpegCreate, true);
    reg.register_by_name("sceMpeg", "sceMpegCreateRingbuffer", &sceMpegCreateRingbuffer, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecode", &sceMpegAvcDecode, true);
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
    reg.register_by_name("sceMpeg", "sceMpegGetAvcAu", &sceMpegGetAvcAu, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAtracAu", &sceMpegGetAtracAu, true);
    reg.register_by_name("sceMpeg", "sceMpegFlushAllStream", &sceMpegFlushAllStream, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeMode", &sceMpegAvcDecodeMode, true);
    reg.register_by_name("sceMpeg", "sceMpegAvcDecodeStop", &sceMpegAvcDecodeStop, true);
    reg.register_by_name("sceMpeg", "sceMpegAtracDecode", &sceMpegAtracDecode, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferQueryMemSize", &sceMpegRingbufferQueryMemSize, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferConstruct", &sceMpegRingbufferConstruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferDestruct", &sceMpegRingbufferDestruct, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferPut", &sceMpegRingbufferPut, true);
    reg.register_by_name("sceMpeg", "sceMpegRingbufferAvailableSize", &sceMpegRingbufferAvailableSize, true);
    reg.register_by_name("sceMpeg", "sceMpegGetAvcNalAu", &sceMpegGetAvcNalAu, true);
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
