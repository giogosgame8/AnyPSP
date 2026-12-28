#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/fiber.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/scheduler.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------------------------------------------------------------------------
// ThreadMan error codes. Values up to 0x800201c2 come from PSPSDK's public
// pspkerror.h; the mutex/lwmutex codes follow PPSSPP's ErrorCodes.h.
// ---------------------------------------------------------------------------
constexpr uint32_t TM_OK = 0u;
constexpr uint32_t TM_ERR_ILLEGAL_ADDR = 0x8002006au;
constexpr uint32_t TM_ERR_UNKNOWN_UID = 0x800200cbu;
constexpr uint32_t TM_ERR_NO_MEMORY = 0x80020190u;
constexpr uint32_t TM_ERR_ILLEGAL_ATTR = 0x80020191u;
constexpr uint32_t TM_ERR_ILLEGAL_PRIORITY = 0x80020193u;
constexpr uint32_t TM_ERR_ILLEGAL_STACK_SIZE = 0x80020194u;
constexpr uint32_t TM_ERR_ILLEGAL_THID = 0x80020197u;
constexpr uint32_t TM_ERR_UNKNOWN_THID = 0x80020198u;
constexpr uint32_t TM_ERR_UNKNOWN_SEMID = 0x80020199u;
constexpr uint32_t TM_ERR_UNKNOWN_EVFID = 0x8002019au;
constexpr uint32_t TM_ERR_UNKNOWN_MBXID = 0x8002019bu;
constexpr uint32_t TM_ERR_UNKNOWN_VPLID = 0x8002019cu;
constexpr uint32_t TM_ERR_UNKNOWN_FPLID = 0x8002019du;
constexpr uint32_t TM_ERR_UNKNOWN_MPPID = 0x8002019eu;
constexpr uint32_t TM_ERR_UNKNOWN_ALMID = 0x8002019fu;
constexpr uint32_t TM_ERR_UNKNOWN_TEID = 0x800201a0u;
constexpr uint32_t TM_ERR_UNKNOWN_CBID = 0x800201a1u;
constexpr uint32_t TM_ERR_DORMANT = 0x800201a2u;
constexpr uint32_t TM_ERR_NOT_DORMANT = 0x800201a4u;
constexpr uint32_t TM_ERR_CAN_NOT_WAIT = 0x800201a7u;
constexpr uint32_t TM_ERR_WAIT_TIMEOUT = 0x800201a8u;
constexpr uint32_t TM_ERR_RELEASE_WAIT = 0x800201aau;
constexpr uint32_t TM_ERR_WAIT_DELETE = 0x800201b5u;
constexpr uint32_t TM_ERR_SEMA_ZERO = 0x800201adu;
constexpr uint32_t TM_ERR_SEMA_OVF = 0x800201aeu;
constexpr uint32_t TM_ERR_EVF_COND = 0x800201afu;
constexpr uint32_t TM_ERR_MBX_NOMSG = 0x800201b2u;
constexpr uint32_t TM_ERR_MPP_FULL = 0x800201b3u;
constexpr uint32_t TM_ERR_MPP_EMPTY = 0x800201b4u;
constexpr uint32_t TM_ERR_ILLEGAL_MEMBLOCK = 0x800201b6u;
constexpr uint32_t TM_ERR_ILLEGAL_COUNT = 0x800201bdu;
constexpr uint32_t TM_ERR_UNKNOWN_VTID = 0x800201beu;
constexpr uint32_t TM_ERR_MUTEX_NOT_FOUND = 0x800201c3u;
constexpr uint32_t TM_ERR_MUTEX_LOCKED = 0x800201c4u;
constexpr uint32_t TM_ERR_MUTEX_UNLOCKED = 0x800201c5u;
constexpr uint32_t TM_ERR_MUTEX_LOCK_OVERFLOW = 0x800201c6u;
constexpr uint32_t TM_ERR_MUTEX_UNLOCK_UNDERFLOW = 0x800201c7u;
constexpr uint32_t TM_ERR_LWMUTEX_NOT_FOUND = 0x800201cau;
constexpr uint32_t TM_ERR_LWMUTEX_LOCKED = 0x800201cbu;
constexpr uint32_t TM_ERR_LWMUTEX_UNLOCKED = 0x800201ccu;
constexpr uint32_t TM_ERR_LWMUTEX_LOCK_OVERFLOW = 0x800201cdu;
constexpr uint32_t TM_ERR_LWMUTEX_UNLOCK_UNDERFLOW = 0x800201ceu;
constexpr uint32_t TM_ERR_LWMUTEX_RECURSIVE = 0x800201cfu;

// Thread status values (PSP_THREAD_*).
constexpr int32_t TM_THREAD_RUNNING = 1;
constexpr int32_t TM_THREAD_READY = 2;
constexpr int32_t TM_THREAD_WAITING = 4;
constexpr int32_t TM_THREAD_SUSPEND = 8;
constexpr int32_t TM_THREAD_STOPPED = 16;
constexpr int32_t TM_THREAD_KILLED = 32;

// Mutex attribute: allow recursive locking (PSP_MUTEX_ATTR_ALLOW_RECURSIVE).
constexpr uint32_t TM_MUTEX_ATTR_RECURSIVE = 0x200u;
// Event flag wait modes.
constexpr uint32_t TM_EVENT_WAITOR = 0x1u;
constexpr uint32_t TM_EVENT_WAITCLEAR = 0x20u;

// Wait types reported by ReferThreadStatus/ReferThreadRunStatus.
constexpr int32_t TM_WAIT_NONE = 0;
constexpr int32_t TM_WAIT_SLEEP = 1;
constexpr int32_t TM_WAIT_DELAY = 2;
constexpr int32_t TM_WAIT_SEMA = 3;
constexpr int32_t TM_WAIT_EVENTFLAG = 4;
constexpr int32_t TM_WAIT_MBX = 5;
constexpr int32_t TM_WAIT_VPL = 6;
constexpr int32_t TM_WAIT_FPL = 7;
constexpr int32_t TM_WAIT_MPP = 8;
constexpr int32_t TM_WAIT_THREAD_END = 9;
constexpr int32_t TM_WAIT_EVENTHANDLER = 10;
constexpr int32_t TM_WAIT_MUTEX = 13;

// ---------------------------------------------------------------------------
// Guest memory / clock helpers
// ---------------------------------------------------------------------------
inline bool tm_readable(CpuContext* ctx, uint32_t addr, size_t size) {
    if (!ctx->mem || addr == 0) return false;
    try {
        (void)ctx->mem->host_ptr(addr, size);
        return true;
    } catch (const MemoryAccessError&) {
        return false;
    }
}

inline uint32_t tm_u32(CpuContext* ctx, uint32_t addr) {
    if (!tm_readable(ctx, addr, 4)) return 0u;
    try {
        return ctx->mem->read_u32(addr);
    } catch (const MemoryAccessError&) {
        return 0u;
    }
}

inline void tm_put(CpuContext* ctx, uint32_t base, uint32_t off, uint32_t value) {
    if (!tm_readable(ctx, base + off, 4)) return;
    try {
        ctx->mem->write_u32(base + off, value);
    } catch (const MemoryAccessError&) {
    }
}

std::string tm_name(CpuContext* ctx, uint32_t addr) {
    if (!tm_readable(ctx, addr, 1)) return {};
    std::string out;
    for (uint32_t i = 0; i < 31u; ++i) {
        if (!tm_readable(ctx, addr + i, 1)) break;
        const uint8_t c = ctx->mem->read_u8(addr + i);
        if (c == 0) break;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

void tm_put_name(CpuContext* ctx, uint32_t base, uint32_t off, const std::string& name) {
    if (!tm_readable(ctx, base + off, 32)) return;
    char buf[32] = {};
    std::strncpy(buf, name.c_str(), sizeof(buf) - 1);
    try {
        ctx->mem->write_block(base + off, buf, sizeof(buf));
    } catch (const MemoryAccessError&) {
    }
}

uint64_t tm_now_us() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

uint64_t tm_sys_us() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

uint64_t tm_read_clock(CpuContext* ctx, uint32_t addr) {
    if (!tm_readable(ctx, addr, 8)) return 0;
    return static_cast<uint64_t>(tm_u32(ctx, addr)) |
           (static_cast<uint64_t>(tm_u32(ctx, addr + 4)) << 32);
}

void tm_write_clock(CpuContext* ctx, uint32_t addr, uint64_t value) {
    tm_put(ctx, addr, 0, static_cast<uint32_t>(value & 0xffffffffu));
    tm_put(ctx, addr, 4, static_cast<uint32_t>(value >> 32));
}

void tm_write_wide(CpuContext* ctx, uint64_t value) {
    ctx->r[2] = static_cast<uint32_t>(value & 0xffffffffu);
    ctx->r[3] = static_cast<uint32_t>(value >> 32);
}

void tm_sleep_us(uint64_t usec) {
    if (usec > 0 && usec <= 100000ull) {
        std::this_thread::sleep_for(std::chrono::microseconds(usec));
    }
}

// ---------------------------------------------------------------------------
// Thread state. g_scheduler keeps the entry point/stack for guest dispatch and
// this table keeps the ThreadMan-visible lifecycle and accounting fields.
// ---------------------------------------------------------------------------
Scheduler g_scheduler;
std::unordered_map<int32_t, struct ThreadState> g_threads;
int32_t g_current_thread = 1;
int32_t g_root_thread = 1; // the module_start thread
int32_t g_dispatch_disabled = 0;

struct ThreadState {
    int32_t uid = 0;
    std::string name;
    uint32_t entry = 0;
    uint32_t stack_addr = 0;
    uint32_t stack_size = 0;
    uint32_t stack_free = 0;
    uint32_t attr = 0;
    int32_t init_priority = 32;
    int32_t priority = 32;
    int32_t status = TM_THREAD_STOPPED;
    int32_t exit_status = 0;
    int32_t wait_type = TM_WAIT_NONE;
    int32_t wait_id = 0;
    int32_t wakeup_count = 0;
    bool suspended = false;
    bool started = false;
    uint64_t run_clocks = 0;
};

void ensure_tm() {
    if (!g_threads.empty()) {
        return;
    }
    const int32_t main_uid = g_scheduler.create_thread("main", 0u, 32, 0x80000u);
    ThreadState main_thread;
    main_thread.uid = main_uid;
    main_thread.name = "main";
    main_thread.attr = 0x80000000u;
    main_thread.init_priority = 32;
    main_thread.priority = 32;
    main_thread.status = TM_THREAD_RUNNING;
    main_thread.stack_addr = 0x09F00000u;
    main_thread.stack_size = 0x80000u;
    main_thread.stack_free = 0x80000u;
    g_threads[main_thread.uid] = main_thread;
    g_current_thread = main_thread.uid;
    g_root_thread = main_thread.uid;
}

ThreadState& current_thread() {
    ensure_tm();
    auto it = g_threads.find(g_current_thread);
    if (it == g_threads.end()) {
        it = g_threads.find(g_root_thread);
    }
    return it->second;
}

// ---------------------------------------------------------------------------
// Guest thread runtime. run_guest_main() turns it on for recompiled programs:
// every guest thread gets its own CpuContext, guest stack and host fiber, and
// the highest-priority runnable thread executes until it blocks, exits or wakes
// a higher-priority thread. A blocked thread keeps a non-blocking attempt of its
// call and retries it after any state change, so waking needs no per-object
// wait queues. Handlers called without run_guest_main() (unit tests) keep the
// single-threaded behavior.
// ---------------------------------------------------------------------------
struct GuestExit {};       // unwinds the whole program
struct GuestThreadExit {}; // unwinds the current guest thread

// Internal result of a non-blocking attempt; never visible to the guest.
constexpr uint32_t TM_WOULD_BLOCK = 0xffffb10cu;

struct GuestTask {
    CpuContext* ctx = nullptr;
    std::unique_ptr<CpuContext> owned_ctx;
    std::unique_ptr<Fiber> fiber;
    bool done = false;
    bool blocked = false;
    bool released = false;
    uint64_t polled_generation = 0;
    uint64_t ready_order = 0;
    std::optional<uint64_t> deadline;
};

bool g_guest_running = false;
bool g_guest_exiting = false;
bool g_guest_stalled = false;
int32_t g_guest_exit_status = 0;
std::exception_ptr g_guest_failure;
uint64_t g_wake_generation = 1;
uint64_t g_ready_counter = 0;
uint32_t g_heap_cursor = 0x09000000u; // grows up
uint32_t g_heap_top = 0x09F00000u;    // guest thread stacks grow down
std::vector<std::pair<uint32_t, uint32_t>> g_free_stacks;

// Never destroyed: std::exit() may run on one of these fibers' stacks.
std::unordered_map<int32_t, std::unique_ptr<GuestTask>>& guest_tasks() {
    static auto* tasks = new std::unordered_map<int32_t, std::unique_ptr<GuestTask>>();
    return *tasks;
}
std::vector<std::unique_ptr<GuestTask>>& dead_tasks() {
    static auto* tasks = new std::vector<std::unique_ptr<GuestTask>>();
    return *tasks;
}

GuestTask* guest_task(int32_t uid) {
    if (!g_guest_running) return nullptr;
    auto it = guest_tasks().find(uid);
    return it == guest_tasks().end() ? nullptr : it->second.get();
}

void fire_pending_callbacks(CpuContext* ctx);
void run_due_alarms();
std::optional<uint64_t> next_alarm_time();

uint32_t would_block(uint32_t single_threaded_result) {
    return g_guest_running ? TM_WOULD_BLOCK : single_threaded_result;
}

/// Best runnable thread with a priority value below `limit`, or 0.
int32_t pick_guest_thread(int32_t limit = INT32_MAX) {
    int32_t best = 0;
    int32_t best_priority = limit;
    uint64_t best_order = 0;
    const uint64_t now = tm_now_us();
    for (const auto& [uid, task] : guest_tasks()) {
        if (task->done) continue;
        const auto info = g_threads.find(uid);
        if (info == g_threads.end() || info->second.suspended) continue;
        if (task->blocked && !task->released && task->polled_generation == g_wake_generation &&
            !(task->deadline && *task->deadline <= now)) {
            continue;
        }
        const int32_t priority = info->second.priority;
        if (priority < best_priority ||
            (best != 0 && priority == best_priority && task->ready_order < best_order)) {
            best = uid;
            best_priority = priority;
            best_order = task->ready_order;
        }
    }
    return best;
}

/// Like pick_guest_thread, but sleeps until the next timeout if all threads wait.
int32_t wait_for_guest_thread() {
    for (;;) {
        run_due_alarms();
        if (const int32_t uid = pick_guest_thread()) return uid;
        std::optional<uint64_t> next = next_alarm_time();
        if (!g_dispatch_disabled && has_sub_interrupt_handler(kVblankInterrupt)) {
            const uint64_t wait = us_until_vblank();
            if (wait == 0) {
                service_vblanks(guest_tasks().at(g_root_thread)->ctx);
                ++g_wake_generation;
                continue;
            }
            const uint64_t vblank = tm_now_us() + wait;
            if (!next || vblank < *next) next = vblank;
        }
        for (const auto& [uid, task] : guest_tasks()) {
            const auto info = g_threads.find(uid);
            if (task->done || !task->deadline || info == g_threads.end() || info->second.suspended) continue;
            if (!next || *task->deadline < *next) next = task->deadline;
        }
        if (!next) return 0;
        const uint64_t now = tm_now_us();
        if (*next > now) std::this_thread::sleep_for(std::chrono::microseconds(*next - now));
    }
}

void switch_guest_thread(int32_t uid) {
    if (uid != g_current_thread) {
        GuestTask& from = *guest_tasks().at(g_current_thread);
        GuestTask& to = *guest_tasks().at(uid);
        const auto info = g_threads.find(uid);
        if (info != g_threads.end() && !to.done) info->second.status = TM_THREAD_RUNNING;
        g_current_thread = uid;
        Fiber::switch_to(*from.fiber, *to.fiber);
        dead_tasks().clear(); // safe: this fiber is not one of them
    } else if (const auto info = g_threads.find(uid); info != g_threads.end()) {
        info->second.status = TM_THREAD_RUNNING;
    }
    if (g_current_thread == g_root_thread && (g_guest_exiting || g_guest_stalled)) throw GuestExit{};
}

/// Runs whichever thread is next. The root fiber takes over if nothing can run.
void run_next_guest_thread() {
    int32_t next = g_guest_exiting ? 0 : wait_for_guest_thread();
    if (next == 0) {
        g_guest_stalled = !g_guest_exiting;
        next = g_root_thread;
    }
    switch_guest_thread(next);
}

void block_guest_thread(std::optional<uint64_t> deadline, int32_t wait_type, int32_t wait_id) {
    GuestTask& task = *guest_task(g_current_thread);
    auto& info = current_thread();
    info.status = TM_THREAD_WAITING;
    info.wait_type = wait_type;
    info.wait_id = wait_id;
    task.blocked = true;
    task.deadline = deadline;
    task.polled_generation = g_wake_generation;
    task.ready_order = ++g_ready_counter;
    run_next_guest_thread();
    task.blocked = false;
    task.deadline.reset();
    auto& resumed = current_thread();
    resumed.wait_type = TM_WAIT_NONE;
    resumed.wait_id = 0;
}

/// Records a state change and lets a higher-priority thread react to it. Must be
/// the last thing a handler does: other guest threads may run before it returns.
void guest_wake() {
    ++g_wake_generation;
    if (!g_guest_running || g_dispatch_disabled) return;
    run_due_alarms();
    GuestTask* self = guest_task(g_current_thread);
    if (!self || self->done) return;
    if (const int32_t next = pick_guest_thread(current_thread().priority)) {
        current_thread().status = TM_THREAD_READY;
        switch_guest_thread(next);
    }
}

/// Moves the current thread behind its equal-priority peers.
void guest_yield() {
    if (!g_guest_running || g_dispatch_disabled) return;
    guest_task(g_current_thread)->ready_order = ++g_ready_counter;
    current_thread().status = TM_THREAD_READY;
    run_next_guest_thread();
}

bool is_unknown_object_error(uint32_t code) {
    return (code >= TM_ERR_UNKNOWN_THID && code <= TM_ERR_UNKNOWN_CBID) ||
           code == TM_ERR_MUTEX_NOT_FOUND || code == TM_ERR_LWMUTEX_NOT_FOUND;
}

/// Repeats the non-blocking `attempt` until it succeeds, fails, times out or is
/// released. `timeout_reg` holds a pointer to microseconds (0 = no timeout).
void guest_wait(CpuContext* ctx, void (*attempt)(CpuContext*), size_t timeout_reg,
                int32_t wait_type, bool callbacks = false) {
    const auto args = ctx->r;
    if (g_guest_running && callbacks) fire_pending_callbacks(ctx);
    attempt(ctx);
    if (ctx->r[2] != TM_WOULD_BLOCK) return;
    if (g_dispatch_disabled) {
        ctx->r[2] = TM_ERR_CAN_NOT_WAIT;
        return;
    }
    const uint32_t timeout_addr = timeout_reg ? args[timeout_reg] : 0u;
    std::optional<uint64_t> deadline;
    if (timeout_addr != 0) deadline = tm_now_us() + tm_u32(ctx, timeout_addr);
    for (;;) {
        block_guest_thread(deadline, wait_type, static_cast<int32_t>(args[4]));
        ctx->r = args;
        GuestTask& task = *guest_task(g_current_thread);
        if (task.released) {
            task.released = false;
            ctx->r[2] = TM_ERR_RELEASE_WAIT;
            break;
        }
        if (callbacks) fire_pending_callbacks(ctx);
        attempt(ctx);
        if (ctx->r[2] != TM_WOULD_BLOCK) {
            // The object existed when the wait began, so it was deleted meanwhile.
            if (is_unknown_object_error(ctx->r[2])) ctx->r[2] = TM_ERR_WAIT_DELETE;
            break;
        }
        if (deadline && tm_now_us() >= *deadline) {
            ctx->r[2] = TM_ERR_WAIT_TIMEOUT;
            break;
        }
    }
    if (deadline) {
        const uint64_t now = tm_now_us();
        tm_put(ctx, timeout_addr, 0, *deadline > now ? static_cast<uint32_t>(*deadline - now) : 0u);
    }
}

/// Suspends the current guest thread for `usec`. Returns false outside the
/// guest runtime so the caller can fall back to a host sleep.
bool guest_sleep(CpuContext* ctx, uint64_t usec, bool callbacks) {
    if (!g_guest_running || g_dispatch_disabled) return false;
    const uint64_t deadline = tm_now_us() + usec;
    do {
        if (callbacks) fire_pending_callbacks(ctx);
        block_guest_thread(deadline, TM_WAIT_DELAY, 0);
        GuestTask& task = *guest_task(g_current_thread);
        if (std::exchange(task.released, false)) break;
    } while (tm_now_us() < deadline);
    return true;
}

void guest_exit() {
    if (g_guest_running) throw GuestExit{};
}
void guest_thread_exit() {
    if (g_guest_running) throw GuestThreadExit{};
}

uint32_t guest_alloc_stack(uint32_t size) {
    for (auto it = g_free_stacks.begin(); it != g_free_stacks.end(); ++it) {
        if (it->second != size) continue;
        const uint32_t addr = it->first;
        g_free_stacks.erase(it);
        return addr;
    }
    if (g_heap_top < g_heap_cursor || size > g_heap_top - g_heap_cursor) return 0;
    g_heap_top -= size;
    return g_heap_top;
}

void guest_release_thread(const ThreadState& t) {
    if (!g_guest_running || t.uid == g_root_thread) return;
    if (t.stack_addr == g_heap_top) {
        g_heap_top += t.stack_size;
    } else {
        g_free_stacks.emplace_back(t.stack_addr, t.stack_size);
    }
}

void guest_kill_thread(int32_t uid) {
    if (!g_guest_running || uid == g_root_thread || uid == g_current_thread) return;
    guest_tasks().erase(uid);
}

/// Body of a guest thread's fiber. Ends by switching away for good.
void run_guest_thread(int32_t uid, uint32_t entry) {
    CpuContext* ctx = guest_task(uid)->ctx;
    try {
        anypsp::dispatch(ctx, entry);
        // Returning from the entry point is the same as sceKernelExitThread(v0).
        if (auto it = g_threads.find(uid); it != g_threads.end()) {
            it->second.exit_status = static_cast<int32_t>(ctx->r[2]);
        }
    } catch (const GuestThreadExit&) {
    } catch (const GuestExit&) {
        g_guest_exiting = true;
    } catch (const std::exception&) {
        g_guest_failure = std::current_exception();
        g_guest_exiting = true;
        // Report the failing thread's registers from the generated main().
        CpuContext& root = *guest_tasks().at(g_root_thread)->ctx;
        root.r = ctx->r;
        root.pc = ctx->pc;
        root.call_stack = ctx->call_stack;
    }
    if (auto it = g_threads.find(uid); it != g_threads.end()) {
        it->second.status = TM_THREAD_STOPPED;
        it->second.wait_type = TM_WAIT_NONE;
    }
    auto node = guest_tasks().extract(uid);
    GuestTask& self = *node.mapped();
    self.done = true;
    dead_tasks().push_back(std::move(node.mapped()));
    ++g_wake_generation;
    int32_t next = g_guest_exiting ? 0 : wait_for_guest_thread();
    if (next == 0) {
        g_guest_stalled = !g_guest_exiting;
        next = g_root_thread;
    }
    if (const auto info = g_threads.find(next); info != g_threads.end() && !guest_tasks().at(next)->done) {
        info->second.status = TM_THREAD_RUNNING;
    }
    g_current_thread = next;
    Fiber::switch_to(*self.fiber, *guest_tasks().at(next)->fiber);
}

void guest_start_thread(CpuContext* ctx, ThreadState& t, uint32_t arglen, uint32_t argp) {
    auto task = std::make_unique<GuestTask>();
    task->owned_ctx = std::make_unique<CpuContext>();
    CpuContext& c = *task->owned_ctx;
    task->ctx = &c;
    c.mem = ctx->mem;
    c.nids = ctx->nids;
    c.dispatch_table = ctx->dispatch_table;
    c.diagnostics = ctx->diagnostics;
    c.strict_mode = ctx->strict_mode;
    // The kernel copies the argument block to the new stack, because the caller
    // usually passes a pointer into its own frame.
    uint32_t sp = t.stack_addr + t.stack_size;
    if (arglen != 0 && argp != 0 && arglen < t.stack_size / 2u && tm_readable(ctx, argp, arglen)) {
        std::vector<uint8_t> args(arglen);
        ctx->mem->read_block(argp, args.data(), arglen);
        sp -= (arglen + 15u) & ~15u;
        ctx->mem->write_block(sp, args.data(), arglen);
        c.r[5] = sp;
    }
    c.r[4] = arglen;
    c.r[28] = ctx->r[28];
    c.r[29] = sp - 64u;
    c.r[31] = 0u;
    c.pc = t.entry;
    task->ready_order = ++g_ready_counter;
    const int32_t uid = t.uid;
    const uint32_t entry = t.entry;
    task->fiber = std::make_unique<Fiber>([uid, entry] { run_guest_thread(uid, entry); });
    t.status = TM_THREAD_READY;
    t.started = true;
    t.exit_status = 0;
    t.priority = t.init_priority;
    t.wakeup_count = 0;
    guest_tasks()[uid] = std::move(task);
}

// ---------------------------------------------------------------------------
// ThreadMan resources
// ---------------------------------------------------------------------------
struct SemaState {
    std::string name;
    uint32_t attr = 0;
    int32_t init_count = 0;
    int32_t count = 0;
    int32_t max_count = 1;
    int32_t num_wait = 0;
};

struct EventFlagState {
    std::string name;
    uint32_t attr = 0;
    uint32_t init_pattern = 0;
    uint32_t pattern = 0;
    int32_t num_wait = 0;
};

struct MutexState {
    std::string name;
    uint32_t attr = 0;
    int32_t init_count = 0;
    int32_t count = 0;
    int32_t owner = 0;
    int32_t num_wait = 0;
};

struct LwMutexState {
    std::string name;
    uint32_t workarea = 0;
    uint32_t attr = 0;
    int32_t lock_level = 0;
    int32_t lock_thread = 0;
    int32_t uid = 0;
};

struct VTimerState {
    std::string name;
    bool active = false;
    uint64_t base = 0;
    uint64_t current = 0;
    uint64_t schedule = 0;
    uint32_t handler = 0;
    uint32_t common = 0;
};

struct AlarmState {
    uint32_t handler = 0;
    uint32_t common = 0;
    uint64_t schedule = 0;
    bool active = true;
};

struct MsgPipeState {
    std::string name;
    uint32_t attr = 0;
    uint32_t buf_size = 0;
    std::vector<uint8_t> data;
};

struct FplState {
    std::string name;
    uint32_t attr = 0;
    uint32_t block_size = 0;
    uint32_t num_blocks = 0;
    uint32_t base = 0;
    std::vector<uint32_t> free_blocks;
};

struct VplState {
    std::string name;
    uint32_t attr = 0;
    uint32_t base = 0;
    uint32_t size = 0;
    std::vector<std::pair<uint32_t, uint32_t>> free_blocks;
    // Allocated blocks keyed by base address, storing the rounded length so
    // FreeVpl (which does not receive a size) can return the correct extent.
    std::vector<std::pair<uint32_t, uint32_t>> allocations;
};

struct MbxState {
    std::string name;
    uint32_t attr = 0;
    std::vector<uint32_t> messages;
};

struct ThreadEventHandlerState {
    std::string name;
    int32_t thread_id = 0;
    int32_t mask = 0;
    uint32_t handler = 0;
    uint32_t common = 0;
};

int32_t g_next_sema = 1;
int32_t g_next_eflag = 1;
int32_t g_next_mem = 1;
int32_t g_next_mutex_id = 1;
int32_t g_next_lwmutex_uid = 1;
int32_t g_next_vtimer_id = 1;
int32_t g_next_alarm_id = 1;
int32_t g_next_fpl_id = 1;
int32_t g_next_vpl_id = 1;
int32_t g_next_mbx_id = 1;
int32_t g_next_msgpipe_id = 1;
int32_t g_next_teh_id = 1;

std::unordered_map<int32_t, SemaState> g_semas;
std::unordered_map<int32_t, EventFlagState> g_eflags;
std::unordered_map<int32_t, MutexState> g_mutexes;
std::unordered_map<uint32_t, LwMutexState> g_lwmutexes;
std::unordered_map<int32_t, VTimerState> g_vtimers;
std::unordered_map<int32_t, AlarmState> g_alarms;
std::unordered_map<int32_t, MsgPipeState> g_msgpipes;
std::unordered_map<int32_t, FplState> g_fpls;
std::unordered_map<int32_t, VplState> g_vpls;
std::unordered_map<int32_t, MbxState> g_mbxs;
std::unordered_map<int32_t, ThreadEventHandlerState> g_thread_event_handlers;
std::unordered_map<int32_t, uint32_t> g_mem_blocks;
std::unordered_map<int32_t, uint32_t> g_mem_block_sizes;
std::map<uint32_t, uint32_t> g_heap_holes; // freed ranges below g_heap_cursor, never adjacent

/// First fit among the freed ranges, then above the cursor. Returns 0 when full.
uint32_t take_heap(uint32_t size) {
    for (auto it = g_heap_holes.begin(); it != g_heap_holes.end(); ++it) {
        const auto [addr, length] = *it;
        if (length < size) continue;
        g_heap_holes.erase(it);
        if (length > size) g_heap_holes[addr + size] = length - size;
        return addr;
    }
    if (g_heap_cursor >= g_heap_top || size > g_heap_top - g_heap_cursor) return 0;
    const uint32_t addr = g_heap_cursor;
    g_heap_cursor += size;
    return addr;
}
void give_heap(uint32_t addr, uint32_t size) {
    auto next = g_heap_holes.lower_bound(addr);
    if (next != g_heap_holes.end() && addr + size == next->first) {
        size += next->second;
        next = g_heap_holes.erase(next);
    }
    if (next != g_heap_holes.begin()) {
        const auto before = std::prev(next);
        if (before->first + before->second == addr) {
            addr = before->first;
            size += before->second;
            g_heap_holes.erase(before);
        }
    }
    if (addr + size == g_heap_cursor) g_heap_cursor = addr;
    else g_heap_holes[addr] = size;
}

template <typename Map>
auto tm_find(Map& map, int32_t id) {
    return map.find(id);
}

// ---------------------------------------------------------------------------
// LoadExecForUser
// ---------------------------------------------------------------------------
void sceKernelExitGame(CpuContext* ctx) {
    ctx->halted = true;
    ctx->r[2] = TM_OK;
    guest_exit();
}

void sceKernelLoadExec(CpuContext* ctx) {
    ensure_tm();
    ctx->halted = true;
    ctx->r[2] = TM_OK;
    guest_exit();
}

// ---------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------
void sceKernelCreateThread(CpuContext* ctx) {
    ensure_tm();
    const std::string name = tm_name(ctx, ctx->r[4]);
    const uint32_t entry = ctx->r[5];
    const int32_t prio = static_cast<int32_t>(ctx->r[6]);
    const uint32_t stack_size = ctx->r[7];
    const uint32_t attr = ctx->r[8];
    if (entry == 0 || prio < 8 || prio > 119) {
        ctx->r[2] = TM_ERR_ILLEGAL_PRIORITY;
        return;
    }
    if (stack_size < 0x200u || stack_size > 0x04000000u || (stack_size & 0xffu) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_STACK_SIZE;
        return;
    }
    const int32_t uid = g_scheduler.create_thread(name, entry, prio, stack_size);
    ThreadState t;
    t.uid = uid;
    t.name = name;
    t.entry = entry;
    t.stack_size = stack_size;
    t.stack_free = stack_size;
    t.attr = attr;
    t.init_priority = prio;
    t.priority = prio;
    t.status = TM_THREAD_STOPPED;
    t.stack_addr = (uid > 0 && static_cast<uint32_t>(uid) < 64u)
                       ? (0x09F00000u - static_cast<uint32_t>(uid) * 0x40000u)
                       : 0x09000000u;
    if (g_guest_running) {
        t.stack_addr = guest_alloc_stack(stack_size);
        if (t.stack_addr == 0) {
            ctx->r[2] = TM_ERR_NO_MEMORY;
            return;
        }
    }
    g_threads[uid] = t;
    ctx->r[2] = static_cast<uint32_t>(uid);
}

void sceKernelStartThread(CpuContext* ctx) {
    ensure_tm();
    static int g_thread_depth = 0;
    const int32_t thid = static_cast<int32_t>(ctx->r[4]);
    const uint32_t arglen = ctx->r[5];
    const uint32_t argp = ctx->r[6];
    auto it = g_threads.find(thid);
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    if (it->second.status != TM_THREAD_STOPPED) {
        ctx->r[2] = TM_ERR_NOT_DORMANT;
        return;
    }
    if (g_guest_running) {
        guest_start_thread(ctx, it->second, arglen, argp);
        ctx->r[2] = TM_OK;
        guest_wake();
        return;
    }
    const auto* ti = g_scheduler.find_thread(thid);
    if (ti && ti->entry_addr != 0 && ctx->dispatch_table && g_thread_depth == 0) {
        const auto saved_r = ctx->r;
        const uint32_t saved_pc = ctx->pc;
        const bool saved_halted = ctx->halted;
        const int32_t prev_thread = g_current_thread;
        const uint64_t started_at = tm_now_us();
        g_current_thread = thid;
        it->second.status = TM_THREAD_RUNNING;
        it->second.started = true;
        it->second.exit_status = 0;
        ++g_thread_depth;
        ctx->r[4] = arglen;
        ctx->r[5] = argp;
        ctx->r[29] = 0x09F7FFC0u; // dedicated main thread stack
        ctx->r[31] = 0u;
        ctx->pc = ti->entry_addr;
        try {
            anypsp::dispatch(ctx, ti->entry_addr);
        } catch (const std::exception&) {
            --g_thread_depth;
            g_current_thread = prev_thread;
            throw;
        }
        ctx->r = saved_r;
        ctx->pc = saved_pc;
        ctx->halted = saved_halted;
        g_current_thread = prev_thread;
        --g_thread_depth;
        auto post = g_threads.find(thid);
        if (post != g_threads.end()) {
            post->second.run_clocks += tm_now_us() - started_at;
            if (post->second.status == TM_THREAD_RUNNING) {
                post->second.status = TM_THREAD_STOPPED;
            }
        }
    }
    ctx->r[2] = TM_OK;
}

void sceKernelDeleteThread(CpuContext* ctx) {
    ensure_tm();
    const int32_t thid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_threads.find(thid);
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    if (thid == g_current_thread || it->second.status == TM_THREAD_RUNNING ||
        it->second.status == TM_THREAD_READY) {
        ctx->r[2] = TM_ERR_NOT_DORMANT;
        return;
    }
    guest_release_thread(it->second);
    g_threads.erase(it);
    ctx->r[2] = TM_OK;
}

void sceKernelTerminateThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    if (g_guest_running && it->first == g_current_thread) {
        ctx->r[2] = TM_ERR_ILLEGAL_THID;
        return;
    }
    guest_kill_thread(it->first);
    it->second.status = TM_THREAD_STOPPED;
    it->second.exit_status = 0;
    it->second.wait_type = TM_WAIT_NONE;
    it->second.wait_id = 0;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelTerminateDeleteThread(CpuContext* ctx) {
    ensure_tm();
    const int32_t thid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_threads.find(thid);
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    if (thid == g_current_thread) {
        ctx->r[2] = TM_ERR_NOT_DORMANT;
        return;
    }
    guest_kill_thread(thid);
    guest_release_thread(it->second);
    g_threads.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelExitThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(g_current_thread);
    if (it != g_threads.end()) {
        it->second.exit_status = static_cast<int32_t>(ctx->r[4]);
        it->second.status = TM_THREAD_STOPPED;
        it->second.wait_type = TM_WAIT_NONE;
    }
    ctx->r[2] = TM_OK;
    guest_thread_exit();
    if (g_current_thread == g_root_thread) {
        ctx->halted = true;
    }
}

void sceKernelExitDeleteThread(CpuContext* ctx) {
    ensure_tm();
    const int32_t cur = g_current_thread;
    auto it = g_threads.find(cur);
    if (it != g_threads.end()) {
        it->second.exit_status = static_cast<int32_t>(ctx->r[4]);
        it->second.status = TM_THREAD_STOPPED;
        if (cur != g_root_thread) {
            guest_release_thread(it->second);
            g_threads.erase(it);
        }
    }
    ctx->r[2] = TM_OK;
    guest_thread_exit();
    if (cur == g_root_thread) {
        ctx->halted = true;
    }
}

void wait_thread_end_try(CpuContext* ctx) {
    ensure_tm();
    const int32_t thid = static_cast<int32_t>(ctx->r[4]);
    auto it = g_threads.find(thid);
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    if (it->second.status != TM_THREAD_STOPPED) {
        ctx->r[2] = would_block(TM_ERR_WAIT_TIMEOUT);
        return;
    }
    ctx->r[2] = static_cast<uint32_t>(it->second.exit_status);
}

void sceKernelWaitThreadEnd(CpuContext* ctx) { guest_wait(ctx, &wait_thread_end_try, 5, TM_WAIT_THREAD_END); }

void sceKernelWaitThreadEndCB(CpuContext* ctx) { guest_wait(ctx, &wait_thread_end_try, 5, TM_WAIT_THREAD_END, true); }

void sceKernelGetThreadId(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = static_cast<uint32_t>(g_current_thread);
}

void sleep_thread_try(CpuContext* ctx) {
    ensure_tm();
    auto& cur = current_thread();
    if (cur.wakeup_count > 0) {
        --cur.wakeup_count;
    } else {
        cur.wait_type = TM_WAIT_SLEEP;
        ctx->r[2] = would_block(TM_OK);
        return;
    }
    ctx->r[2] = TM_OK;
}

void sceKernelSleepThread(CpuContext* ctx) { guest_wait(ctx, &sleep_thread_try, 0, TM_WAIT_SLEEP); }

void sceKernelSleepThreadCB(CpuContext* ctx) { guest_wait(ctx, &sleep_thread_try, 0, TM_WAIT_SLEEP, true); }

void sceKernelWakeupThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    auto& t = it->second;
    if (t.wakeup_count < 0x7fffffff) {
        ++t.wakeup_count;
    }
    if (t.status == TM_THREAD_WAITING && t.wait_type == TM_WAIT_SLEEP) {
        t.status = TM_THREAD_READY;
        t.wait_type = TM_WAIT_NONE;
    }
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelWakeupThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    const int32_t previous = it->second.wakeup_count;
    it->second.wakeup_count = 0;
    ctx->r[2] = static_cast<uint32_t>(previous);
}

void sceKernelSuspendThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    it->second.suspended = true;
    it->second.status = TM_THREAD_SUSPEND;
    ctx->r[2] = TM_OK;
}

void sceKernelResumeThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    if (it->second.suspended) {
        it->second.suspended = false;
        it->second.status = TM_THREAD_READY;
    }
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReleaseWaitThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    if (it->second.status != TM_THREAD_WAITING) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    if (auto* task = guest_task(it->first)) task->released = true;
    it->second.wait_type = TM_WAIT_NONE;
    it->second.wait_id = 0;
    it->second.status = TM_THREAD_READY;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelChangeThreadPriority(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    const int32_t prio = static_cast<int32_t>(ctx->r[5]);
    if (prio < 8 || prio > 119) {
        ctx->r[2] = TM_ERR_ILLEGAL_PRIORITY;
        return;
    }
    it->second.priority = prio;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelChangeThreadDefaultPriority(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    const int32_t prio = static_cast<int32_t>(ctx->r[5]);
    if (prio < 8 || prio > 119) {
        ctx->r[2] = TM_ERR_ILLEGAL_PRIORITY;
        return;
    }
    it->second.init_priority = prio;
    it->second.priority = prio;
    ctx->r[2] = TM_OK;
}

void sceKernelChangeCurrentThreadAttr(CpuContext* ctx) {
    ensure_tm();
    auto& cur = current_thread();
    // Preserve the read-only user/system attribute bit while replacing the
    // guest-settable attribute bits.
    cur.attr = (cur.attr & 0x80000000u) | (ctx->r[4] & 0x0fffffffu);
    ctx->r[2] = TM_OK;
}

void sceKernelGetThreadCurrentPriority(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = static_cast<uint32_t>(current_thread().priority);
}

void sceKernelGetThreadExitStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    ctx->r[2] = static_cast<uint32_t>(it->second.exit_status);
}

void sceKernelReferThreadStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    const auto& t = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 104u);
    tm_put_name(ctx, info, 4, t.name);
    tm_put(ctx, info, 36, t.attr);
    tm_put(ctx, info, 40, static_cast<uint32_t>(t.status));
    tm_put(ctx, info, 44, t.entry);
    tm_put(ctx, info, 48, t.stack_addr);
    tm_put(ctx, info, 52, t.stack_size);
    tm_put(ctx, info, 56, 0u);
    tm_put(ctx, info, 60, static_cast<uint32_t>(t.init_priority));
    tm_put(ctx, info, 64, static_cast<uint32_t>(t.priority));
    tm_put(ctx, info, 68, static_cast<uint32_t>(t.wait_type));
    tm_put(ctx, info, 72, static_cast<uint32_t>(t.wait_id));
    tm_put(ctx, info, 76, static_cast<uint32_t>(t.wakeup_count));
    tm_put(ctx, info, 80, static_cast<uint32_t>(t.exit_status));
    tm_put(ctx, info, 84, static_cast<uint32_t>(t.run_clocks & 0xffffffffu));
    tm_put(ctx, info, 88, static_cast<uint32_t>(t.run_clocks >> 32));
    tm_put(ctx, info, 92, 0u);
    tm_put(ctx, info, 96, 0u);
    tm_put(ctx, info, 100, 0u);
    ctx->r[2] = TM_OK;
}

void sceKernelReferThreadRunStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    const auto& t = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 44u);
    tm_put(ctx, info, 4, static_cast<uint32_t>(t.status));
    tm_put(ctx, info, 8, static_cast<uint32_t>(t.priority));
    tm_put(ctx, info, 12, static_cast<uint32_t>(t.wait_type));
    tm_put(ctx, info, 16, static_cast<uint32_t>(t.wait_id));
    tm_put(ctx, info, 20, static_cast<uint32_t>(t.wakeup_count));
    tm_put(ctx, info, 24, static_cast<uint32_t>(t.run_clocks & 0xffffffffu));
    tm_put(ctx, info, 28, static_cast<uint32_t>(t.run_clocks >> 32));
    tm_put(ctx, info, 32, 0u);
    tm_put(ctx, info, 36, 0u);
    tm_put(ctx, info, 40, 0u);
    ctx->r[2] = TM_OK;
}

void sceKernelGetThreadStackFreeSize(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    ctx->r[2] = it->second.stack_free;
}

void sceKernelCheckThreadStack(CpuContext* ctx) {
    ensure_tm();
    const auto& cur = current_thread();
    const uint32_t sp = ctx->r[29];
    if (sp > cur.stack_addr && sp <= cur.stack_addr + cur.stack_size) {
        ctx->r[2] = sp - cur.stack_addr;
    } else {
        ctx->r[2] = cur.stack_free;
    }
}

void sceKernelExtendThreadStack(CpuContext* ctx) {
    ensure_tm();
    const uint32_t func = ctx->r[5];
    const uint32_t arg = ctx->r[6];
    if (func != 0 && ctx->dispatch_table) {
        const auto saved_r = ctx->r;
        const uint32_t saved_pc = ctx->pc;
        ctx->r[4] = arg;
        ctx->r[31] = 0;
        uint32_t result = 0;
        try {
            anypsp::dispatch(ctx, func);
            result = ctx->r[2];
        } catch (const std::exception&) {
            ctx->r = saved_r;
            ctx->pc = saved_pc;
            throw;
        }
        ctx->r = saved_r;
        ctx->pc = saved_pc;
        ctx->r[2] = result;
        return;
    }
    ctx->r[2] = TM_OK;
}

void sceKernelDonateWakeupThread(CpuContext* ctx) {
    ensure_tm();
    auto from = g_threads.find(g_current_thread);
    auto to = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (to == g_threads.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    int32_t amount = static_cast<int32_t>(ctx->r[5]);
    if (from != g_threads.end()) {
        amount = std::min(amount, from->second.wakeup_count);
        from->second.wakeup_count -= amount;
    } else {
        amount = 0;
    }
    to->second.wakeup_count += amount;
    ctx->r[2] = static_cast<uint32_t>(amount);
    guest_wake();
}

void sceKernelRotateThreadReadyQueue(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = static_cast<uint32_t>(current_thread().priority);
    guest_yield();
}

void sceKernelSuspendDispatchThread(CpuContext* ctx) {
    ensure_tm();
    const int32_t previous = g_dispatch_disabled;
    g_dispatch_disabled = 1;
    ctx->r[2] = static_cast<uint32_t>(previous);
}

void sceKernelResumeDispatchThread(CpuContext* ctx) {
    ensure_tm();
    g_dispatch_disabled = (ctx->r[4] != 0) ? 1 : 0;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelDelayThread(CpuContext* ctx) {
    ensure_tm();
    if (!guest_sleep(ctx, ctx->r[4], false)) tm_sleep_us(ctx->r[4]);
    ctx->r[2] = TM_OK;
}

void sceKernelDelayThreadCB(CpuContext* ctx) {
    ensure_tm();
    if (!guest_sleep(ctx, ctx->r[4], true)) tm_sleep_us(ctx->r[4]);
    ctx->r[2] = TM_OK;
}

void sceKernelDelaySysClockThread(CpuContext* ctx) {
    ensure_tm();
    const uint64_t delay = tm_read_clock(ctx, ctx->r[4]);
    if (!guest_sleep(ctx, delay, false)) tm_sleep_us(delay);
    ctx->r[2] = TM_OK;
}

void sceKernelDelaySysClockThreadCB(CpuContext* ctx) {
    ensure_tm();
    const uint64_t delay = tm_read_clock(ctx, ctx->r[4]);
    if (!guest_sleep(ctx, delay, true)) tm_sleep_us(delay);
    ctx->r[2] = TM_OK;
}

void sceKernelGetThreadmanIdList(CpuContext* ctx) {
    ensure_tm();
    const uint32_t type = ctx->r[4];
    const uint32_t buf = ctx->r[5];
    const uint32_t bufsize = ctx->r[6];
    const uint32_t idcount = ctx->r[7];
    std::vector<int32_t> ids;
    switch (type) {
    case 1:
        for (const auto& [id, _] : g_threads) ids.push_back(id);
        break;
    case 2:
        for (const auto& [id, _] : g_semas) ids.push_back(id);
        break;
    case 3:
        for (const auto& [id, _] : g_eflags) ids.push_back(id);
        break;
    case 4:
        for (const auto& [id, _] : g_mbxs) ids.push_back(id);
        break;
    case 5:
        for (const auto& [id, _] : g_vpls) ids.push_back(id);
        break;
    case 6:
        for (const auto& [id, _] : g_fpls) ids.push_back(id);
        break;
    case 7:
        for (const auto& [id, _] : g_msgpipes) ids.push_back(id);
        break;
    case 9:
        for (const auto& [id, _] : g_thread_event_handlers) ids.push_back(id);
        break;
    case 10:
        for (const auto& [id, _] : g_alarms) ids.push_back(id);
        break;
    case 11:
        for (const auto& [id, _] : g_vtimers) ids.push_back(id);
        break;
    case 12:
        for (const auto& [id, _] : g_mutexes) ids.push_back(id);
        break;
    case 13:
        for (const auto& [_, m] : g_lwmutexes) ids.push_back(m.uid);
        break;
    default:
        break;
    }
    std::sort(ids.begin(), ids.end());
    uint32_t written = 0;
    for (int32_t id : ids) {
        if (written >= bufsize) break;
        tm_put(ctx, buf, written * 4u, static_cast<uint32_t>(id));
        ++written;
    }
    tm_put(ctx, idcount, 0, written);
    ctx->r[2] = written;
}

void sceKernelGetThreadmanIdType(CpuContext* ctx) {
    ensure_tm();
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    uint32_t type = TM_ERR_UNKNOWN_UID;
    if (g_threads.contains(uid)) type = 1;
    else if (g_semas.contains(uid)) type = 2;
    else if (g_eflags.contains(uid)) type = 3;
    else if (g_mbxs.contains(uid)) type = 4;
    else if (g_vpls.contains(uid)) type = 5;
    else if (g_fpls.contains(uid)) type = 6;
    else if (g_msgpipes.contains(uid)) type = 7;
    else if (g_thread_event_handlers.contains(uid)) type = 9;
    else if (g_alarms.contains(uid)) type = 10;
    else if (g_vtimers.contains(uid)) type = 11;
    else if (g_mutexes.contains(uid)) type = 12;
    else {
        for (const auto& [_, m] : g_lwmutexes) {
            if (m.uid == uid) { type = 13; break; }
        }
    }
    ctx->r[2] = type;
}

// ---------------------------------------------------------------------------
// Semaphores
// ---------------------------------------------------------------------------
void sceKernelCreateSema(CpuContext* ctx) {
    ensure_tm();
    const int32_t init = static_cast<int32_t>(ctx->r[6]);
    const int32_t max_count = static_cast<int32_t>(ctx->r[7]);
    if (init < 0 || max_count <= 0 || init > max_count) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    const int32_t id = g_next_sema++;
    SemaState s;
    s.name = tm_name(ctx, ctx->r[4]);
    s.attr = ctx->r[5];
    s.init_count = init;
    s.count = init;
    s.max_count = max_count;
    g_semas[id] = std::move(s);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteSema(CpuContext* ctx) {
    ensure_tm();
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_semas.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_SEMID;
        return;
    }
    g_semas.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void wait_sema_try(CpuContext* ctx) {
    ensure_tm();
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_semas.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_SEMID;
        return;
    }
    const int32_t need = static_cast<int32_t>(ctx->r[5]);
    if (need <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    if (it->second.count >= need) {
        it->second.count -= need;
        ctx->r[2] = TM_OK;
        return;
    }
    ctx->r[2] = would_block(TM_ERR_WAIT_TIMEOUT);
}

void sceKernelWaitSema(CpuContext* ctx) { guest_wait(ctx, &wait_sema_try, 6, TM_WAIT_SEMA); }

void sceKernelWaitSemaCB(CpuContext* ctx) { guest_wait(ctx, &wait_sema_try, 6, TM_WAIT_SEMA, true); }

void sceKernelPollSema(CpuContext* ctx) {
    ensure_tm();
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_semas.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_SEMID;
        return;
    }
    const int32_t need = static_cast<int32_t>(ctx->r[5]);
    if (need <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    if (it->second.count < need) {
        ctx->r[2] = TM_ERR_SEMA_ZERO;
        return;
    }
    it->second.count -= need;
    ctx->r[2] = TM_OK;
}

void sceKernelSignalSema(CpuContext* ctx) {
    ensure_tm();
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_semas.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_SEMID;
        return;
    }
    const int32_t signal = static_cast<int32_t>(ctx->r[5]);
    if (signal <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    const int64_t next = static_cast<int64_t>(it->second.count) + signal;
    if (next > it->second.max_count) {
        ctx->r[2] = TM_ERR_SEMA_OVF;
        return;
    }
    it->second.count = static_cast<int32_t>(next);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelSema(CpuContext* ctx) {
    ensure_tm();
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_semas.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_SEMID;
        return;
    }
    const int32_t signal = static_cast<int32_t>(ctx->r[5]);
    if (signal <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    const int32_t before = it->second.count;
    it->second.count = std::max(0, before - signal);
    tm_put(ctx, ctx->r[6], 0, static_cast<uint32_t>(before - it->second.count));
    ctx->r[2] = TM_OK;
}

void sceKernelReferSemaStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_semas.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_SEMID;
        return;
    }
    const auto& s = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 56u);
    tm_put_name(ctx, info, 4, s.name);
    tm_put(ctx, info, 36, s.attr);
    tm_put(ctx, info, 40, static_cast<uint32_t>(s.init_count));
    tm_put(ctx, info, 44, static_cast<uint32_t>(s.count));
    tm_put(ctx, info, 48, static_cast<uint32_t>(s.max_count));
    tm_put(ctx, info, 52, static_cast<uint32_t>(s.num_wait));
    ctx->r[2] = TM_OK;
}

// ---------------------------------------------------------------------------
// Event flags
// ---------------------------------------------------------------------------
void sceKernelCreateEventFlag(CpuContext* ctx) {
    ensure_tm();
    EventFlagState e;
    e.name = tm_name(ctx, ctx->r[4]);
    e.attr = ctx->r[5];
    e.init_pattern = ctx->r[6];
    e.pattern = e.init_pattern;
    const int32_t id = g_next_eflag++;
    g_eflags[id] = std::move(e);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteEventFlag(CpuContext* ctx) {
    ensure_tm();
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_eflags.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_EVFID;
        return;
    }
    g_eflags.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelSetEventFlag(CpuContext* ctx) {
    ensure_tm();
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_eflags.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_EVFID;
        return;
    }
    it->second.pattern |= ctx->r[5];
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelClearEventFlag(CpuContext* ctx) {
    ensure_tm();
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_eflags.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_EVFID;
        return;
    }
    // The bit mask names the bits to keep (PSP sceKernelClearEventFlag).
    it->second.pattern &= ctx->r[5];
    ctx->r[2] = TM_OK;
}

void event_flag_wait(CpuContext* ctx, bool poll) {
    ensure_tm();
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_eflags.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_EVFID;
        return;
    }
    const uint32_t bits = ctx->r[5];
    const uint32_t mode = ctx->r[6];
    const bool is_or = (mode & TM_EVENT_WAITOR) != 0u;
    const bool clear = (mode & TM_EVENT_WAITCLEAR) != 0u;
    const uint32_t pattern = it->second.pattern;
    const bool match = is_or ? ((pattern & bits) != 0u) : ((pattern & bits) == bits);
    tm_put(ctx, ctx->r[7], 0, pattern);
    if (!match) {
        ctx->r[2] = poll ? TM_ERR_EVF_COND : would_block(TM_OK);
        return;
    }
    if (clear) {
        it->second.pattern &= ~bits;
    }
    ctx->r[2] = TM_OK;
}

void sceKernelWaitEventFlag(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { event_flag_wait(c, false); }, 8, TM_WAIT_EVENTFLAG);
}
void sceKernelWaitEventFlagCB(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { event_flag_wait(c, false); }, 8, TM_WAIT_EVENTFLAG, true);
}
void sceKernelPollEventFlag(CpuContext* ctx) { event_flag_wait(ctx, true); }

void sceKernelCancelEventFlag(CpuContext* ctx) {
    ensure_tm();
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_eflags.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_EVFID;
        return;
    }
    it->second.pattern = ctx->r[5];
    const uint32_t out = ctx->r[6];
    tm_put(ctx, out, 0, static_cast<uint32_t>(it->second.num_wait));
    it->second.num_wait = 0;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferEventFlagStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_eflags.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_EVFID;
        return;
    }
    const auto& e = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 52u);
    tm_put_name(ctx, info, 4, e.name);
    tm_put(ctx, info, 36, e.attr);
    tm_put(ctx, info, 40, e.init_pattern);
    tm_put(ctx, info, 44, e.pattern);
    tm_put(ctx, info, 48, static_cast<uint32_t>(e.num_wait));
    ctx->r[2] = TM_OK;
}

// ---------------------------------------------------------------------------
// Mutexes (ThreadManForUser)
// ---------------------------------------------------------------------------
void sceKernelCreateMutex(CpuContext* ctx) {
    ensure_tm();
    const int32_t init = static_cast<int32_t>(ctx->r[6]);
    if (init < 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    MutexState m;
    m.name = tm_name(ctx, ctx->r[4]);
    m.attr = ctx->r[5];
    m.init_count = init;
    m.count = init;
    m.owner = init > 0 ? g_current_thread : 0;
    const int32_t id = g_next_mutex_id++;
    g_mutexes[id] = std::move(m);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void mutex_lock(CpuContext* ctx, bool try_only) {
    ensure_tm();
    auto it = g_mutexes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mutexes.end()) {
        ctx->r[2] = TM_ERR_MUTEX_NOT_FOUND;
        return;
    }
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (count <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    auto& m = it->second;
    if (m.owner == 0) {
        m.owner = g_current_thread;
        m.count = count;
        ctx->r[2] = TM_OK;
        return;
    }
    if (m.owner == g_current_thread) {
        if ((m.attr & TM_MUTEX_ATTR_RECURSIVE) == 0u) {
            ctx->r[2] = TM_ERR_MUTEX_LOCKED;
            return;
        }
        const int64_t next = static_cast<int64_t>(m.count) + count;
        if (next > 0x7fffffffll) {
            ctx->r[2] = TM_ERR_MUTEX_LOCK_OVERFLOW;
            return;
        }
        m.count = static_cast<int32_t>(next);
        ctx->r[2] = TM_OK;
        return;
    }
    // Another thread owns the mutex: TryLock reports failure, Lock would block.
    ctx->r[2] = try_only ? TM_ERR_MUTEX_LOCKED : would_block(TM_ERR_WAIT_TIMEOUT);
}

void sceKernelLockMutex(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { mutex_lock(c, false); }, 6, TM_WAIT_MUTEX);
}
void sceKernelLockMutexCB(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { mutex_lock(c, false); }, 6, TM_WAIT_MUTEX, true);
}
void sceKernelTryLockMutex(CpuContext* ctx) { mutex_lock(ctx, true); }

void sceKernelUnlockMutex(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mutexes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mutexes.end()) {
        ctx->r[2] = TM_ERR_MUTEX_NOT_FOUND;
        return;
    }
    auto& m = it->second;
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (count <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    if (m.count == 0 || m.owner != g_current_thread) {
        ctx->r[2] = TM_ERR_MUTEX_UNLOCKED;
        return;
    }
    if (count > m.count) {
        ctx->r[2] = TM_ERR_MUTEX_UNLOCK_UNDERFLOW;
        return;
    }
    m.count -= count;
    if (m.count == 0) {
        m.owner = 0;
    }
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelDeleteMutex(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mutexes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mutexes.end()) {
        ctx->r[2] = TM_ERR_MUTEX_NOT_FOUND;
        return;
    }
    g_mutexes.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelMutex(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mutexes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mutexes.end()) {
        ctx->r[2] = TM_ERR_MUTEX_NOT_FOUND;
        return;
    }
    it->second.count = 0;
    it->second.owner = 0;
    tm_put(ctx, ctx->r[5], 0, 0u);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferMutexStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mutexes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mutexes.end()) {
        ctx->r[2] = TM_ERR_MUTEX_NOT_FOUND;
        return;
    }
    const auto& m = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 56u);
    tm_put_name(ctx, info, 4, m.name);
    tm_put(ctx, info, 36, m.attr);
    tm_put(ctx, info, 40, static_cast<uint32_t>(m.init_count));
    tm_put(ctx, info, 44, static_cast<uint32_t>(m.count));
    tm_put(ctx, info, 48, static_cast<uint32_t>(m.owner));
    tm_put(ctx, info, 52, static_cast<uint32_t>(m.num_wait));
    ctx->r[2] = TM_OK;
}

// ---------------------------------------------------------------------------
// Lightweight mutexes: state is anchored in the guest workarea (lockLevel at
// +0, lockThread at +4, attr at +8, numWaitThreads at +12, uid at +16).
// ---------------------------------------------------------------------------
void lwmutex_sync(CpuContext* ctx, const LwMutexState& m) {
    tm_put(ctx, m.workarea, 0, static_cast<uint32_t>(m.lock_level));
    tm_put(ctx, m.workarea, 4, static_cast<uint32_t>(m.lock_thread));
    tm_put(ctx, m.workarea, 8, m.attr);
    tm_put(ctx, m.workarea, 12, 0u);
    tm_put(ctx, m.workarea, 16, static_cast<uint32_t>(m.uid));
}

void lwmutex_lock(CpuContext* ctx, bool try_only) {
    ensure_tm();
    const uint32_t wa = ctx->r[4];
    if (wa == 0 || (wa & 3u) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ADDR;
        return;
    }
    auto it = g_lwmutexes.find(wa);
    if (it == g_lwmutexes.end()) {
        ctx->r[2] = TM_ERR_LWMUTEX_NOT_FOUND;
        return;
    }
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (count <= 0 || (count > 1 && (it->second.attr & TM_MUTEX_ATTR_RECURSIVE) == 0u)) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    auto& m = it->second;
    if (m.lock_level == 0) {
        m.lock_thread = g_current_thread;
        m.lock_level = count;
        lwmutex_sync(ctx, m);
        ctx->r[2] = TM_OK;
        return;
    }
    if (m.lock_thread == g_current_thread) {
        if ((m.attr & TM_MUTEX_ATTR_RECURSIVE) == 0u) {
            ctx->r[2] = TM_ERR_LWMUTEX_RECURSIVE;
            return;
        }
        const int64_t next = static_cast<int64_t>(m.lock_level) + count;
        if (next > 0x7fffffffll) {
            ctx->r[2] = TM_ERR_LWMUTEX_LOCK_OVERFLOW;
            return;
        }
        m.lock_level = static_cast<int32_t>(next);
        lwmutex_sync(ctx, m);
        ctx->r[2] = TM_OK;
        return;
    }
    ctx->r[2] = try_only ? TM_ERR_LWMUTEX_LOCKED : would_block(TM_ERR_WAIT_TIMEOUT);
}

void lwmutex_unlock(CpuContext* ctx) {
    ensure_tm();
    const uint32_t wa = ctx->r[4];
    if (wa == 0 || (wa & 3u) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ADDR;
        return;
    }
    auto it = g_lwmutexes.find(wa);
    if (it == g_lwmutexes.end()) {
        ctx->r[2] = TM_ERR_LWMUTEX_NOT_FOUND;
        return;
    }
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (count <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    auto& m = it->second;
    if (m.lock_level == 0 || m.lock_thread != g_current_thread) {
        ctx->r[2] = TM_ERR_LWMUTEX_UNLOCKED;
        return;
    }
    if (count > m.lock_level) {
        ctx->r[2] = TM_ERR_LWMUTEX_UNLOCK_UNDERFLOW;
        return;
    }
    m.lock_level -= count;
    if (m.lock_level == 0) {
        m.lock_thread = 0;
    }
    lwmutex_sync(ctx, m);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void lwmutex_status(CpuContext* ctx, bool by_uid) {
    ensure_tm();
    LwMutexState* m = nullptr;
    if (by_uid) {
        const int32_t uid = static_cast<int32_t>(ctx->r[4]);
        for (auto& [_, state] : g_lwmutexes) {
            if (state.uid == uid) { m = &state; break; }
        }
    } else {
        const uint32_t wa = ctx->r[4];
        auto it = g_lwmutexes.find(wa);
        if (it != g_lwmutexes.end()) m = &it->second;
    }
    if (m == nullptr) {
        ctx->r[2] = TM_ERR_LWMUTEX_NOT_FOUND;
        return;
    }
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 32u);
    tm_put_name(ctx, info, 4, m->name);
    tm_put(ctx, info, 36, m->attr);
    tm_put(ctx, info, 40, static_cast<uint32_t>(m->lock_level));
    tm_put(ctx, info, 44, static_cast<uint32_t>(m->lock_thread));
    tm_put(ctx, info, 48, static_cast<uint32_t>(m->uid));
    tm_put(ctx, info, 52, 0u);
    ctx->r[2] = TM_OK;
}

void sceKernelCreateLwMutex(CpuContext* ctx) {
    ensure_tm();
    const uint32_t wa = ctx->r[4];
    const uint32_t attr = ctx->r[6];
    const int32_t init = static_cast<int32_t>(ctx->r[7]);
    if (wa == 0 || (wa & 3u) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ADDR;
        return;
    }
    if (attr >= 0x400u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    if (init < 0 || (init > 1 && (attr & TM_MUTEX_ATTR_RECURSIVE) == 0u)) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    if (g_lwmutexes.contains(wa)) {
        ctx->r[2] = TM_ERR_LWMUTEX_LOCKED;
        return;
    }
    LwMutexState m;
    m.name = tm_name(ctx, ctx->r[5]);
    m.workarea = wa;
    m.attr = attr;
    m.uid = g_next_lwmutex_uid++;
    m.lock_level = init;
    m.lock_thread = init > 0 ? g_current_thread : 0;
    g_lwmutexes[wa] = m;
    lwmutex_sync(ctx, g_lwmutexes[wa]);
    ctx->r[2] = static_cast<uint32_t>(m.uid);
}

void sceKernelDeleteLwMutex(CpuContext* ctx) {
    ensure_tm();
    const uint32_t wa = ctx->r[4];
    auto it = g_lwmutexes.find(wa);
    if (it == g_lwmutexes.end()) {
        ctx->r[2] = TM_ERR_LWMUTEX_NOT_FOUND;
        return;
    }
    g_lwmutexes.erase(it);
    if (ctx->mem && wa != 0) {
        for (uint32_t off = 0; off < 20u; off += 4u) {
            ctx->mem->write_u32(wa + off, 0u);
        }
    }
    ctx->r[2] = TM_OK;
}

void sceKernelLockLwMutex(CpuContext* ctx) { lwmutex_lock(ctx, false); }
void sceKernelLockLwMutexCB(CpuContext* ctx) { lwmutex_lock(ctx, false); }
void sceKernelTryLockLwMutex(CpuContext* ctx) { lwmutex_lock(ctx, true); }
void sceKernelTryLockLwMutex600(CpuContext* ctx) { lwmutex_lock(ctx, true); }
void sceKernelUnlockLwMutex(CpuContext* ctx) { lwmutex_unlock(ctx); }
void sceKernelReferLwMutexStatusByID(CpuContext* ctx) { lwmutex_status(ctx, true); }
void sceKernelReferLwMutexStatus(CpuContext* ctx) { lwmutex_status(ctx, false); }

// ---------------------------------------------------------------------------
// Partition memory, system info & modules
// ---------------------------------------------------------------------------
void sceKernelAllocPartitionMemory(CpuContext* ctx) {
    ensure_tm();
    const uint64_t aligned_size = (static_cast<uint64_t>(ctx->r[7]) + 15ull) & ~15ull;
    const uint32_t size = static_cast<uint32_t>(std::min<uint64_t>(aligned_size, UINT32_MAX));
    const uint32_t addr = size == 0 ? 0 : take_heap(size);
    if (addr == 0) {
        ctx->r[2] = 0x800200d9u; // out of memory
        return;
    }
    const int32_t id = g_next_mem++;
    g_mem_blocks[id] = addr;
    g_mem_block_sizes[id] = size;
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelFreePartitionMemory(CpuContext* ctx) {
    ensure_tm();
    const auto it = g_mem_blocks.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_mem_blocks.end()) {
        give_heap(it->second, g_mem_block_sizes[it->first]);
        g_mem_block_sizes.erase(it->first);
        g_mem_blocks.erase(it);
    }
    ctx->r[2] = TM_OK;
}

void sceKernelGetBlockHeadAddr(CpuContext* ctx) {
    auto it = g_mem_blocks.find(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = (it != g_mem_blocks.end()) ? it->second : 0u;
}

void sceKernelLibcGettimeofday(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const auto usec = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
        ctx->mem->write_u32(ctx->r[4] + 0, static_cast<uint32_t>(usec / 1000000));
        ctx->mem->write_u32(ctx->r[4] + 4, static_cast<uint32_t>(usec % 1000000));
    }
    ctx->r[2] = TM_OK;
}

int32_t g_next_module_id = 1;

void sceKernelLoadModule(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = static_cast<uint32_t>(g_next_module_id++);
}

void sceKernelGetSystemTimeLow(CpuContext* ctx) {
    const uint64_t us = tm_now_us();
    ctx->r[2] = static_cast<uint32_t>(us & 0xffffffffu);
}

void sceKernelGetSystemTimeWide(CpuContext* ctx) { tm_write_wide(ctx, tm_now_us()); }

void sceKernelGetSystemTime(CpuContext* ctx) {
    ensure_tm();
    tm_write_clock(ctx, ctx->r[4], tm_now_us());
    ctx->r[2] = TM_OK;
}

void sceKernelMaxFreeMemSize(CpuContext* ctx) {
    uint32_t largest = (g_heap_cursor < g_heap_top) ? (g_heap_top - g_heap_cursor) : 0u;
    for (const auto& [addr, size] : g_heap_holes) largest = std::max(largest, size);
    ctx->r[2] = largest;
}
void sceKernelTotalFreeMemSize(CpuContext* ctx) {
    uint32_t total = (g_heap_cursor < g_heap_top) ? (g_heap_top - g_heap_cursor) : 0u;
    for (const auto& [addr, size] : g_heap_holes) total += size;
    ctx->r[2] = total;
}
void sceKernelStartModule(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = TM_OK;
}
void sceKernelStopModule(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = TM_OK;
}
void sceKernelUnloadModule(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = TM_OK;
}
struct CallbackEntry {
    uint32_t func = 0;
    uint32_t arg = 0;
    uint32_t notify_arg = 0;
    uint32_t notify_count = 0;
    int32_t thread = 0;
    std::string name;
};
int32_t g_next_cbid = 1;
std::unordered_map<int32_t, CallbackEntry> g_callbacks;

void sceKernelRegisterExitCallback(CpuContext* ctx) {
    ensure_tm();
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = g_callbacks.contains(id) ? TM_OK : TM_ERR_UNKNOWN_CBID;
}

void fire_pending_callbacks(CpuContext* ctx) {
    if (!ctx || !ctx->dispatch_table) return;
    // Guest code may add or delete callbacks while it is being dispatched.
    std::vector<int32_t> ready;
    for (const auto& [id, cb] : g_callbacks)
        if (cb.notify_count && cb.func && (!g_guest_running || cb.thread == g_current_thread))
            ready.push_back(id);
    for (auto id : ready) {
        auto it = g_callbacks.find(id);
        if (it == g_callbacks.end())
            continue;
        auto& cb = it->second;
        if (cb.notify_count > 0 && cb.func != 0) {
            const uint32_t count = static_cast<uint32_t>(cb.notify_count);
            const uint32_t narg = cb.notify_arg;
            cb.notify_count = 0;
            cb.notify_arg = 0;
            const auto saved_r = ctx->r;
            const uint32_t saved_pc = ctx->pc;
            ctx->r[4] = count;
            ctx->r[5] = narg;
            ctx->r[6] = cb.arg;
            ctx->r[31] = 0;
            anypsp::dispatch(ctx, cb.func);
            ctx->r = saved_r;
            ctx->pc = saved_pc;
        }
    }
}

void sceKernelCreateCallback(CpuContext* ctx) {
    ensure_tm();
    const int32_t id = g_next_cbid++;
    CallbackEntry entry;
    entry.func = ctx->r[5];
    entry.arg = ctx->r[6];
    entry.name = tm_name(ctx, ctx->r[4]);
    entry.thread = g_current_thread;
    g_callbacks[id] = std::move(entry);
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceKernelDeleteCallback(CpuContext* ctx) {
    ensure_tm();
    auto it = g_callbacks.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_callbacks.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_CBID;
        return;
    }
    g_callbacks.erase(it);
    ctx->r[2] = TM_OK;
}
void sceKernelCheckCallback(CpuContext* ctx) {
    ensure_tm();
    int32_t fired = 0;
    for (const auto& [id, cb] : g_callbacks) {
        if (cb.notify_count > 0 && (!g_guest_running || cb.thread == g_current_thread)) fired = 1;
    }
    fire_pending_callbacks(ctx);
    ctx->r[2] = static_cast<uint32_t>(fired);
}
void sceKernelNotifyCallback(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = notify_kernel_callback(ctx->r[4], ctx->r[5]) ? TM_OK : TM_ERR_UNKNOWN_CBID;
    guest_wake();
}
void sceKernelCancelCallback(CpuContext* ctx) {
    ensure_tm();
    auto it = g_callbacks.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_callbacks.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_CBID;
        return;
    }
    it->second.notify_arg = it->second.notify_count = 0;
    ctx->r[2] = TM_OK;
}
void sceKernelGetCallbackCount(CpuContext* ctx) {
    ensure_tm();
    auto it = g_callbacks.find(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = it == g_callbacks.end() ? TM_ERR_UNKNOWN_CBID : it->second.notify_count;
}
void sceKernelSelfStopUnloadModule(CpuContext* ctx) {
    ensure_tm();
    ctx->halted = true;
    ctx->r[2] = TM_OK;
    guest_exit();
}
void sceKernelDevkitVersion(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = 0x06060110u; // 6.61
}
uint32_t g_compiled_sdk_version = 0x06060110u;
void sceKernelSetCompiledSdkVersion(CpuContext* ctx) {
    g_compiled_sdk_version = ctx->r[4];
    ctx->r[2] = TM_OK;
}
void sceKernelGetCompiledSdkVersion(CpuContext* ctx) {
    ctx->r[2] = g_compiled_sdk_version;
}
void sceKernelDcacheWritebackInvalidateRange(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = TM_OK;
}
void sceKernelDcacheInvalidateRange(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = TM_OK;
}
void sceKernelDcacheWritebackRange(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = TM_OK;
}
void sceKernelDcacheWritebackAll(CpuContext* ctx) { sceKernelDcacheWritebackInvalidateRange(ctx); }
void sceKernelDcacheWritebackInvalidateAll(CpuContext* ctx) { sceKernelDcacheWritebackInvalidateRange(ctx); }
void sceKernelIcacheInvalidateAll(CpuContext* ctx) { sceKernelDcacheWritebackInvalidateRange(ctx); }

// ---------------------------------------------------------------------------
// Message pipes
// ---------------------------------------------------------------------------
void sceKernelCreateMsgPipe(CpuContext* ctx) {
    ensure_tm();
    MsgPipeState p;
    p.name = tm_name(ctx, ctx->r[4]);
    p.attr = ctx->r[6];
    p.buf_size = ctx->r[7];
    const int32_t id = g_next_msgpipe_id++;
    g_msgpipes[id] = std::move(p);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteMsgPipe(CpuContext* ctx) {
    ensure_tm();
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_msgpipes.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MPPID;
        return;
    }
    g_msgpipes.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void msgpipe_send(CpuContext* ctx, bool try_only) {
    ensure_tm();
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_msgpipes.end() || !ctx->mem) {
        ctx->r[2] = TM_ERR_UNKNOWN_MPPID;
        return;
    }
    const uint32_t buf = ctx->r[5];
    const uint32_t size = ctx->r[6];
    auto& p = it->second;
    if (size > 0x100000u || (size > 0 && !tm_readable(ctx, buf, size))) {
        ctx->r[2] = TM_ERR_ILLEGAL_ADDR;
        return;
    }
    if (p.buf_size != 0 && p.data.size() + size > p.buf_size) {
        // A message larger than the whole buffer could never fit, so fail it.
        ctx->r[2] = (try_only || size > p.buf_size) ? TM_ERR_MPP_FULL
                                                    : would_block(TM_ERR_MPP_FULL);
        return;
    }
    if (size > 0) {
        const size_t old = p.data.size();
        p.data.resize(old + size);
        try {
            ctx->mem->read_block(buf, p.data.data() + old, size);
        } catch (const MemoryAccessError&) {
            p.data.resize(old);
            ctx->r[2] = TM_ERR_ILLEGAL_ADDR;
            return;
        }
    }
    tm_put(ctx, ctx->r[8], 0, size);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void msgpipe_receive(CpuContext* ctx, bool try_only) {
    ensure_tm();
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_msgpipes.end() || !ctx->mem) {
        ctx->r[2] = TM_ERR_UNKNOWN_MPPID;
        return;
    }
    const uint32_t buf = ctx->r[5];
    const uint32_t req = ctx->r[6];
    auto& p = it->second;
    if (p.data.empty()) {
        if (try_only) {
            ctx->r[2] = TM_ERR_MPP_EMPTY;
            return;
        }
        tm_put(ctx, ctx->r[8], 0, 0u);
        ctx->r[2] = would_block(TM_OK);
        return;
    }
    const size_t avail = std::min<size_t>(req, p.data.size());
    if (avail > 0 && buf != 0) {
        if (!tm_readable(ctx, buf, avail)) {
            ctx->r[2] = TM_ERR_ILLEGAL_ADDR;
            return;
        }
        try {
            ctx->mem->write_block(buf, p.data.data(), avail);
        } catch (const MemoryAccessError&) {
            ctx->r[2] = TM_ERR_ILLEGAL_ADDR;
            return;
        }
        p.data.erase(p.data.begin(), p.data.begin() + static_cast<std::ptrdiff_t>(avail));
    }
    tm_put(ctx, ctx->r[8], 0, static_cast<uint32_t>(avail));
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelSendMsgPipe(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { msgpipe_send(c, false); }, 9, TM_WAIT_MPP);
}
void sceKernelSendMsgPipeCB(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { msgpipe_send(c, false); }, 9, TM_WAIT_MPP, true);
}
void sceKernelTrySendMsgPipe(CpuContext* ctx) { msgpipe_send(ctx, true); }
void sceKernelReceiveMsgPipe(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { msgpipe_receive(c, false); }, 9, TM_WAIT_MPP);
}
void sceKernelReceiveMsgPipeCB(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { msgpipe_receive(c, false); }, 9, TM_WAIT_MPP, true);
}
void sceKernelTryReceiveMsgPipe(CpuContext* ctx) { msgpipe_receive(ctx, true); }

void sceKernelCancelMsgPipe(CpuContext* ctx) {
    ensure_tm();
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_msgpipes.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MPPID;
        return;
    }
    it->second.data.clear();
    tm_put(ctx, ctx->r[5], 0, 0u);
    tm_put(ctx, ctx->r[6], 0, 0u);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferMsgPipeStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_msgpipes.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MPPID;
        return;
    }
    const auto& p = it->second;
    const uint32_t info = ctx->r[5];
    const uint32_t used = static_cast<uint32_t>(p.data.size());
    tm_put(ctx, info, 0, 56u);
    tm_put_name(ctx, info, 4, p.name);
    tm_put(ctx, info, 36, p.attr);
    tm_put(ctx, info, 40, p.buf_size);
    tm_put(ctx, info, 44, p.buf_size >= used ? p.buf_size - used : 0u);
    tm_put(ctx, info, 48, 0u);
    tm_put(ctx, info, 52, 0u);
    ctx->r[2] = TM_OK;
}

void sceKernelLibcTime(CpuContext* ctx) {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const uint32_t secs = static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now).count());
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4], secs);
    }
    ctx->r[2] = secs;
}

void sceKernelLibcClock(CpuContext* ctx) { sceKernelGetSystemTimeLow(ctx); }

// ---------------------------------------------------------------------------
// Fixed-size pools (FPL)
// ---------------------------------------------------------------------------
void sceKernelCreateFpl(CpuContext* ctx) {
    ensure_tm();
    const uint32_t bsz = ctx->r[7];
    const uint32_t blocks = ctx->r[8] ? ctx->r[8] : 16u;
    if (bsz == 0 || blocks == 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMBLOCK;
        return;
    }
    const uint64_t total = (static_cast<uint64_t>(bsz) * blocks + 15ull) & ~15ull;
    if (total == 0 || total > (g_heap_top - g_heap_cursor)) {
        ctx->r[2] = TM_ERR_NO_MEMORY;
        return;
    }
    FplState f;
    f.name = tm_name(ctx, ctx->r[4]);
    f.attr = ctx->r[6];
    f.block_size = bsz;
    f.num_blocks = blocks;
    f.base = g_heap_cursor;
    for (uint32_t i = blocks; i > 0; --i) {
        f.free_blocks.push_back(f.base + (i - 1u) * bsz);
    }
    const int32_t id = g_next_fpl_id++;
    g_fpls[id] = std::move(f);
    g_heap_cursor += static_cast<uint32_t>(total);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteFpl(CpuContext* ctx) {
    ensure_tm();
    auto it = g_fpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_fpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_FPLID;
        return;
    }
    g_fpls.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void fpl_allocate(CpuContext* ctx, bool try_only) {
    ensure_tm();
    auto it = g_fpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_fpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_FPLID;
        return;
    }
    auto& f = it->second;
    if (f.free_blocks.empty()) {
        ctx->r[2] = try_only ? TM_ERR_NO_MEMORY : would_block(TM_ERR_NO_MEMORY);
        return;
    }
    const uint32_t addr = f.free_blocks.back();
    f.free_blocks.pop_back();
    tm_put(ctx, ctx->r[5], 0, addr);
    ctx->r[2] = TM_OK;
}

void sceKernelAllocateFpl(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { fpl_allocate(c, false); }, 6, TM_WAIT_FPL);
}
void sceKernelAllocateFplCB(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { fpl_allocate(c, false); }, 6, TM_WAIT_FPL, true);
}
void sceKernelTryAllocateFpl(CpuContext* ctx) { fpl_allocate(ctx, true); }

void sceKernelFreeFpl(CpuContext* ctx) {
    ensure_tm();
    auto it = g_fpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_fpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_FPLID;
        return;
    }
    auto& f = it->second;
    const uint32_t addr = ctx->r[5];
    const bool in_range = addr >= f.base && addr < f.base + f.block_size * f.num_blocks &&
                          (addr - f.base) % f.block_size == 0;
    if (!in_range || std::find(f.free_blocks.begin(), f.free_blocks.end(), addr) != f.free_blocks.end()) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMBLOCK;
        return;
    }
    f.free_blocks.push_back(addr);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelFpl(CpuContext* ctx) {
    ensure_tm();
    auto it = g_fpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_fpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_FPLID;
        return;
    }
    auto& f = it->second;
    const uint32_t allocated = static_cast<uint32_t>(f.free_blocks.size() < f.num_blocks
                                                         ? f.num_blocks - f.free_blocks.size()
                                                         : 0u);
    f.free_blocks.clear();
    for (uint32_t i = f.num_blocks; i > 0; --i) {
        f.free_blocks.push_back(f.base + (i - 1u) * f.block_size);
    }
    tm_put(ctx, ctx->r[5], 0, allocated);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferFplStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_fpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_fpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_FPLID;
        return;
    }
    const auto& f = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 56u);
    tm_put_name(ctx, info, 4, f.name);
    tm_put(ctx, info, 36, f.attr);
    tm_put(ctx, info, 40, f.block_size);
    tm_put(ctx, info, 44, f.num_blocks);
    tm_put(ctx, info, 48, static_cast<uint32_t>(f.free_blocks.size()));
    tm_put(ctx, info, 52, 0u);
    ctx->r[2] = TM_OK;
}

// ---------------------------------------------------------------------------
// Variable-size pools (VPL)
// ---------------------------------------------------------------------------
uint32_t vpl_free_bytes(const VplState& v) {
    uint32_t total = 0;
    for (const auto& [_, len] : v.free_blocks) total += len;
    return total;
}

void sceKernelCreateVpl(CpuContext* ctx) {
    ensure_tm();
    const uint64_t size = (static_cast<uint64_t>(ctx->r[7]) + 15ull) & ~15ull;
    if (size == 0 || size > (g_heap_top - g_heap_cursor)) {
        ctx->r[2] = TM_ERR_NO_MEMORY;
        return;
    }
    VplState v;
    v.name = tm_name(ctx, ctx->r[4]);
    v.attr = ctx->r[6];
    v.base = g_heap_cursor;
    v.size = static_cast<uint32_t>(size);
    v.free_blocks.emplace_back(v.base, v.size);
    const int32_t id = g_next_vpl_id++;
    g_vpls[id] = std::move(v);
    g_heap_cursor += static_cast<uint32_t>(size);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteVpl(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VPLID;
        return;
    }
    g_vpls.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void vpl_allocate(CpuContext* ctx, bool try_only) {
    ensure_tm();
    auto it = g_vpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VPLID;
        return;
    }
    auto& v = it->second;
    const uint32_t req = (ctx->r[5] + 15u) & ~15u;
    if (req == 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMBLOCK;
        return;
    }
    for (auto block = v.free_blocks.begin(); block != v.free_blocks.end(); ++block) {
        if (block->second < req) continue;
        const uint32_t addr = block->first;
        if (block->second == req) {
            v.free_blocks.erase(block);
        } else {
            block->first += req;
            block->second -= req;
        }
        v.allocations.emplace_back(addr, req);
        tm_put(ctx, ctx->r[6], 0, addr);
        ctx->r[2] = TM_OK;
        return;
    }
    ctx->r[2] = try_only ? TM_ERR_NO_MEMORY : would_block(TM_ERR_NO_MEMORY);
}

void sceKernelAllocateVpl(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { vpl_allocate(c, false); }, 7, TM_WAIT_VPL);
}
void sceKernelAllocateVplCB(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { vpl_allocate(c, false); }, 7, TM_WAIT_VPL, true);
}
void sceKernelTryAllocateVpl(CpuContext* ctx) { vpl_allocate(ctx, true); }

void sceKernelFreeVpl(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VPLID;
        return;
    }
    auto& v = it->second;
    const uint32_t addr = ctx->r[5];
    if (addr < v.base || addr >= v.base + v.size || (addr & 15u) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMBLOCK;
        return;
    }
    // The block length is not passed to FreeVpl, so recover it from the
    // allocation table recorded by AllocateVpl.
    uint32_t len = 0;
    bool found = false;
    for (auto alloc = v.allocations.begin(); alloc != v.allocations.end(); ++alloc) {
        if (alloc->first == addr) {
            len = alloc->second;
            v.allocations.erase(alloc);
            found = true;
            break;
        }
    }
    if (!found) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMBLOCK;
        return;
    }
    v.free_blocks.emplace_back(addr, len);
    std::sort(v.free_blocks.begin(), v.free_blocks.end());
    // Coalesce adjacent free blocks.
    for (size_t i = 1; i < v.free_blocks.size();) {
        if (v.free_blocks[i - 1].first + v.free_blocks[i - 1].second == v.free_blocks[i].first) {
            v.free_blocks[i - 1].second += v.free_blocks[i].second;
            v.free_blocks.erase(v.free_blocks.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelVpl(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VPLID;
        return;
    }
    auto& v = it->second;
    const uint32_t allocated = v.size - vpl_free_bytes(v);
    v.free_blocks.clear();
    v.allocations.clear();
    v.free_blocks.emplace_back(v.base, v.size);
    tm_put(ctx, ctx->r[5], 0, allocated);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferVplStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vpls.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VPLID;
        return;
    }
    const auto& v = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 52u);
    tm_put_name(ctx, info, 4, v.name);
    tm_put(ctx, info, 36, v.attr);
    tm_put(ctx, info, 40, v.size);
    tm_put(ctx, info, 44, vpl_free_bytes(v));
    tm_put(ctx, info, 48, 0u);
    ctx->r[2] = TM_OK;
}

// ---------------------------------------------------------------------------
// Mailboxes (Mbx)
// ---------------------------------------------------------------------------
void sceKernelCreateMbx(CpuContext* ctx) {
    ensure_tm();
    MbxState m;
    m.name = tm_name(ctx, ctx->r[4]);
    m.attr = ctx->r[5];
    const int32_t id = g_next_mbx_id++;
    g_mbxs[id] = std::move(m);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteMbx(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mbxs.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mbxs.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MBXID;
        return;
    }
    g_mbxs.erase(it);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelSendMbx(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mbxs.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mbxs.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MBXID;
        return;
    }
    it->second.messages.push_back(ctx->r[5]);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void mbx_receive(CpuContext* ctx, bool poll) {
    ensure_tm();
    auto it = g_mbxs.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mbxs.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MBXID;
        return;
    }
    auto& m = it->second;
    if (m.messages.empty()) {
        ctx->r[2] = poll ? TM_ERR_MBX_NOMSG : would_block(TM_ERR_MBX_NOMSG);
        return;
    }
    const uint32_t msg = m.messages.front();
    m.messages.erase(m.messages.begin());
    tm_put(ctx, ctx->r[5], 0, msg);
    ctx->r[2] = TM_OK;
}

void sceKernelReceiveMbx(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { mbx_receive(c, false); }, 6, TM_WAIT_MBX);
}
void sceKernelReceiveMbxCB(CpuContext* ctx) {
    guest_wait(ctx, [](CpuContext* c) { mbx_receive(c, false); }, 6, TM_WAIT_MBX, true);
}
void sceKernelPollMbx(CpuContext* ctx) { mbx_receive(ctx, true); }

void sceKernelCancelReceiveMbx(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mbxs.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mbxs.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MBXID;
        return;
    }
    it->second.messages.clear();
    tm_put(ctx, ctx->r[5], 0, 0u);
    ctx->r[2] = TM_OK;
}

void sceKernelReferMbxStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_mbxs.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mbxs.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_MBXID;
        return;
    }
    const auto& m = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 52u);
    tm_put_name(ctx, info, 4, m.name);
    tm_put(ctx, info, 36, m.attr);
    tm_put(ctx, info, 40, 0u);
    tm_put(ctx, info, 44, static_cast<uint32_t>(m.messages.size()));
    tm_put(ctx, info, 48, m.messages.empty() ? 0u : m.messages.front());
    ctx->r[2] = TM_OK;
}

// ---------------------------------------------------------------------------
// Virtual timers, alarms and system clocks
// ---------------------------------------------------------------------------
uint64_t vtimer_elapsed(const VTimerState& t) {
    if (t.active) {
        return t.current + (tm_now_us() - t.base);
    }
    return t.current;
}

void sceKernelCreateVTimer(CpuContext* ctx) {
    ensure_tm();
    VTimerState t;
    t.name = tm_name(ctx, ctx->r[4]);
    const int32_t id = g_next_vtimer_id++;
    g_vtimers[id] = std::move(t);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteVTimer(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    g_vtimers.erase(it);
    ctx->r[2] = TM_OK;
}

void sceKernelStartVTimer(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    auto& t = it->second;
    if (t.active) {
        t.current = vtimer_elapsed(t);
        t.base = tm_now_us();
    } else {
        t.base = tm_now_us();
        t.current = 0;
        t.active = true;
    }
    ctx->r[2] = TM_OK;
}

void sceKernelStopVTimer(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    auto& t = it->second;
    if (t.active) {
        t.current = vtimer_elapsed(t);
        t.active = false;
    }
    tm_write_clock(ctx, ctx->r[5], t.current);
    ctx->r[2] = TM_OK;
}

void sceKernelGetVTimerTime(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    tm_write_clock(ctx, ctx->r[5], vtimer_elapsed(it->second));
    ctx->r[2] = TM_OK;
}

void sceKernelGetVTimerTimeWide(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = static_cast<uint32_t>(TM_ERR_UNKNOWN_VTID);
        ctx->r[3] = 0;
        return;
    }
    tm_write_wide(ctx, vtimer_elapsed(it->second));
}

void sceKernelGetVTimerBase(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    tm_write_clock(ctx, ctx->r[5], it->second.base);
    ctx->r[2] = TM_OK;
}

void sceKernelGetVTimerBaseWide(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = static_cast<uint32_t>(TM_ERR_UNKNOWN_VTID);
        ctx->r[3] = 0;
        return;
    }
    tm_write_wide(ctx, it->second.base);
}

void sceKernelSetVTimerTime(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    auto& t = it->second;
    const uint64_t previous = vtimer_elapsed(t);
    t.current = tm_read_clock(ctx, ctx->r[5]);
    t.base = tm_now_us();
    tm_write_wide(ctx, previous);
}

void sceKernelSetVTimerTimeWide(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = static_cast<uint32_t>(TM_ERR_UNKNOWN_VTID);
        ctx->r[3] = 0;
        return;
    }
    auto& t = it->second;
    const uint64_t previous = vtimer_elapsed(t);
    t.current = static_cast<uint64_t>(ctx->r[5]) | (static_cast<uint64_t>(ctx->r[6]) << 32);
    t.base = tm_now_us();
    tm_write_wide(ctx, previous);
}

void sceKernelSetVTimerHandler(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    it->second.schedule = tm_read_clock(ctx, ctx->r[5]);
    it->second.handler = ctx->r[6];
    it->second.common = ctx->r[7];
    ctx->r[2] = TM_OK;
}

void sceKernelSetVTimerHandlerWide(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    it->second.schedule = static_cast<uint64_t>(ctx->r[5]) | (static_cast<uint64_t>(ctx->r[6]) << 32);
    it->second.handler = ctx->r[7];
    it->second.common = ctx->r[8];
    ctx->r[2] = TM_OK;
}

void sceKernelCancelVTimerHandler(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    it->second.handler = 0;
    it->second.common = 0;
    it->second.schedule = 0;
    ctx->r[2] = TM_OK;
}

void sceKernelReferVTimerStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_vtimers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_vtimers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_VTID;
        return;
    }
    const auto& t = it->second;
    const uint32_t info = ctx->r[5];
    const uint64_t elapsed = vtimer_elapsed(t);
    tm_put(ctx, info, 0, 72u);
    tm_put_name(ctx, info, 4, t.name);
    tm_put(ctx, info, 36, t.active ? 1u : 0u);
    tm_put(ctx, info, 40, static_cast<uint32_t>(t.base & 0xffffffffu));
    tm_put(ctx, info, 44, static_cast<uint32_t>(t.base >> 32));
    tm_put(ctx, info, 48, static_cast<uint32_t>(elapsed & 0xffffffffu));
    tm_put(ctx, info, 52, static_cast<uint32_t>(elapsed >> 32));
    tm_put(ctx, info, 56, static_cast<uint32_t>(t.schedule & 0xffffffffu));
    tm_put(ctx, info, 60, static_cast<uint32_t>(t.schedule >> 32));
    tm_put(ctx, info, 64, t.handler);
    tm_put(ctx, info, 68, t.common);
    ctx->r[2] = TM_OK;
}

void set_alarm_common(CpuContext* ctx, uint64_t delay_us) {
    ensure_tm();
    AlarmState a;
    a.handler = ctx->r[5];
    a.common = ctx->r[6];
    a.schedule = tm_now_us() + delay_us;
    const int32_t id = g_next_alarm_id++;
    g_alarms[id] = a;
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelSetAlarm(CpuContext* ctx) { set_alarm_common(ctx, ctx->r[4]); }

void sceKernelSetSysClockAlarm(CpuContext* ctx) {
    ensure_tm();
    const uint64_t delay = tm_read_clock(ctx, ctx->r[4]);
    set_alarm_common(ctx, delay);
}

std::optional<uint64_t> next_alarm_time() {
    std::optional<uint64_t> next;
    for (const auto& [id, alarm] : g_alarms) {
        if (alarm.handler != 0 && (!next || alarm.schedule < *next)) next = alarm.schedule;
    }
    return next;
}

/// Runs expired alarm handlers. A handler returns the delay in microseconds until
/// its next call, or 0 to delete the alarm.
void run_due_alarms() {
    if (g_alarms.empty() || !g_guest_running || g_dispatch_disabled) return;
    CpuContext* ctx = guest_tasks().at(g_root_thread)->ctx;
    const uint64_t now = tm_now_us();
    std::vector<int32_t> due;
    for (const auto& [id, alarm] : g_alarms) {
        if (alarm.handler != 0 && alarm.schedule <= now) due.push_back(id);
    }
    for (const int32_t id : due) {
        const auto it = g_alarms.find(id);
        if (it == g_alarms.end()) continue;
        const uint32_t again = call_guest_interrupt(ctx, it->second.handler, it->second.common);
        ++g_wake_generation;
        const auto after = g_alarms.find(id);
        if (after == g_alarms.end()) continue;
        if (again == 0) g_alarms.erase(after);
        else after->second.schedule += again;
    }
}

void sceKernelCancelAlarm(CpuContext* ctx) {
    ensure_tm();
    auto it = g_alarms.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_alarms.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_ALMID;
        return;
    }
    it->second.active = false;
    g_alarms.erase(it);
    ctx->r[2] = TM_OK;
}

void sceKernelReferAlarmStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_alarms.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_alarms.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_ALMID;
        return;
    }
    const auto& a = it->second;
    const uint32_t info = ctx->r[5];
    const uint64_t remaining = a.schedule > tm_now_us() ? a.schedule - tm_now_us() : 0u;
    tm_put(ctx, info, 0, 20u);
    tm_put(ctx, info, 4, static_cast<uint32_t>(remaining & 0xffffffffu));
    tm_put(ctx, info, 8, static_cast<uint32_t>(remaining >> 32));
    tm_put(ctx, info, 12, a.handler);
    tm_put(ctx, info, 16, a.common);
    ctx->r[2] = TM_OK;
}

void sceKernelSysClock2USec(CpuContext* ctx) {
    ensure_tm();
    const uint64_t us = tm_read_clock(ctx, ctx->r[4]);
    tm_put(ctx, ctx->r[5], 0, static_cast<uint32_t>(us / 1000000ull));
    tm_put(ctx, ctx->r[6], 0, static_cast<uint32_t>(us % 1000000ull));
    ctx->r[2] = TM_OK;
}

void sceKernelSysClock2USecWide(CpuContext* ctx) {
    ensure_tm();
    const uint64_t us = static_cast<uint64_t>(ctx->r[4]) | (static_cast<uint64_t>(ctx->r[5]) << 32);
    tm_put(ctx, ctx->r[6], 0, static_cast<uint32_t>(us / 1000000ull));
    tm_put(ctx, ctx->r[7], 0, static_cast<uint32_t>(us % 1000000ull));
    ctx->r[2] = TM_OK;
}

void sceKernelUSec2SysClock(CpuContext* ctx) {
    ensure_tm();
    tm_write_clock(ctx, ctx->r[5], static_cast<uint64_t>(ctx->r[4]));
    ctx->r[2] = TM_OK;
}

void sceKernelUSec2SysClockWide(CpuContext* ctx) {
    ensure_tm();
    tm_write_wide(ctx, static_cast<uint64_t>(ctx->r[4]));
}

void sceKernelRegisterThreadEventHandler(CpuContext* ctx) {
    ensure_tm();
    const uint32_t thread_id = ctx->r[5];
    if (thread_id != 0 && !g_threads.contains(static_cast<int32_t>(thread_id))) {
        ctx->r[2] = TM_ERR_UNKNOWN_THID;
        return;
    }
    const int32_t mask = static_cast<int32_t>(ctx->r[6]);
    if (mask == 0 || (mask & ~0x0f) != 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    ThreadEventHandlerState h;
    h.name = tm_name(ctx, ctx->r[4]);
    h.thread_id = static_cast<int32_t>(thread_id);
    h.mask = mask;
    h.handler = ctx->r[7];
    h.common = ctx->r[8];
    const int32_t id = g_next_teh_id++;
    g_thread_event_handlers[id] = std::move(h);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelReleaseThreadEventHandler(CpuContext* ctx) {
    ensure_tm();
    auto it = g_thread_event_handlers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_thread_event_handlers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_TEID;
        return;
    }
    g_thread_event_handlers.erase(it);
    ctx->r[2] = TM_OK;
}

void sceKernelReferThreadEventHandlerStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_thread_event_handlers.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_thread_event_handlers.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_TEID;
        return;
    }
    const auto& h = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 52u);
    tm_put_name(ctx, info, 4, h.name);
    tm_put(ctx, info, 36, static_cast<uint32_t>(h.thread_id));
    tm_put(ctx, info, 40, static_cast<uint32_t>(h.mask));
    tm_put(ctx, info, 44, h.handler);
    tm_put(ctx, info, 48, h.common);
    ctx->r[2] = TM_OK;
}

void sceKernelReferSystemStatus(CpuContext* ctx) {
    ensure_tm();
    const uint32_t info = ctx->r[4];
    tm_put(ctx, info, 0, 36u);
    tm_put(ctx, info, 4, 0u);
    tm_put(ctx, info, 8, 0u);
    tm_put(ctx, info, 12, 0u);
    tm_put(ctx, info, 16, 0u);
    tm_put(ctx, info, 20, 0u);
    tm_put(ctx, info, 24, 0u);
    tm_put(ctx, info, 28, 0u);
    tm_put(ctx, info, 32, 0u);
    ctx->r[2] = TM_OK;
}

void sceKernelReferGlobalProfiler(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = TM_OK;
}

void sceKernelReferThreadProfiler(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = static_cast<uint32_t>(g_current_thread);
}

void sceKernelReferCallbackStatus(CpuContext* ctx) {
    ensure_tm();
    auto it = g_callbacks.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_callbacks.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_CBID;
        return;
    }
    const auto& cb = it->second;
    const uint32_t info = ctx->r[5];
    tm_put(ctx, info, 0, 56u);
    tm_put_name(ctx, info, 4, cb.name);
    tm_put(ctx, info, 36, static_cast<uint32_t>(g_current_thread));
    tm_put(ctx, info, 40, cb.func);
    tm_put(ctx, info, 44, cb.arg);
    tm_put(ctx, info, 48, cb.notify_count);
    tm_put(ctx, info, 52, cb.notify_arg);
    ctx->r[2] = TM_OK;
}

void sceKernelGetCallbackNest(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = 0u;
}

// Guest return trampolines and the TLS pool family (6.x+ ThreadMan features
// whose exact workarea layout is not publicly documented in PSPSDK). These
// remain safe stubs; see the verdict comments at their registration sites.
void tm_stub_ok(CpuContext* ctx) { ctx->r[2] = 0u; }
void tm_stub_id(CpuContext* ctx) { ctx->r[2] = 1u; }
void tm_stub_zero_wide(CpuContext* ctx) { ctx->r[2] = 0u; ctx->r[3] = 0u; }
void tm_stub_return_from_callback(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_return_from_change_stack(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_return_from_timer(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_allocate_tlspl(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_create_tlspl(CpuContext* ctx) { tm_stub_id(ctx); }
void tm_stub_delete_tlspl(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_free_tlspl(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_refer_tlspl(CpuContext* ctx) { tm_stub_ok(ctx); }

void sceKernelExitGameWithStatus(CpuContext* ctx) {
    g_guest_exit_status = static_cast<int32_t>(ctx->r[4]);
    ctx->halted = true;
    ctx->r[2] = 0u;
    guest_exit();
}

} // namespace

// ---------------------------------------------------------------------------
// Shared entry points used by Kernel_Library / InterruptManager exports.
// ---------------------------------------------------------------------------
bool tm_initialized() { return !g_threads.empty(); }

void tm_exit_game(CpuContext* ctx) {
    ensure_tm();
    ctx->halted = true;
    ctx->r[2] = TM_OK;
    guest_exit();
}

int32_t run_guest_main(CpuContext* ctx, uint32_t entry, uint32_t image_end) {
    if (g_guest_running) throw std::logic_error("run_guest_main is not reentrant");
    g_threads.clear();
    g_alarms.clear();
    ensure_tm();
    g_dispatch_disabled = 0;
    g_guest_exiting = g_guest_stalled = false;
    g_guest_exit_status = 0;
    g_guest_failure = nullptr;
    // Keep partition allocations clear of the loaded program.
    g_heap_holes.clear();
    g_heap_cursor = std::max(g_heap_cursor, (image_end + 0xffu) & ~0xffu);
    g_guest_running = true;

    auto root = std::make_unique<GuestTask>();
    root->ctx = ctx;
    root->fiber = Fiber::adopt_current();
    GuestTask& root_task = *root;
    guest_tasks().clear();
    guest_tasks()[g_root_thread] = std::move(root);
    const auto stop = [] {
        dead_tasks().clear();
        guest_tasks().clear();
        g_free_stacks.clear();
        g_heap_top = 0x09F00000u;
        g_guest_running = false;
        g_current_thread = g_root_thread;
    };
    try {
        try {
            anypsp::dispatch(ctx, entry);
        } catch (const GuestThreadExit&) {
        }
        // module_start returned; the program lives on in the threads it started.
        root_task.done = true;
        g_threads.at(g_root_thread).status = TM_THREAD_STOPPED;
        ++g_wake_generation;
        while (guest_tasks().size() > 1) {
            const int32_t next = wait_for_guest_thread();
            if (next == 0) {
                g_guest_stalled = true;
                break;
            }
            switch_guest_thread(next);
        }
    } catch (const GuestExit&) {
    } catch (...) {
        stop();
        throw;
    }
    if (g_guest_stalled && !g_guest_exiting) {
        std::fflush(stdout);
        std::fprintf(stderr, "[AnyPSP] Stopped: every remaining guest thread waits without a timeout.\n");
        for (const auto& [uid, task] : guest_tasks()) {
            const auto info = g_threads.find(uid);
            if (task->done || info == g_threads.end()) continue;
            std::fprintf(stderr, "  thread %d \"%s\" priority=%d wait_type=%d wait_id=%d pc=0x%08X\n", uid,
                         info->second.name.c_str(), info->second.priority, info->second.wait_type,
                         info->second.wait_id, task->ctx->pc);
        }
    }
    const auto failure = g_guest_failure;
    stop();
    if (failure) std::rethrow_exception(failure);
    return g_guest_exit_status;
}

uint32_t tm_alloc_user_memory(uint32_t size) {
    const uint64_t aligned = (static_cast<uint64_t>(size) + 63ull) & ~63ull;
    const uint32_t start = (g_heap_cursor + 63u) & ~63u;
    if (aligned == 0 || start >= g_heap_top || aligned > g_heap_top - start) return 0;
    g_heap_cursor = start + static_cast<uint32_t>(aligned);
    return start;
}

bool guest_runtime_active() { return g_guest_running; }
void guest_reschedule() { guest_wake(); }

std::pair<uint32_t, uint32_t> call_guest_function(CpuContext* ctx, uint32_t func, const std::array<uint32_t, 12>& args) {
    if (func == 0 || !ctx || !ctx->mem || !ctx->dispatch_table) return {0, 0};
    const auto registers = ctx->r;
    ctx->r[29] -= 32;
    for (uint32_t i = 0; i < 8; ++i) ctx->r[4 + i] = args[i];
    for (uint32_t i = 8; i < 12; ++i) ctx->mem->write_u32(ctx->r[29] + (i - 8) * 4, args[i]);
    ctx->r[31] = 0;
    anypsp::dispatch(ctx, func);
    const std::pair result{ctx->r[2], ctx->r[3]};
    ctx->r = registers;
    return result;
}

uint32_t call_guest_interrupt(CpuContext* ctx, uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2) {
    if (func == 0 || !ctx || !ctx->dispatch_table) return 0;
    struct Restore {
        CpuContext* ctx;
        CpuContext saved;
        int32_t dispatch_disabled;
        ~Restore() {
            // Keep the vector's storage: outer dispatch() frames refer to it.
            auto call_stack = std::move(ctx->call_stack);
            const bool halted = ctx->halted;
            *ctx = saved;
            ctx->call_stack = std::move(call_stack);
            ctx->halted = halted;
            g_dispatch_disabled = dispatch_disabled;
        }
    } restore{ctx, *ctx, g_dispatch_disabled};
    g_dispatch_disabled = 1;
    ctx->r[4] = a0;
    ctx->r[5] = a1;
    ctx->r[6] = a2;
    ctx->r[31] = 0;
    anypsp::dispatch(ctx, func);
    return ctx->r[2];
}

bool guest_delay_us(CpuContext* ctx, uint64_t usec, bool callbacks) {
    return guest_sleep(ctx, usec, callbacks);
}

void tm_register_exit_callback(CpuContext* ctx) { sceKernelRegisterExitCallback(ctx); }
void tm_get_thread_id(CpuContext* ctx) { sceKernelGetThreadId(ctx); }
void tm_check_thread_stack(CpuContext* ctx) { sceKernelCheckThreadStack(ctx); }
void tm_lock_lwmutex(CpuContext* ctx) { sceKernelLockLwMutex(ctx); }
void tm_trylock_lwmutex(CpuContext* ctx) { sceKernelTryLockLwMutex(ctx); }
void tm_trylock_lwmutex_600(CpuContext* ctx) { sceKernelTryLockLwMutex600(ctx); }
void tm_unlock_lwmutex(CpuContext* ctx) { sceKernelUnlockLwMutex(ctx); }
void tm_refer_lwmutex_status(CpuContext* ctx) { sceKernelReferLwMutexStatus(ctx); }

bool kernel_callback_exists(uint32_t id) {
    return g_callbacks.contains(static_cast<int32_t>(id));
}

bool notify_kernel_callback(uint32_t id, uint32_t arg) {
    auto it = g_callbacks.find(static_cast<int32_t>(id));
    if (it == g_callbacks.end())
        return false;
    auto& cb = it->second;
    if (cb.notify_count < UINT32_MAX)
        ++cb.notify_count;
    cb.notify_arg = arg;
    ++g_wake_generation; // a CB wait in the owning thread may now run it
    return true;
}

void reg_threadman_kernel_aliases(nid::NidRegistry& reg) {
    reg.register_by_name("ThreadManForKernel", "sceKernelAllocateFpl", &sceKernelAllocateFpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelAllocateVpl", &sceKernelAllocateVpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelAllocateVplCB", &sceKernelAllocateVplCB, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCancelAlarm", &sceKernelCancelAlarm, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCancelReceiveMbx", &sceKernelCancelReceiveMbx, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCancelVpl", &sceKernelCancelVpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelClearEventFlag", &sceKernelClearEventFlag, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCreateEventFlag", &sceKernelCreateEventFlag, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCreateFpl", &sceKernelCreateFpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCreateMbx", &sceKernelCreateMbx, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCreateSema", &sceKernelCreateSema, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCreateThread", &sceKernelCreateThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelCreateVpl", &sceKernelCreateVpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelDelayThread", &sceKernelDelayThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelDeleteEventFlag", &sceKernelDeleteEventFlag, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelDeleteFpl", &sceKernelDeleteFpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelDeleteMbx", &sceKernelDeleteMbx, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelDeleteSema", &sceKernelDeleteSema, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelDeleteThread", &sceKernelDeleteThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelDeleteVpl", &sceKernelDeleteVpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelExitDeleteThread", &sceKernelExitDeleteThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelExitThread", &sceKernelExitThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelFreeVpl", &sceKernelFreeVpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetSystemTime", &sceKernelGetSystemTime, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetSystemTimeLow", &sceKernelGetSystemTimeLow, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetSystemTimeWide", &sceKernelGetSystemTimeWide, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetThreadCurrentPriority", &sceKernelGetThreadCurrentPriority, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetThreadExitStatus", &sceKernelGetThreadExitStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetThreadId", &sceKernelGetThreadId, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetThreadmanIdList", &sceKernelGetThreadmanIdList, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelGetThreadmanIdType", &sceKernelGetThreadmanIdType, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelNotifyCallback", &sceKernelNotifyCallback, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelPollEventFlag", &sceKernelPollEventFlag, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelPollMbx", &sceKernelPollMbx, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelPollSema", &sceKernelPollSema, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReceiveMbx", &sceKernelReceiveMbx, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReceiveMbxCB", &sceKernelReceiveMbxCB, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferAlarmStatus", &sceKernelReferAlarmStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferCallbackStatus", &sceKernelReferCallbackStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferEventFlagStatus", &sceKernelReferEventFlagStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferFplStatus", &sceKernelReferFplStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferMbxStatus", &sceKernelReferMbxStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferMsgPipeStatus", &sceKernelReferMsgPipeStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferSemaStatus", &sceKernelReferSemaStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferThreadEventHandlerStatus", &sceKernelReferThreadEventHandlerStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferThreadStatus", &sceKernelReferThreadStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferVTimerStatus", &sceKernelReferVTimerStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelReferVplStatus", &sceKernelReferVplStatus, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelResumeDispatchThread", &sceKernelResumeDispatchThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelResumeThread", &sceKernelResumeThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelSendMbx", &sceKernelSendMbx, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelSetAlarm", &sceKernelSetAlarm, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelSetEventFlag", &sceKernelSetEventFlag, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelSetSysClockAlarm", &sceKernelSetSysClockAlarm, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelSignalSema", &sceKernelSignalSema, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelStartThread", &sceKernelStartThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelSuspendDispatchThread", &sceKernelSuspendDispatchThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelSuspendThread", &sceKernelSuspendThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelTerminateDeleteThread", &sceKernelTerminateDeleteThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelTerminateThread", &sceKernelTerminateThread, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelTryAllocateFpl", &sceKernelTryAllocateFpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelTryAllocateVpl", &sceKernelTryAllocateVpl, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelWaitEventFlag", &sceKernelWaitEventFlag, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelWaitSema", &sceKernelWaitSema, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelWaitThreadEnd", &sceKernelWaitThreadEnd, true);
}

void reg_sysmem_kernel_aliases(nid::NidRegistry& reg) {
    reg.register_by_name("SysMemForKernel", "sceKernelAllocPartitionMemory", &sceKernelAllocPartitionMemory, true);
    reg.register_by_name("SysMemForKernel", "sceKernelFreePartitionMemory", &sceKernelFreePartitionMemory, true);
    reg.register_by_name("SysMemForKernel", "sceKernelGetBlockHeadAddr", &sceKernelGetBlockHeadAddr, true);
    reg.register_by_name("SysMemForKernel", "sceKernelPartitionMaxFreeMemSize", &sceKernelMaxFreeMemSize, true);
    reg.register_by_name("SysMemForKernel", "sceKernelPartitionTotalFreeMemSize", &sceKernelTotalFreeMemSize, true);
}

void register_sce_kernel(nid::NidRegistry& reg) {
    reg.register_by_name("LoadExecForUser", "sceKernelExitGame", &sceKernelExitGame, true);
    reg.register_by_name("LoadExecForUser", "sceKernelRegisterExitCallback", &sceKernelRegisterExitCallback, true);
    reg.register_by_name("LoadExecForUser", "sceKernelLoadExec", &sceKernelLoadExec, true);
    reg.register_by_name("LoadExecForUser", "sceKernelExitGameWithStatus", &sceKernelExitGameWithStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateThread", &sceKernelCreateThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelStartThread", &sceKernelStartThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWaitThreadEnd", &sceKernelWaitThreadEnd, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteThread", &sceKernelDeleteThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTerminateThread", &sceKernelTerminateThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadId", &sceKernelGetThreadId, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSleepThread", &sceKernelSleepThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSleepThreadCB", &sceKernelSleepThreadCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelayThread", &sceKernelDelayThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelExitDeleteThread", &sceKernelExitDeleteThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelExitThread", &sceKernelExitThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWaitThreadEndCB", &sceKernelWaitThreadEndCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWakeupThread", &sceKernelWakeupThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelChangeThreadPriority", &sceKernelChangeThreadPriority, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadStatus", &sceKernelReferThreadStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateSema", &sceKernelCreateSema, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteSema", &sceKernelDeleteSema, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWaitSema", &sceKernelWaitSema, true);
    reg.register_by_name("ThreadManForUser", "sceKernelPollSema", &sceKernelPollSema, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSignalSema", &sceKernelSignalSema, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateEventFlag", &sceKernelCreateEventFlag, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteEventFlag", &sceKernelDeleteEventFlag, true);
    reg.register_by_name("ThreadManForUser", "sceKernelClearEventFlag", &sceKernelClearEventFlag, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetEventFlag", &sceKernelSetEventFlag, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWaitEventFlag", &sceKernelWaitEventFlag, true);
    reg.register_by_name("ThreadManForUser", "sceKernelPollEventFlag", &sceKernelPollEventFlag, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferEventFlagStatus", &sceKernelReferEventFlagStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateMutex", &sceKernelCreateMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelLockMutex", &sceKernelLockMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelUnlockMutex", &sceKernelUnlockMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteMutex", &sceKernelDeleteMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateLwMutex", &sceKernelCreateLwMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteLwMutex", &sceKernelDeleteLwMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateMsgPipe", &sceKernelCreateMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteMsgPipe", &sceKernelDeleteMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSendMsgPipe", &sceKernelSendMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTrySendMsgPipe", &sceKernelTrySendMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReceiveMsgPipe", &sceKernelReceiveMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTryReceiveMsgPipe", &sceKernelTryReceiveMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferMsgPipeStatus", &sceKernelReferMsgPipeStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateCallback", &sceKernelCreateCallback, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteCallback", &sceKernelDeleteCallback, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCheckCallback", &sceKernelCheckCallback, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetSystemTimeLow", &sceKernelGetSystemTimeLow, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetSystemTimeWide", &sceKernelGetSystemTimeWide, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetSystemTime", &sceKernelGetSystemTime, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadCurrentPriority", &sceKernelGetThreadCurrentPriority, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateFpl", &sceKernelCreateFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteFpl", &sceKernelDeleteFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelAllocateFpl", &sceKernelAllocateFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelFreeFpl", &sceKernelFreeFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferFplStatus", &sceKernelReferFplStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateVpl", &sceKernelCreateVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteVpl", &sceKernelDeleteVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelAllocateVpl", &sceKernelAllocateVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelFreeVpl", &sceKernelFreeVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferVplStatus", &sceKernelReferVplStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateMbx", &sceKernelCreateMbx, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteMbx", &sceKernelDeleteMbx, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSendMbx", &sceKernelSendMbx, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReceiveMbx", &sceKernelReceiveMbx, true);
    reg.register_by_name("ThreadManForUser", "sceKernelPollMbx", &sceKernelPollMbx, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReceiveMbxCB", &sceKernelReceiveMbxCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateVTimer", &sceKernelCreateVTimer, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteVTimer", &sceKernelDeleteVTimer, true);
    reg.register_by_name("ThreadManForUser", "sceKernelStartVTimer", &sceKernelStartVTimer, true);
    reg.register_by_name("ThreadManForUser", "sceKernelStopVTimer", &sceKernelStopVTimer, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetVTimerTime", &sceKernelGetVTimerTime, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetAlarm", &sceKernelSetAlarm, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelAlarm", &sceKernelCancelAlarm, true);
    reg.register_by_name("ThreadManForUser", "sceKernelRotateThreadReadyQueue", &sceKernelRotateThreadReadyQueue, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelayThreadCB", &sceKernelDelayThreadCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelChangeThreadDefaultPriority", &sceKernelChangeThreadDefaultPriority, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReleaseWaitThread", &sceKernelReleaseWaitThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelChangeCurrentThreadAttr", &sceKernelChangeCurrentThreadAttr, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadRunStatus", &sceKernelReferThreadRunStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadmanIdList", &sceKernelGetThreadmanIdList, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferSemaStatus", &sceKernelReferSemaStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTerminateDeleteThread", &sceKernelTerminateDeleteThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelResumeThread", &sceKernelResumeThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSuspendThread", &sceKernelSuspendThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelNotifyCallback", &sceKernelNotifyCallback, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadStackFreeSize", &sceKernelGetThreadStackFreeSize, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWaitSemaCB", &sceKernelWaitSemaCB, true);
    // Additional ThreadManForUser
    reg.register_by_name("ThreadManForUser", "_sceKernelAllocateTlspl", &tm_stub_allocate_tlspl, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelExitThread", &sceKernelExitThread, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelLockLwMutex", &sceKernelLockLwMutex, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelLockLwMutexCB", &sceKernelLockLwMutexCB, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelReturnFromCallback", &tm_stub_return_from_callback, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelReturnFromChangeStack", &tm_stub_return_from_change_stack, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelReturnFromTimerHandler", &tm_stub_return_from_timer, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelTryLockLwMutex", &sceKernelTryLockLwMutex, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelUnlockLwMutex", &sceKernelUnlockLwMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelAllocateFplCB", &sceKernelAllocateFplCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelAllocateVplCB", &sceKernelAllocateVplCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelCallback", &sceKernelCancelCallback, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelEventFlag", &sceKernelCancelEventFlag, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelFpl", &sceKernelCancelFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelMsgPipe", &sceKernelCancelMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelMutex", &sceKernelCancelMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelReceiveMbx", &sceKernelCancelReceiveMbx, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelSema", &sceKernelCancelSema, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelVTimerHandler", &sceKernelCancelVTimerHandler, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelVpl", &sceKernelCancelVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelWakeupThread", &sceKernelCancelWakeupThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCheckThreadStack", &sceKernelCheckThreadStack, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateTlspl", &tm_stub_create_tlspl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDcacheWritebackAll", &sceKernelDcacheWritebackAll, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDcacheWritebackInvalidateAll", &sceKernelDcacheWritebackInvalidateAll, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelaySysClockThread", &sceKernelDelaySysClockThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelaySysClockThreadCB", &sceKernelDelaySysClockThreadCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteTlspl", &tm_stub_delete_tlspl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDonateWakeupThread", &sceKernelDonateWakeupThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelExtendThreadStack", &sceKernelExtendThreadStack, true);
    reg.register_by_name("ThreadManForUser", "sceKernelFreeTlspl", &tm_stub_free_tlspl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetCallbackCount", &sceKernelGetCallbackCount, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetCallbackNest", &sceKernelGetCallbackNest, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadExitStatus", &sceKernelGetThreadExitStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadmanIdType", &sceKernelGetThreadmanIdType, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetVTimerBase", &sceKernelGetVTimerBase, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetVTimerBaseWide", &sceKernelGetVTimerBaseWide, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetVTimerTimeWide", &sceKernelGetVTimerTimeWide, true);
    reg.register_by_name("ThreadManForUser", "sceKernelLibcClock", &sceKernelLibcClock, true);
    reg.register_by_name("ThreadManForUser", "sceKernelLibcGettimeofday", &sceKernelLibcGettimeofday, true);
    reg.register_by_name("ThreadManForUser", "sceKernelLockMutexCB", &sceKernelLockMutexCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReceiveMsgPipeCB", &sceKernelReceiveMsgPipeCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferAlarmStatus", &sceKernelReferAlarmStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferCallbackStatus", &sceKernelReferCallbackStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferGlobalProfiler", &sceKernelReferGlobalProfiler, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferLwMutexStatusByID", &sceKernelReferLwMutexStatusByID, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferMbxStatus", &sceKernelReferMbxStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferMutexStatus", &sceKernelReferMutexStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferSystemStatus", &sceKernelReferSystemStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadEventHandlerStatus", &sceKernelReferThreadEventHandlerStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadProfiler", &sceKernelReferThreadProfiler, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferTlsplStatus", &tm_stub_refer_tlspl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferVTimerStatus", &sceKernelReferVTimerStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelRegisterThreadEventHandler", &sceKernelRegisterThreadEventHandler, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReleaseThreadEventHandler", &sceKernelReleaseThreadEventHandler, true);
    reg.register_by_name("ThreadManForUser", "sceKernelResumeDispatchThread", &sceKernelResumeDispatchThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSendMsgPipeCB", &sceKernelSendMsgPipeCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetSysClockAlarm", &sceKernelSetSysClockAlarm, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerHandler", &sceKernelSetVTimerHandler, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerHandlerWide", &sceKernelSetVTimerHandlerWide, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerTime", &sceKernelSetVTimerTime, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerTimeWide", &sceKernelSetVTimerTimeWide, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSuspendDispatchThread", &sceKernelSuspendDispatchThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSysClock2USec", &sceKernelSysClock2USec, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSysClock2USecWide", &sceKernelSysClock2USecWide, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTryAllocateFpl", &sceKernelTryAllocateFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTryAllocateVpl", &sceKernelTryAllocateVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTryLockMutex", &sceKernelTryLockMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelUSec2SysClock", &sceKernelUSec2SysClock, true);
    reg.register_by_name("ThreadManForUser", "sceKernelUSec2SysClockWide", &sceKernelUSec2SysClockWide, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWaitEventFlagCB", &sceKernelWaitEventFlagCB, true);

    reg.register_by_name("SysMemUserForUser", "sceKernelAllocPartitionMemory", &sceKernelAllocPartitionMemory, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelFreePartitionMemory", &sceKernelFreePartitionMemory, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelGetBlockHeadAddr", &sceKernelGetBlockHeadAddr, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelMaxFreeMemSize", &sceKernelMaxFreeMemSize, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelTotalFreeMemSize", &sceKernelTotalFreeMemSize, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelDevkitVersion", &sceKernelDevkitVersion, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetCompiledSdkVersion", &sceKernelSetCompiledSdkVersion, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelGetCompiledSdkVersion", &sceKernelGetCompiledSdkVersion, true);
    reg.register_by_name("UtilsForUser", "sceKernelLibcGettimeofday", &sceKernelLibcGettimeofday, true);
    reg.register_by_name("UtilsForUser", "sceKernelLibcTime", &sceKernelLibcTime, true);
    reg.register_by_name("UtilsForUser", "sceKernelLibcClock", &sceKernelLibcClock, true);
    reg.register_by_name("UtilsForUser", "sceKernelUtilsMd5Digest", &tm_stub_ok, true);
    reg.register_by_name("UtilsForUser", "sceKernelDcacheWritebackAll", &sceKernelDcacheWritebackAll, true);
    reg.register_by_name("UtilsForUser", "sceKernelDcacheWritebackInvalidateAll", &sceKernelDcacheWritebackInvalidateAll, true);
    reg.register_by_name("UtilsForUser", "sceKernelIcacheInvalidateAll", &sceKernelIcacheInvalidateAll, true);
    reg.register_by_name("UtilsForUser", "sceKernelDcacheWritebackInvalidateRange", &sceKernelDcacheWritebackInvalidateRange, true);
    reg.register_by_name("UtilsForUser", "sceKernelDcacheInvalidateRange", &sceKernelDcacheInvalidateRange, true);
    reg.register_by_name("UtilsForUser", "sceKernelDcacheWritebackRange", &sceKernelDcacheWritebackRange, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModule", &sceKernelLoadModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelStartModule", &sceKernelStartModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelStopModule", &sceKernelStopModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelUnloadModule", &sceKernelUnloadModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelSelfStopUnloadModule", &sceKernelSelfStopUnloadModule, true);
    // Additional ModuleMgrForUser: still safe stubs (module loading is not
    // implemented beyond ID allocation); see report.
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleGPByAddress", &tm_stub_ok, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleId", &tm_stub_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleIdByAddress", &tm_stub_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleIdList", &tm_stub_ok, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleBufferUsbWlan", &tm_stub_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleByID", &tm_stub_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleMs", &tm_stub_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelQueryModuleInfo", &tm_stub_ok, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelStopUnloadSelfModule", &sceKernelSelfStopUnloadModule, true);
    // Additional SysMemUserForUser
    reg.register_by_name("SysMemUserForUser", "sceKernelGetPTRIG", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetPTRIG", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelPrintf", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelQueryMemoryInfo", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetCompilerVersion", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetUsersystemLibWork", &tm_stub_ok, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("SysMemForKernel", 0x5E8DCA05u, "sceKernelDevkitVersion",
                         &sceKernelDevkitVersion, true);
    reg.register_handler("SysMemForKernel", 0xFE9BC18Bu, "sceKernelDevkitVersion",
                         &sceKernelDevkitVersion, true);
}

} // namespace anypsp::prx
