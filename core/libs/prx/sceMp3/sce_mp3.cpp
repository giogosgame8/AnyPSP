#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <vector>

namespace anypsp::prx {
namespace {

int32_t g_next_mp3_handle = 1;

void sceMp3InitResource(CpuContext* ctx) { ctx->r[2] = 0; }

void sceMp3ReserveMp3Handle(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_next_mp3_handle++);
}

void sceMp3Decode(CpuContext* ctx) {
    // r4=handle, r5=dst_ptr_addr (writes silence frame of 1152 stereo int16 samples)
    constexpr uint32_t kFrameBytes = 1152u * 4u;
    if (ctx->mem && ctx->r[5] != 0) {
        const uint32_t out_addr = ctx->mem->read_u32(ctx->r[5]);
        if (out_addr != 0) {
            std::vector<uint8_t> silence(kFrameBytes, 0);
            ctx->mem->write_block(out_addr, silence.data(), silence.size());
        }
    }
    ctx->r[2] = kFrameBytes;
}
void sceMp3Init(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3Term(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3TermResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3ReleaseMp3Handle(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3GetInfoToAddStreamData(CpuContext* ctx) {
    if (ctx->mem) {
        if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], 0);
        if (ctx->r[6]) ctx->mem->write_u32(ctx->r[6], 0);
        if (ctx->r[7]) ctx->mem->write_u32(ctx->r[7], 0);
    }
    ctx->r[2] = 0;
}
void sceMp3NotifyAddStreamData(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3CheckStreamDataNeeded(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3GetSamplingRate(CpuContext* ctx) { ctx->r[2] = 44100u; }
void sceMp3GetBitRate(CpuContext* ctx) { ctx->r[2] = 128u; }
void sceMp3GetMp3ChannelNum(CpuContext* ctx) { ctx->r[2] = 2u; }
void sceMp3GetMaxOutputSample(CpuContext* ctx) { ctx->r[2] = 1152u; }
void sceMp3ResetPlayPosition(CpuContext* ctx) { ctx->r[2] = 0; }
void sceMp3SetLoopNum(CpuContext* ctx) { ctx->r[2] = 0; }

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
}

} // namespace anypsp::prx
