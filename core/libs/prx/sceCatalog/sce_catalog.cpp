#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

// Clean-room stub for cataloged PSP APIs awaiting full HLE implementation.
// Returns SCE_KERNEL_ERROR_NOSYS-style placeholder and is tracked as implemented=false
// in docs/dev/PROGRESS.md and docs/dev/progress-map.svg (matching AnyPS5 tracking).
void unimplemented_stub(CpuContext* ctx) { ctx->r[2] = 0x8002013Cu; }

} // namespace

void register_sce_catalog(nid::NidRegistry& /*reg*/) {
}

} // namespace anypsp::prx
