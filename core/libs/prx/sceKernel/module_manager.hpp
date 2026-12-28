#pragma once

#include "libs/prx/sceKernel/kernel_threadman.hpp"

namespace anypsp::nid {
class NidRegistry;
}

namespace anypsp::prx {

/// Forgets all loaded modules and registers the running program as the first one.
void reset_modules(CpuContext* ctx, uint32_t entry, const ProgramInfo& program);

/// For loading functions with unknown arguments: gives an id that can be started and stopped.
void load_module_stand_in(CpuContext* ctx);

void register_module_manager(nid::NidRegistry& reg);

} // namespace anypsp::prx
