#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace anypsp::prx {
namespace {

struct SasVoice {
    bool enabled = false;
    uint32_t addr = 0;
    uint32_t size = 0;
    uint32_t cursor = 0;
};

struct SasState {
    uint32_t grain = 512;
    uint32_t sample_rate = 44100;
    std::array<SasVoice, 32> voices{};
};

SasState g_sas;

void __sceSasInit(CpuContext* ctx) {
    g_sas.grain = ctx->r[5] ? ctx->r[5] : 512u;
    g_sas.sample_rate = ctx->r[7] ? ctx->r[7] : 44100u;
    for (auto& v : g_sas.voices) v = SasVoice{};
    ctx->r[2] = 0;
}

void __sceSasSetVoice(CpuContext* ctx) {
    const uint32_t idx = ctx->r[5];
    if (idx < g_sas.voices.size()) {
        g_sas.voices[idx].addr = ctx->r[6];
        g_sas.voices[idx].size = ctx->r[7];
        g_sas.voices[idx].cursor = 0;
        g_sas.voices[idx].enabled = (ctx->r[6] != 0 && ctx->r[7] != 0);
    }
    ctx->r[2] = 0;
}

void __sceSasCore(CpuContext* ctx) {
    const uint32_t out_addr = ctx->r[5];
    if (ctx->mem && out_addr != 0 && g_sas.grain > 0 && g_sas.grain <= 4096u) {
        std::vector<int32_t> mix(static_cast<size_t>(g_sas.grain) * 2u, 0);
        for (auto& v : g_sas.voices) {
            if (!v.enabled) continue;
            for (uint32_t i = 0; i < g_sas.grain; ++i) {
                if (v.cursor + 2u > v.size) {
                    v.enabled = false;
                    break;
                }
                const int16_t s = static_cast<int16_t>(ctx->mem->read_u16(v.addr + v.cursor));
                v.cursor += 2u;
                mix[static_cast<size_t>(i) * 2u + 0] += s;
                mix[static_cast<size_t>(i) * 2u + 1] += s;
            }
        }
        std::vector<int16_t> out(mix.size(), 0);
        for (size_t i = 0; i < mix.size(); ++i) {
            out[i] = static_cast<int16_t>(std::clamp<int32_t>(mix[i], -32768, 32767));
        }
        ctx->mem->write_block(out_addr, out.data(), out.size() * sizeof(int16_t));
    }
    ctx->r[2] = 0;
}

} // namespace

void register_sce_sas(nid::NidRegistry& reg) {
    reg.register_by_name("sceSasCore", "__sceSasInit", &__sceSasInit, true);
    reg.register_by_name("sceSasCore", "__sceSasSetVoice", &__sceSasSetVoice, true);
    reg.register_by_name("sceSasCore", "__sceSasCore", &__sceSasCore, true);
}

} // namespace anypsp::prx
