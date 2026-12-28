#pragma once

#include "libs/nid/nid_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <initializer_list>

namespace anypsp::prx {

/// Argument `i` of a guest call: $a0-$t3, then the caller's stack (PSP EABI).
inline uint32_t guest_arg(const CpuContext* ctx, uint32_t i) {
    return i < 8u ? ctx->r[4u + i] : ctx->mem->read_u32(ctx->r[29] + (i - 8u) * 4u);
}

/// Calls another module's export, the way a guest PRX calls its imports.
/// Returns $v0, or 0x8002013A (library not found) when nothing implements it.
inline uint32_t call_export(CpuContext* ctx, const char* library, uint32_t nid,
                            std::initializer_list<uint32_t> args) {
    const nid::NidEntry* entry = ctx->nids ? ctx->nids->lookup(library, nid) : nullptr;
    if (!entry || !entry->implemented || !entry->handler) return 0x8002013Au;
    uint32_t reg = 4;
    for (const uint32_t arg : args) ctx->r[reg++] = arg;
    entry->handler(ctx);
    return ctx->r[2];
}

} // namespace anypsp::prx
