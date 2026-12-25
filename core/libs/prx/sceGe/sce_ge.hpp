#pragma once

#include "gpu/ge_backend.hpp"
#include "gpu/software_rasterizer.hpp"

namespace anypsp::prx {

/// Overrides the GE backend used by sceGeListEnQueue (pass nullptr to restore default software rasterizer).
void set_ge_backend(gpu::GeBackend* backend);

/// Returns the default built-in 480x272 SoftwareGeBackend owned by sceGe.
gpu::SoftwareGeBackend& default_ge_backend();

} // namespace anypsp::prx
