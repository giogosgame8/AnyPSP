#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <vector>

namespace anypsp::prx {
namespace {

// Codes from PSPSDK's public pspkerror.h (SCE_ERROR_*).
constexpr uint32_t kErrBusy = 0x80000021u;
constexpr uint32_t kErrInvalidPointer = 0x80000103u;
constexpr uint32_t kErrInvalidSize = 0x80000104u;

// As recorded by pspautotests dmac/dmactest: about 225 MB/s, and the caller only waits for
// copies from this size on.
constexpr uint32_t kBytesPerUs = 225;
constexpr uint32_t kShortestWait = 272;
uint64_t g_busy_until = 0; // the one copy channel, as in host_now_us()

void copy(CpuContext* ctx, bool wait_for_channel) {
    const uint32_t dst = ctx->r[4], src = ctx->r[5], size = ctx->r[6];
    if (size == 0) {
        ctx->r[2] = kErrInvalidSize;
        return;
    }
    if (dst == 0 || src == 0) {
        ctx->r[2] = kErrInvalidPointer;
        return;
    }
    const bool threads = guest_runtime_active();
    const uint32_t wait_error = guest_wait_error();
    while (threads && host_now_us() < g_busy_until) {
        if (!wait_for_channel || wait_error != 0) {
            ctx->r[2] = wait_for_channel ? wait_error : kErrBusy;
            return;
        }
        guest_wait_until(ctx, g_busy_until);
    }
    if (ctx->mem) {
        std::vector<uint8_t> bytes(size);
        ctx->mem->read_block(src, bytes.data(), size);
        ctx->mem->write_block(dst, bytes.data(), size);
    }
    if (threads && size >= kShortestWait) {
        const uint64_t end = host_now_us() + size / kBytesPerUs;
        g_busy_until = end;
        guest_wait_until(ctx, end);
    }
    ctx->r[2] = 0;
}

void sceDmacMemcpy(CpuContext* ctx) { copy(ctx, true); }
void sceDmacTryMemcpy(CpuContext* ctx) { copy(ctx, false); }

} // namespace

void register_sce_dmac(nid::NidRegistry& reg) {
    reg.register_by_name("sceDmac", "sceDmacMemcpy", &sceDmacMemcpy, true);
    reg.register_by_name("sceDmac", "sceDmacTryMemcpy", &sceDmacTryMemcpy, true);
}

} // namespace anypsp::prx
