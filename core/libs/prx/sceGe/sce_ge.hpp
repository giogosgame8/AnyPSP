#pragma once

#include "gpu/ge_backend.hpp"
#include "gpu/software_rasterizer.hpp"

#include <cstdint>

namespace anypsp::prx {

/// Overrides the GE backend used by sceGeListEnQueue (pass nullptr to restore default software rasterizer).
void set_ge_backend(gpu::GeBackend* backend);

/// Returns the default built-in 480x272 SoftwareGeBackend owned by sceGe.
gpu::SoftwareGeBackend& default_ge_backend();

/// Changes the handlers of a registered GE callback, for lists already using it too.
void update_ge_callback(int32_t id, uint32_t signal_func, uint32_t finish_func);

} // namespace anypsp::prx
