#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

namespace anypsp::prx {
namespace {

void sceGeListEnQueue(CpuContext* ctx) {
    ctx->r[2] = 1; // Synthetic list ID
}

void sceGeListSync(CpuContext* ctx) {
    ctx->r[2] = 0; // Completed
}

void sceGeDrawSync(CpuContext* ctx) {
    ctx->r[2] = 0; // Completed
}

void sceGeEdramGetAddr(CpuContext* ctx) {
    ctx->r[2] = VRAM_BASE; // 0x04000000
}

void sceGeEdramGetSize(CpuContext* ctx) {
    ctx->r[2] = VRAM_SIZE; // 2 MiB
}

} // namespace

void register_sce_ge(nid::NidRegistry& reg) {
    reg.register_by_name("sceGe_user", "sceGeListEnQueue", &sceGeListEnQueue, true);
    reg.register_by_name("sceGe_user", "sceGeListSync", &sceGeListSync, true);
    reg.register_by_name("sceGe_user", "sceGeDrawSync", &sceGeDrawSync, true);
    reg.register_by_name("sceGe_user", "sceGeEdramGetAddr", &sceGeEdramGetAddr, true);
    reg.register_by_name("sceGe_user", "sceGeEdramGetSize", &sceGeEdramGetSize, true);
}

} // namespace anypsp::prx
