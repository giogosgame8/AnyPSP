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

} // namespace

void register_sce_mp3(nid::NidRegistry& reg) {
    reg.register_by_name("sceMp3", "sceMp3InitResource", &sceMp3InitResource, true);
    reg.register_by_name("sceMp3", "sceMp3ReserveMp3Handle", &sceMp3ReserveMp3Handle, true);
    reg.register_by_name("sceMp3", "sceMp3Decode", &sceMp3Decode, true);
}

} // namespace anypsp::prx
