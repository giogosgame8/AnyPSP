#pragma once

#include "gpu/ge_backend.hpp"
#include "gpu/software_rasterizer.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

/// Overrides the GE backend used by sceGeListEnQueue (pass nullptr to restore default software rasterizer).
void set_ge_backend(gpu::GeBackend* backend);

/// Returns the default built-in 480x272 SoftwareGeBackend owned by sceGe.
gpu::SoftwareGeBackend& default_ge_backend();

/// Chooses between the graphics card and the CPU. The CPU draws when no card is good enough, and in
/// programs without a window. The environment variable ANYPSP_DRAW=card or cpu goes before `wanted`.
void draw_with_graphics_card(bool wanted, const std::filesystem::path& shaders = {});

/// Uses the pictures in this folder for textures, see gpu::TextureFiles, and saves the textures with `save`.
void use_texture_files(const std::filesystem::path& folder, bool save);

/// See SoftwareGeBackend::finished_drawer().
gpu::ShapeDrawer* finished_drawer(uint32_t& scale, bool smooth, const uint8_t*& vram);

/// Changes the handlers of a registered GE callback, for lists already using it too.
void update_ge_callback(int32_t id, uint32_t signal_func, uint32_t finish_func);

/// Signals and ends of lists wait here until the GE of a PSP would get there, and while the program has
/// interrupts disabled. Long lists are also continued here; `idle` means that no thread has anything to do.
bool ge_interrupt_pending(bool idle);
/// True while the GE works on something that the running thread has given it, which that thread waits for.
bool ge_draws_for_thread();
/// When the next one is due, as in host_now_us(), if there is one.
std::optional<uint64_t> next_ge_interrupt_time();
void run_ge_interrupts(CpuContext* ctx);

/// Forgets all lists and callbacks, as before a program starts.
void reset_ge();

} // namespace anypsp::prx
