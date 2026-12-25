#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <vector>

namespace anypsp::prx {
namespace {

struct SasVoice {
    bool enabled = false;
    uint32_t addr = 0;
    uint32_t size = 0;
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
        g_sas.voices[idx].enabled = (ctx->r[6] != 0 && ctx->r[7] != 0);
    }
    ctx->r[2] = 0;
}

void __sceSasCore(CpuContext* ctx) {
    // Emit clean silence buffer (2 channels * int16 * grain samples)
    const uint32_t out_addr = ctx->r[5];
    if (ctx->mem && out_addr != 0 && g_sas.grain > 0 && g_sas.grain <= 4096u) {
        std::vector<uint8_t> pcm(static_cast<size_t>(g_sas.grain) * 4u, 0);
        ctx->mem->write_block(out_addr, pcm.data(), pcm.size());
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
