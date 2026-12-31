#pragma once

#include "loader/elf_loader.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

// Shared ThreadMan / Kernel_Library entry points. Defined in sce_kernel.cpp so
// the Kernel_Library and InterruptManager exports operate on the same
// thread/LwMutex state as ThreadManForUser instead of duplicating stubs.

void tm_exit_game(CpuContext* ctx);
void tm_register_exit_callback(CpuContext* ctx);
/// Whether the program has said what to do when the user wants to quit, and asking it to do that.
bool tm_has_exit_callback();
/// The kernel's sceKernelCheckExitCallback, sceKernelInvokeExitCallback and sceKernelUnregisterExitCallback.
void tm_check_exit_callback(CpuContext* ctx);
void tm_invoke_exit_callback(CpuContext* ctx);
void tm_unregister_exit_callback(CpuContext* ctx);
void tm_notify_exit_callback();
void tm_get_thread_id(CpuContext* ctx);
void tm_get_tls_address(CpuContext* ctx);
void tm_check_thread_stack(CpuContext* ctx);

void tm_lock_lwmutex(CpuContext* ctx);
void tm_lock_lwmutex_cb(CpuContext* ctx);
void tm_trylock_lwmutex(CpuContext* ctx);
void tm_trylock_lwmutex_600(CpuContext* ctx);
void tm_unlock_lwmutex(CpuContext* ctx);
void tm_refer_lwmutex_status(CpuContext* ctx);

/// What the kernel knows about a loaded program or module.
struct ProgramInfo {
    std::string name;
    uint16_t attributes = 0;
    uint16_t version = 0;
    uint32_t gp = 0;
    uint32_t image_end = 0; // first address after the loaded segments
    uint32_t text_size = 0;
    uint32_t data_size = 0;
    uint32_t bss_size = 0;
    std::vector<std::pair<uint32_t, uint32_t>> segments; // address, size
    struct Import {
        std::string library;
        uint32_t nid = 0;
        uint32_t stub = 0;
    };
    struct Variable {
        std::string library;
        uint32_t nid = 0;
        uint32_t linked_to = 0; // by the recompiler
        std::vector<loader::VariableUse> uses;
    };
    struct Offer {
        std::string library;
        uint32_t nid = 0;
        uint32_t address = 0;
    };
    std::vector<Offer> offered_variables;
    std::vector<Variable> variables; // that it takes from other modules
    std::vector<Import> imports; // of a program that was not recompiled; others call directly
    uint32_t start_priority = 0x20; // of the thread that runs module_start
    uint32_t start_stack = 0x40000;
};

/// Runs a recompiled program from its module_start `entry` with real guest
/// threads until it exits, every thread has ended, or all of them are stuck.
/// Returns the status passed to sceKernelExitGameWithStatus (0 otherwise); guest failures
/// are rethrown.
int32_t run_guest_main(CpuContext* ctx, uint32_t entry, const ProgramInfo& program = {});

/// A thread that the kernel starts for a program, such as the one that runs module_start.
struct GuestThreadSpec {
    std::string name;
    uint32_t entry = 0;
    uint32_t priority = 0;
    uint32_t stack_size = 0;
    uint32_t attributes = 0;
    uint32_t gp = 0;
};

/// Runs a new thread with a copy of the arguments and waits until it ends. Returns an error
/// when it could not be created, otherwise 0 and its exit status.
uint32_t run_guest_thread_and_wait(CpuContext* ctx, const GuestThreadSpec& spec, uint32_t arg_size, uint32_t args,
                                   int32_t& exit_status);

/// Ends the calling thread, or the whole program.
void exit_guest_thread(CpuContext* ctx, uint32_t exit_status);
void exit_guest_program(CpuContext* ctx, uint32_t exit_status);

/// Starts a kernel thread that runs a host function with `argument` in $a0 and deletes itself.
/// A thread with a better priority than the caller's runs at once.
void start_kernel_thread(CpuContext* ctx, const char* name, void (*function)(CpuContext*), uint32_t argument,
                         int32_t priority, uint32_t stack_size = 0x800);
void exit_kernel_thread(CpuContext* ctx);
int32_t current_thread_priority();
uint32_t current_thread_id();
bool thread_exists(uint32_t id);
/// The first thread with this name, or 0.
uint32_t find_thread_by_name(const std::string& name);
/// Bytes between the stack pointer and the end of the current thread's stack.
uint32_t current_thread_stack_left(CpuContext* ctx);

/// Event flags for the kernel's own use. Waiting ends when any of `bits` is set; it returns 0 or
/// an error. A `timeout_us` of 0 means no timeout.
uint32_t create_kernel_flag(const char* name, uint32_t pattern);
bool kernel_flag_exists(uint32_t id, const char* name);
void delete_kernel_flag(CpuContext* ctx, uint32_t id);
void change_kernel_flag(CpuContext* ctx, uint32_t id, uint32_t pattern);
uint32_t wait_kernel_flag(CpuContext* ctx, uint32_t id, uint32_t bits, uint32_t timeout_us, bool callbacks);
void cancel_kernel_flag_waits(CpuContext* ctx, uint32_t id, uint32_t pattern);

/// SDK version the program has set, 0 before that.
uint32_t compiled_sdk_version();
void tm_set_compiled_sdk_version(CpuContext* ctx);

/// Blocks the current guest thread so others can run. Returns false when no
/// guest runtime is active (the caller then decides how to wait). Without `ctx` it uses
/// the registers of the current thread, where it changes $v0.
bool guest_delay_us(CpuContext* ctx, uint64_t usec, bool callbacks = false);

/// Blocks the current guest thread until `count` more vblanks have started. Returns
/// false when no guest runtime is active.
bool guest_wait_vblanks(CpuContext* ctx, uint32_t count, bool callbacks);

/// Blocks the current guest thread until host_now_us() reaches `time_us`. Returns at once
/// when no guest runtime is active or waiting is not allowed.
void guest_wait_until(CpuContext* ctx, uint64_t time_us);

/// Result of a guest_wait_for() attempt that has to wait.
constexpr uint32_t kGuestWouldBlock = 0xffffb10cu;

/// Calls the non-blocking `attempt` and, while it returns kGuestWouldBlock in $v0, blocks the
/// current guest thread. Waiting threads are served first in, first out, each time one calls
/// guest_reschedule(). $a0 names what is waited for: 0, or a negative number for a queue of its
/// own; queues with lower numbers are served first.
void guest_wait_for(CpuContext* ctx, void (*attempt)(CpuContext*));

/// Number of the vblank at which the current thread's last vblank wait ended.
uint32_t& guest_last_vblank();

/// True while run_guest_main() is executing a program.
bool guest_runtime_active();

/// Ends the program from one of its calls. Returns only when none runs.
void guest_end_program();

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

/// The program says that it changed code, all or $a1 bytes at $a0. Recompiled functions whose
/// code is no longer the same are not used any more.
void sceKernelIcacheInvalidateAll(CpuContext* ctx);
void sceKernelIcacheInvalidateRange(CpuContext* ctx);

/// Lets a higher-priority thread that became runnable take over.
void guest_reschedule();

/// Reserves guest user memory from the partition allocator, or returns 0.
uint32_t tm_alloc_user_memory(uint32_t size);

// True when the ThreadMan subsystem has been initialised by any handler.
bool tm_initialized();

} // namespace anypsp::prx
