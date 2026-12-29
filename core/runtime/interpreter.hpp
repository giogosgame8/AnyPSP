#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>

namespace anypsp {

/// Executes a single non-branch instruction (or FPU/VFPU prefix/syscall).
void interpret_one(CpuContext* ctx, uint32_t raw, uint32_t pc);

/// Dispatches a MIPS SYSCALL code.
void handle_syscall(CpuContext* ctx, uint32_t code);

/// Runs the fallback MIPS Allegrex interpreter starting at `start_pc`.
/// Returns at a jump to a recompiled function, which it leaves in `ctx->jump_target`.
/// A jump to `back`, where the caller goes on, is a return.
void run_interpreter(CpuContext* ctx, uint32_t start_pc, uint64_t max_steps = UINT64_MAX, uint32_t back = 0);

} // namespace anypsp
