#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <string>
#include <vector>

namespace anypsp::prx {
namespace {

// sceP3da: mixes the sounds around the listener into two channels. How a sound's place changes it is not described
// publicly, so each one is heard in the middle, as in PPSSPP (sceP3da.cpp).
void sceP3daBridgeInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceP3daBridgeExit(CpuContext* ctx) { ctx->r[2] = 0; }
// int sceP3daBridgeCore(void* core, unsigned sounds, unsigned samples, const short** input, short* output)
void sceP3daBridgeCore(CpuContext* ctx) {
    const uint32_t sounds = ctx->r[5], samples = ctx->r[6], input = ctx->r[7], output = ctx->r[8];
    ctx->r[2] = 0u;
    constexpr uint32_t kMost = 1u << 16;
    if (sounds == 0u || sounds > kMost || samples == 0u || samples > kMost) return;
    std::vector<int32_t> sum(samples);
    std::vector<int16_t> sound(samples);
    const int quieter = std::bit_width(sounds) - 1;
    for (uint32_t i = 0; i < sounds; ++i) {
        const uint32_t from = ctx->mem->read_u32(input + i * 4u);
        if (from == 0u) continue;
        ctx->mem->read_block(from, sound.data(), samples * 2u);
        for (uint32_t k = 0; k < samples; ++k) sum[k] += sound[k] >> quieter;
    }
    std::vector<int16_t> mixed(samples * 2u);
    for (uint32_t k = 0; k < samples; ++k)
        mixed[k * 2u] = mixed[k * 2u + 1u] = static_cast<int16_t>(std::clamp(sum[k], -32768, 32767));
    ctx->mem->write_block(output, mixed.data(), mixed.size() * 2u);
    guest_delay_us(ctx, 240u); // the time that PPSSPP takes for it too
}

// sceG729
void sceG729DecodeInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeCore(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeReset(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeExit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeInitResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729DecodeTermResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeInit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeCore(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeReset(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeExit(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeInitResource(CpuContext* ctx) { ctx->r[2] = 0; }
void sceG729EncodeTermResource(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_extended(nid::NidRegistry& reg) {

    // sceP3da
    reg.register_by_name("sceP3da", "sceP3daBridgeInit", &sceP3daBridgeInit, true);
    reg.register_by_name("sceP3da", "sceP3daBridgeExit", &sceP3daBridgeExit, true);
    reg.register_by_name("sceP3da", "sceP3daBridgeCore", &sceP3daBridgeCore, true);

    // sceG729
    reg.register_by_name("sceG729", "sceG729DecodeInit", &sceG729DecodeInit, true);
    reg.register_by_name("sceG729", "sceG729DecodeCore", &sceG729DecodeCore, true);
    reg.register_by_name("sceG729", "sceG729DecodeReset", &sceG729DecodeReset, true);
    reg.register_by_name("sceG729", "sceG729DecodeExit", &sceG729DecodeExit, true);
    reg.register_by_name("sceG729", "sceG729DecodeInitResource", &sceG729DecodeInitResource, true);
    reg.register_by_name("sceG729", "sceG729DecodeTermResource", &sceG729DecodeTermResource, true);
    reg.register_by_name("sceG729", "sceG729EncodeInit", &sceG729EncodeInit, true);
    reg.register_by_name("sceG729", "sceG729EncodeCore", &sceG729EncodeCore, true);
    reg.register_by_name("sceG729", "sceG729EncodeReset", &sceG729EncodeReset, true);
    reg.register_by_name("sceG729", "sceG729EncodeExit", &sceG729EncodeExit, true);
    reg.register_by_name("sceG729", "sceG729EncodeInitResource", &sceG729EncodeInitResource, true);
    reg.register_by_name("sceG729", "sceG729EncodeTermResource", &sceG729EncodeTermResource, true);
}

} // namespace anypsp::prx
