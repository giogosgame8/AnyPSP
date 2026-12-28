#pragma once

#include <array>
#include <cstdint>
#include <utility>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

// Shared ThreadMan / Kernel_Library entry points. Defined in sce_kernel.cpp so
// the Kernel_Library and InterruptManager exports operate on the same
// thread/LwMutex state as ThreadManForUser instead of duplicating stubs.

void tm_exit_game(CpuContext* ctx);
void tm_register_exit_callback(CpuContext* ctx);
void tm_get_thread_id(CpuContext* ctx);
void tm_get_tls_address(CpuContext* ctx);
void tm_check_thread_stack(CpuContext* ctx);

void tm_lock_lwmutex(CpuContext* ctx);
void tm_lock_lwmutex_cb(CpuContext* ctx);
void tm_trylock_lwmutex(CpuContext* ctx);
void tm_trylock_lwmutex_600(CpuContext* ctx);
void tm_unlock_lwmutex(CpuContext* ctx);
void tm_refer_lwmutex_status(CpuContext* ctx);

/// Runs a recompiled program from its module_start `entry` with real guest
/// threads until it exits, every thread has ended, or all of them are stuck.
/// `image_end` is the first guest address after the loaded segments. Returns the
/// status passed to sceKernelExitGameWithStatus (0 otherwise); guest failures
/// are rethrown.
int32_t run_guest_main(CpuContext* ctx, uint32_t entry, uint32_t image_end = 0);

/// Blocks the current guest thread so others can run. Returns false when no
/// guest runtime is active (the caller then decides how to wait).
bool guest_delay_us(CpuContext* ctx, uint64_t usec, bool callbacks = false);

/// Blocks the current guest thread until `count` more vblanks have started. Returns
/// false when no guest runtime is active.
bool guest_wait_vblanks(CpuContext* ctx, uint32_t count, bool callbacks);

/// Number of the vblank at which the current thread's last vblank wait ended.
uint32_t& guest_last_vblank();

/// True while run_guest_main() is executing a program.
bool guest_runtime_active();

/// True while a guest interrupt handler runs.
bool guest_in_interrupt();

/// Error for a call that may wait, or 0 when waiting is allowed: handlers, disabled
/// interrupts and a disabled dispatcher forbid it.
uint32_t guest_wait_error();

/// Calls a guest interrupt/callback handler on the current context. Registers
/// are preserved and no thread switch happens before the handler returns.
/// Returns the handler's $v0.
uint32_t call_guest_interrupt(CpuContext* ctx, uint32_t func, uint32_t a0 = 0, uint32_t a1 = 0,
                              uint32_t a2 = 0, uint32_t a3 = 0);

/// Calls a guest function with up to 12 arguments (8 in registers) on the
/// current thread, which may block in it. Other registers are preserved.
/// Returns $v0 and $v1.
std::pair<uint32_t, uint32_t> call_guest_function(CpuContext* ctx, uint32_t func, const std::array<uint32_t, 12>& args);

/// Lets a higher-priority thread that became runnable take over.
void guest_reschedule();

/// Reserves guest user memory from the partition allocator, or returns 0.
uint32_t tm_alloc_user_memory(uint32_t size);

// True when the ThreadMan subsystem has been initialised by any handler.
bool tm_initialized();

} // namespace anypsp::prx
