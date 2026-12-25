#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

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

} // namespace

void register_sce_ge(nid::NidRegistry& reg) {
    reg.register_by_name("sceGe_user", "sceGeListEnQueue", &sceGeListEnQueue);
    reg.register_by_name("sceGe_user", "sceGeListSync", &sceGeListSync);
    reg.register_by_name("sceGe_user", "sceGeDrawSync", &sceGeDrawSync);
}

} // namespace anypsp::prx
