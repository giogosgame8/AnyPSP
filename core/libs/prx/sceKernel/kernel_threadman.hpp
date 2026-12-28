#pragma once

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
void tm_check_thread_stack(CpuContext* ctx);

void tm_lock_lwmutex(CpuContext* ctx);
void tm_trylock_lwmutex(CpuContext* ctx);
void tm_trylock_lwmutex_600(CpuContext* ctx);
void tm_unlock_lwmutex(CpuContext* ctx);
void tm_refer_lwmutex_status(CpuContext* ctx);

// True when the ThreadMan subsystem has been initialised by any handler.
bool tm_initialized();

} // namespace anypsp::prx
