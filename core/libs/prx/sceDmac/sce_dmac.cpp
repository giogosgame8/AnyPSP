#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <vector>

namespace anypsp::prx {
namespace {

void sceDmacMemcpy(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t src = ctx->r[5];
    const uint32_t size = ctx->r[6];
    if (ctx->mem && size > 0) {
        std::vector<uint8_t> tmp(size);
        ctx->mem->read_block(src, tmp.data(), size);
        ctx->mem->write_block(dst, tmp.data(), size);
    }
    ctx->r[2] = 0;
}

void sceDmacTryMemcpy(CpuContext* ctx) { sceDmacMemcpy(ctx); }

} // namespace

void register_sce_dmac(nid::NidRegistry& reg) {
    reg.register_by_name("sceDmac", "sceDmacMemcpy", &sceDmacMemcpy, true);
    reg.register_by_name("sceDmac", "sceDmacTryMemcpy", &sceDmacTryMemcpy, true);
}

} // namespace anypsp::prx
