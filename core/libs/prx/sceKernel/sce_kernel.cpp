#include "libs/prx/KernelLibrary/kernel_interrupts.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceAtrac/atrac_context.hpp"
#include "libs/prx/sceGe/sce_ge.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/load_exec.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "libs/prx/scePower/sce_power.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/fiber.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/guest_stacks.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anypsp::prx {

void guest_poll(CpuContext* ctx);
namespace {

// ---------------------------------------------------------------------------
// ThreadMan error codes. Values up to 0x800201c2 come from PSPSDK's public
// pspkerror.h; the mutex/lwmutex codes follow PPSSPP's ErrorCodes.h.
// ---------------------------------------------------------------------------
constexpr uint32_t TM_OK = 0u;
constexpr uint32_t TM_ERR_ILLEGAL_ADDR = 0x8002006au;
constexpr uint32_t TM_ERR_ILLEGAL_CONTEXT = 0x80020064u;
constexpr uint32_t TM_ERR_ERROR = 0x80020001u; // missing name
constexpr uint32_t TM_ERR_UNKNOWN_UID = 0x800200cbu;
constexpr uint32_t TM_ERR_ILLEGAL_PERM = 0x800200d1u;
constexpr uint32_t TM_ERR_ILLEGAL_ARGUMENT = 0x800200d2u;
constexpr uint32_t TM_ERR_ACCESS = 0x800200d3u;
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
constexpr uint32_t TM_ERR_SUSPENDED = 0x800201a3u;
constexpr uint32_t TM_ERR_NOT_SUSPENDED = 0x800201a5u;
constexpr uint32_t TM_ERR_NOT_WAITING = 0x800201a6u;
constexpr uint32_t TM_ERR_ILLEGAL_TYPE = 0x800201bbu;
constexpr uint32_t TM_ERR_INTERRUPTS_DISABLED = 0x80020066u;
constexpr uint32_t TM_ERR_NOT_DORMANT = 0x800201a4u;
constexpr uint32_t TM_ERR_ILLEGAL_WAIT_MODE = 0x80020195u;
constexpr uint32_t TM_ERR_CAN_NOT_WAIT = 0x800201a7u;
constexpr uint32_t TM_ERR_WAIT_TIMEOUT = 0x800201a8u;
constexpr uint32_t TM_ERR_WAIT_CANCEL = 0x800201a9u;
constexpr uint32_t TM_ERR_THREAD_TERMINATED = 0x800201acu;
constexpr uint32_t TM_ERR_RELEASE_WAIT = 0x800201aau;
constexpr uint32_t TM_ERR_WAIT_DELETE = 0x800201b5u;
constexpr uint32_t TM_ERR_SEMA_ZERO = 0x800201adu;
constexpr uint32_t TM_ERR_SEMA_OVF = 0x800201aeu;
constexpr uint32_t TM_ERR_EVF_COND = 0x800201afu;
constexpr uint32_t TM_ERR_EVF_MULTI = 0x800201b0u;
constexpr uint32_t TM_ERR_EVF_ILPAT = 0x800201b1u;
constexpr uint32_t TM_ERR_ILLEGAL_MEMSIZE = 0x800201b7u;
constexpr uint32_t TM_ERR_MBX_NOMSG = 0x800201b2u;
constexpr uint32_t TM_ERR_MPP_FULL = 0x800201b3u;
constexpr uint32_t TM_ERR_MPP_EMPTY = 0x800201b4u;
constexpr uint32_t TM_ERR_ILLEGAL_MEMBLOCK = 0x800201b6u;
constexpr uint32_t TM_ERR_ILLEGAL_COUNT = 0x800201bdu;
constexpr uint32_t TM_ERR_UNKNOWN_VTID = 0x800201beu;
constexpr uint32_t TM_ERR_ILLEGAL_VTID = 0x800201bfu;
constexpr uint32_t TM_ERR_ILLEGAL_SIZE = 0x800201bcu;
constexpr uint32_t TM_ERR_MBX_CORRUPT = 0x800201c9u;
constexpr uint32_t TM_ERR_MUTEX_NOT_FOUND = 0x800201c3u;
constexpr uint32_t TM_ERR_MUTEX_LOCKED = 0x800201c4u;
constexpr uint32_t TM_ERR_MUTEX_UNLOCKED = 0x800201c5u;
constexpr uint32_t TM_ERR_MUTEX_LOCK_OVERFLOW = 0x800201c6u;
constexpr uint32_t TM_ERR_MUTEX_UNLOCK_UNDERFLOW = 0x800201c7u;
constexpr uint32_t TM_ERR_MUTEX_RECURSIVE = 0x800201c8u;
constexpr uint32_t TM_ERR_LWMUTEX_NOT_FOUND = 0x800201cau;
constexpr uint32_t TM_ERR_LWMUTEX_LOCKED = 0x800201cbu;
constexpr uint32_t TM_ERR_LWMUTEX_UNLOCKED = 0x800201ccu;
constexpr uint32_t TM_ERR_LWMUTEX_LOCK_OVERFLOW = 0x800201cdu;
constexpr uint32_t TM_ERR_LWMUTEX_UNLOCK_UNDERFLOW = 0x800201ceu;
constexpr uint32_t TM_ERR_LWMUTEX_RECURSIVE = 0x800201cfu;
constexpr uint32_t TM_ERR_UNKNOWN_TLSID = 0x800201d0u;
constexpr uint32_t TM_ERR_TLS_FULL = 0x800201d1u;
constexpr uint32_t TM_ERR_TLS_BUSY = 0x800201d2u;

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
constexpr uint32_t TM_EVENT_WAITCLEARALL = 0x10u;
constexpr uint32_t TM_EVENT_WAITCLEAR = 0x20u;
// Wait queue order, for every object type that has one.
constexpr uint32_t TM_ATTR_PRIORITY = 0x100u;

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
constexpr int32_t TM_WAIT_LWMUTEX = 14;
constexpr int32_t TM_WAIT_TLS = 15;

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

uint64_t tm_now_us() { return host_now_us(); }

uint64_t tm_sys_us() { return host_date_us(); }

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

/// Builds a status structure and copies as much of it as the caller's size field asks
/// for. A size of zero copies nothing.
class StatusWriter {
public:
    explicit StatusWriter(uint32_t size) : bytes_(size, 0) { put(0, size); }
    StatusWriter& put(uint32_t offset, uint32_t value) {
        std::memcpy(bytes_.data() + offset, &value, sizeof(value));
        return *this;
    }
    StatusWriter& put_wide(uint32_t offset, uint64_t value) {
        std::memcpy(bytes_.data() + offset, &value, sizeof(value));
        return *this;
    }
    StatusWriter& name(uint32_t offset, const std::string& text) {
        std::memcpy(bytes_.data() + offset, text.data(), std::min<size_t>(text.size(), 31));
        return *this;
    }
    void finish(CpuContext* ctx, uint32_t address) const {
        const size_t size = std::min<size_t>(tm_u32(ctx, address), bytes_.size());
        if (size != 0 && tm_readable(ctx, address, size)) {
            ctx->mem->write_block(address, bytes_.data(), size);
        }
        ctx->r[2] = TM_OK;
    }

private:
    std::vector<uint8_t> bytes_;
};

void tm_sleep_us(uint64_t usec) {
    if (usec > 0 && usec <= 100000ull) {
        host_sleep_until_us(tm_now_us() + usec);
    }
}

// ---------------------------------------------------------------------------
// Thread state
// ---------------------------------------------------------------------------
int32_t next_uid();
std::unordered_map<int32_t, struct ThreadState> g_threads;
int32_t g_current_thread = 1;
int32_t g_root_thread = 1; // the module_start thread
int32_t g_dispatch_disabled = 0;

constexpr uint32_t TM_ATTR_LOW_STACK = 0x00400000u;
constexpr uint32_t TM_ATTR_NO_FILL_STACK = 0x00100000u;
constexpr uint32_t TM_ATTR_CLEAR_STACK = 0x00200000u;
constexpr uint32_t TM_ATTR_VFPU = 0x00004000u;
constexpr uint32_t TM_ATTR_USER = 0x800000ffu;         // always set for user threads
constexpr uint32_t TM_ATTR_KEPT = 0x00706000u;         // reported back by ReferThreadStatus
constexpr uint32_t TM_ATTR_REJECTED = 0x070f9f00u;
constexpr uint32_t TM_ATTR_HIGH_MEMORY = 0x4000u; // pools: take the block from the top

struct ThreadState {
    int32_t uid = 0;
    std::string name;
    uint32_t entry = 0;
    uint32_t stack_addr = 0;
    uint32_t stack_size = 0;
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
    bool delayed_before = false; // the first short delay behaves differently
    int32_t callback_depth = 0;
    uint32_t last_vblank = 0; // at which its last vblank wait ended
    uint64_t run_clocks = 0;

    /// Status as ReferThreadStatus shows it.
    uint32_t visible_status() const {
        if (!suspended) return static_cast<uint32_t>(status);
        return status == TM_THREAD_WAITING ? TM_THREAD_WAITING | TM_THREAD_SUSPEND : TM_THREAD_SUSPEND;
    }
};

/// Stack of the thread that runs module_start, at the top of user memory.
uint32_t g_root_stack_size = 0x40000u;
uint32_t root_stack() { return sysmem::user_end() - g_root_stack_size; }

/// Stack for interrupt handlers, at the end of kernel memory.
constexpr uint32_t kInterruptPartition = 4;
constexpr uint32_t kInterruptStackSize = 0x4000u;
constexpr uint32_t kInterruptStackTop = sysmem::kVolatileStart - 0x40u;

void ensure_tm() {
    if (!g_threads.empty()) {
        return;
    }
    const int32_t main_uid = next_uid();
    ThreadState main_thread;
    main_thread.uid = main_uid;
    main_thread.name = "main";
    main_thread.attr = TM_ATTR_USER | TM_ATTR_VFPU;
    main_thread.init_priority = 32;
    main_thread.priority = 32;
    main_thread.status = TM_THREAD_RUNNING;
    main_thread.exit_status = static_cast<int32_t>(TM_ERR_NOT_DORMANT);
    main_thread.stack_addr = root_stack();
    main_thread.stack_size = g_root_stack_size;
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
// call. After any state change complete_waits() repeats those attempts in the
// order of each object's wait queue, so an object is handed to the right waiter
// before other threads can take it. Handlers called without run_guest_main()
// (unit tests) keep the single-threaded behavior.
// ---------------------------------------------------------------------------
struct GuestExit {};       // unwinds the whole program
struct GuestThreadExit {}; // unwinds the current guest thread

// Internal result of a non-blocking attempt; never visible to the guest.
constexpr uint32_t TM_WOULD_BLOCK = kGuestWouldBlock;

struct GuestTask {
    CpuContext* ctx = nullptr;
    std::unique_ptr<CpuContext> owned_ctx;
    std::unique_ptr<Fiber> fiber;
    GuestStacks stacks{fiber};
    bool done = false;
    uint64_t ready_order = 0;

    // Wait state, valid while `blocked`.
    bool blocked = false;
    bool callbacks = false; // a pending callback interrupts the wait
    bool ready = false;     // the wait ended: the thread can run
    bool interrupted = false; // leaves the wait to run a callback
    bool timed_out = false;
    uint32_t release_code = 0;                 // set when another thread ends the wait
    void (*attempt)(CpuContext*) = nullptr;    // non-blocking try of the waiting call
    std::array<uint32_t, 32> args{};           // registers of the waiting call
    uint64_t wait_order = 0;
    uint32_t progress = 0;                     // bytes a message pipe call has moved
    std::optional<uint64_t> deadline;
};

bool g_guest_running = false;
bool g_guest_exiting = false;
bool g_guest_stalled = false;
int32_t g_guest_exit_status = 0;
std::exception_ptr g_guest_failure;
uint64_t g_wait_counter = 0;
int32_t g_interrupt_depth = 0; // > 0 while a guest interrupt handler runs
uint64_t g_ready_counter = 0;
bool g_reschedule = false;     // a thread became ready since the last scheduling point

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
void complete_waits();
std::optional<uint64_t> next_alarm_time();

uint32_t would_block(uint32_t single_threaded_result) {
    return g_guest_running ? TM_WOULD_BLOCK : single_threaded_result;
}

bool wait_queue_has_priority_order(int32_t type, int32_t id, void (*attempt)(CpuContext*));
bool has_pending_callbacks(int32_t thread);
void finish_failed_wait(const GuestTask& task, const ThreadState& thread);

void make_ready(int32_t uid, GuestTask& task) {
    if (task.ready) return;
    if (task.timed_out || task.release_code) finish_failed_wait(task, g_threads.at(uid));
    task.ready = true;
    task.ready_order = ++g_ready_counter;
    g_reschedule = true;
    if (const auto info = g_threads.find(uid); info != g_threads.end()) info->second.status = TM_THREAD_READY;
}

/// Threads waiting on an object, first in line first.
std::vector<int32_t> waiters_of(int32_t type, int32_t id, void (*attempt)(CpuContext*) = nullptr) {
    std::vector<std::pair<std::pair<int32_t, uint64_t>, int32_t>> queue;
    for (const auto& [uid, task] : guest_tasks()) {
        if (!task->blocked || task->ready || task->interrupted || task->done) continue;
        const auto info = g_threads.find(uid);
        if (info == g_threads.end() || info->second.wait_type != type || info->second.wait_id != id) continue;
        if (attempt && task->attempt != attempt) continue;
        const bool by_priority = wait_queue_has_priority_order(type, id, task->attempt);
        queue.push_back({{by_priority ? info->second.priority : 0, task->wait_order}, uid});
    }
    std::sort(queue.begin(), queue.end());
    std::vector<int32_t> uids;
    for (const auto& entry : queue) uids.push_back(entry.second);
    return uids;
}

uint32_t count_waiters(int32_t type, int32_t id, void (*attempt)(CpuContext*) = nullptr) {
    return g_guest_running ? static_cast<uint32_t>(waiters_of(type, id, attempt).size()) : 0u;
}

/// True when other threads are before the current one in an object's queue.
bool has_waiters_ahead(int32_t type, int32_t id);

/// Ends the wait of every thread in an object's queue with an error code.
uint32_t release_waiters(int32_t type, int32_t id, uint32_t code, void (*attempt)(CpuContext*) = nullptr) {
    if (!g_guest_running) return 0u;
    const auto uids = waiters_of(type, id, attempt);
    for (const int32_t uid : uids) {
        GuestTask& task = *guest_task(uid);
        task.release_code = code;
        make_ready(uid, task);
    }
    return static_cast<uint32_t>(uids.size());
}

bool g_completing_waits = false;

bool has_waiters_ahead(int32_t type, int32_t id) {
    if (!g_guest_running) return false;
    const auto uids = waiters_of(type, id);
    if (g_completing_waits) return !uids.empty() && uids.front() != g_current_thread;
    if (uids.empty() || !wait_queue_has_priority_order(type, id, nullptr)) return !uids.empty();
    return g_threads.at(uids.front()).priority <= current_thread().priority;
}

/// Retries the waits that the last state change may have satisfied.
void complete_waits() {
    if (!g_guest_running || g_completing_waits) return;
    g_completing_waits = true;
    const int32_t running = g_current_thread;
    for (bool changed = true; changed;) {
        changed = false;
        std::vector<std::pair<int32_t, int32_t>> objects;
        for (const auto& [uid, task] : guest_tasks()) {
            if (!task->blocked || task->ready || task->interrupted || !task->attempt) continue;
            const auto info = g_threads.find(uid);
            if (info != g_threads.end()) objects.emplace_back(info->second.wait_type, info->second.wait_id);
        }
        std::sort(objects.begin(), objects.end());
        objects.erase(std::unique(objects.begin(), objects.end()), objects.end());
        for (const auto& [type, id] : objects) {
            for (const int32_t uid : waiters_of(type, id)) {
                GuestTask& task = *guest_task(uid);
                g_current_thread = uid;
                task.ctx->r = task.args;
                task.attempt(task.ctx);
                if (task.ctx->r[2] == TM_WOULD_BLOCK) continue;
                make_ready(uid, task);
                changed = true;
            }
        }
    }
    g_current_thread = running;
    g_completing_waits = false;
}

/// Wakes the threads whose timeout has passed, in the order of the timeouts.
void expire_deadlines() {
    const uint64_t now = tm_now_us();
    std::vector<std::pair<uint64_t, int32_t>> expired;
    for (const auto& [uid, task] : guest_tasks()) {
        if (task->blocked && !task->ready && !task->interrupted && task->deadline && *task->deadline <= now) {
            expired.emplace_back(*task->deadline, uid);
        }
    }
    std::sort(expired.begin(), expired.end());
    bool pool = false;
    for (const auto& [deadline, uid] : expired) {
        GuestTask& task = *guest_task(uid);
        task.timed_out = true;
        make_ready(uid, task);
        const auto info = g_threads.find(uid);
        pool |= info != g_threads.end() && info->second.wait_type == TM_WAIT_VPL;
    }
    // A thread that gives up may have stood before others whose smaller block was there all the time.
    if (pool) complete_waits();
}

/// Best runnable thread with a priority value below `limit`, or 0.
int32_t pick_guest_thread(int32_t limit = INT32_MAX) {
    expire_deadlines();
    int32_t best = 0;
    int32_t best_priority = limit;
    uint64_t best_order = 0;
    for (const auto& [uid, task] : guest_tasks()) {
        if (task->done) continue;
        const auto info = g_threads.find(uid);
        if (info == g_threads.end() || info->second.suspended) continue;
        if (task->blocked && !task->ready && !task->interrupted) continue;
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

/// Waits for the vblank with the number in $a0.
void wait_vblank_try(CpuContext* ctx) {
    const auto left = static_cast<int32_t>(ctx->r[4] - get_display_state().vblank_count);
    ctx->r[2] = left > 0 ? TM_WOULD_BLOCK : TM_OK;
}

/// Context for interrupt handlers, with its own stack in kernel memory.
CpuContext* interrupt_context() {
    static auto* ctx = new CpuContext();
    const CpuContext& root = *guest_tasks().at(g_root_thread)->ctx;
    ctx->mem = root.mem;
    ctx->nids = root.nids;
    ctx->dispatch_table = root.dispatch_table;
    ctx->diagnostics = root.diagnostics;
    ctx->strict_mode = root.strict_mode;
    ctx->r[28] = root.r[28];
    ctx->r[29] = kInterruptStackTop;
    return ctx;
}

bool interrupts_blocked() { return g_interrupt_depth != 0 || !cpu_interrupts_enabled(); }

/// Runs every interrupt handler that is due.
void run_due_interrupts(bool idle = false) {
    if (!g_guest_running || interrupts_blocked()) return;
    run_due_alarms();
    if (us_until_vblank() == 0) {
        service_vblanks(interrupt_context());
        complete_waits();
    }
    if (ge_interrupt_pending(idle)) {
        run_ge_interrupts(interrupt_context());
        complete_waits();
    }
    expire_deadlines();
}

/// Like pick_guest_thread, but sleeps until the next timeout if all threads wait.
int32_t wait_for_guest_thread() {
    for (;;) {
        run_due_interrupts(true);
        if (const int32_t uid = pick_guest_thread()) return uid;
        std::optional<uint64_t> next = next_alarm_time();
        if (const auto ge = next_ge_interrupt_time(); ge && (!next || *ge < *next)) next = ge;
        bool vblank = has_sub_interrupt_handler(kVblankInterrupt);
        for (const auto& [uid, task] : guest_tasks()) {
            const auto info = g_threads.find(uid);
            if (task->done || info == g_threads.end()) continue;
            if (task->blocked && task->attempt == &wait_vblank_try) vblank = true;
            if (!task->deadline || info->second.suspended) continue;
            if (!next || *task->deadline < *next) next = task->deadline;
        }
        if (vblank) {
            const uint64_t time = tm_now_us() + us_until_vblank();
            if (!next || time < *next) next = time;
        }
        if (!next) return 0;
        host_sleep_until_us(*next);
    }
}

void switch_guest_thread(int32_t uid) {
    if (uid != g_current_thread) {
        GuestTask& from = *guest_tasks().at(g_current_thread);
        GuestTask& to = *guest_tasks().at(uid);
        const auto info = g_threads.find(uid);
        if (info != g_threads.end() && !to.done) info->second.status = TM_THREAD_RUNNING;
        g_current_thread = uid;
        host_sleep_until_us(tm_now_us() + 8u); // as measured on a PSP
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

/// Records a state change and lets a higher-priority thread react to it. Must be
/// the last thing a handler does: other guest threads may run before it returns.
void guest_wake() {
    do {
        complete_waits();
        if (!g_guest_running || g_dispatch_disabled || g_completing_waits || interrupts_blocked()) return;
        run_due_interrupts();
        GuestTask* self = guest_task(g_current_thread);
        if (!self || self->done) return;
        if (!std::exchange(g_reschedule, false)) continue;
        if (const int32_t next = pick_guest_thread(current_thread().priority)) {
            current_thread().status = TM_THREAD_READY;
            switch_guest_thread(next);
        }
    } while (ge_draws_for_thread());
}

/// Lets the scheduler choose again after a change of priorities or queue order.
void guest_requeue() {
    complete_waits();
    g_reschedule = false;
    if (!g_guest_running || g_dispatch_disabled || interrupts_blocked()) return;
    current_thread().status = TM_THREAD_READY;
    run_next_guest_thread();
}

/// Error for a call that may wait, or 0 when waiting is allowed here.
uint32_t wait_context_error() {
    if (!g_guest_running) return 0u;
    if (g_interrupt_depth) return TM_ERR_ILLEGAL_CONTEXT;
    return g_dispatch_disabled || !cpu_interrupts_enabled() ? TM_ERR_CAN_NOT_WAIT : 0u;
}

// The kernel's timer cannot fire sooner than this after it is set.
constexpr uint64_t kShortestTimer = 205;
constexpr uint64_t kInterruptDelay = 38; // from the timer to a handler
uint64_t deadline_after(uint64_t usec, uint64_t overhead) {
    return tm_now_us() + std::max(usec, kShortestTimer) + overhead;
}

/// Very short waits often end before the thread has stopped. Which ones do varies on
/// the PSP; here every fourth one waits.
bool short_wait_ends_at_once() {
    static uint32_t count = 0;
    return ++count % 4u != 0u;
}

bool wait_object_exists(int32_t type, int32_t id);

bool is_unknown_object_error(uint32_t code) {
    return (code >= TM_ERR_UNKNOWN_SEMID && code <= TM_ERR_UNKNOWN_MPPID) || code == TM_ERR_MUTEX_NOT_FOUND ||
           code == TM_ERR_LWMUTEX_NOT_FOUND || code == TM_ERR_UNKNOWN_TLSID;
}

/// Blocks the current thread until its wait ends. Returns with the result in $v0 and
/// runs pending callbacks meanwhile when `callbacks` is set.
void block_guest_thread(CpuContext* ctx, void (*attempt)(CpuContext*), std::optional<uint64_t> deadline,
                        int32_t wait_type, int32_t wait_id, bool callbacks) {
    const auto args = ctx->r;
    const uint64_t order = ++g_wait_counter;
    uint32_t release_code = 0;
    for (;;) {
        GuestTask& task = *guest_task(g_current_thread);
        auto& info = current_thread();
        info.status = TM_THREAD_WAITING;
        info.wait_type = wait_type;
        info.wait_id = wait_id;
        task.blocked = true;
        task.callbacks = callbacks;
        task.ready = task.interrupted = task.timed_out = false;
        task.release_code = 0;
        task.attempt = attempt;
        task.args = args;
        task.wait_order = order;
        task.deadline = deadline;
        run_next_guest_thread();
        const bool finished = task.ready;
        const bool timed_out = task.timed_out;
        release_code = timed_out ? TM_ERR_WAIT_TIMEOUT : task.release_code;
        task.blocked = task.ready = task.interrupted = false;
        task.deadline.reset();
        auto& resumed = current_thread();
        resumed.wait_type = TM_WAIT_NONE;
        resumed.wait_id = 0;
        if (finished) break;
        fire_pending_callbacks(ctx);
        ctx->r = args;
        if (attempt) {
            attempt(ctx); // the object may have changed during the callbacks
            if (ctx->r[2] == TM_WOULD_BLOCK) continue;
            // The object was there when the wait began.
            if (is_unknown_object_error(ctx->r[2])) ctx->r[2] = TM_ERR_WAIT_DELETE;
            break;
        }
    }
    if (release_code != 0) {
        ctx->r = args;
        ctx->r[2] = release_code;
    }
}

/// Runs the non-blocking `attempt` and waits until it succeeds, fails, times out or is
/// released. `timeout_reg` holds a pointer to microseconds (0 = no timeout).
void guest_wait(CpuContext* ctx, void (*attempt)(CpuContext*), size_t timeout_reg,
                int32_t wait_type, bool callbacks = false) {
    const auto args = ctx->r;
    if (const uint32_t error = wait_context_error()) {
        ctx->r[2] = error;
        return;
    }
    // Time spent in callbacks counts towards the timeout.
    const uint32_t timeout_addr = timeout_reg ? args[timeout_reg] : 0u;
    const uint32_t timeout = timeout_addr != 0 ? tm_u32(ctx, timeout_addr) : 0u;
    std::optional<uint64_t> deadline;
    if (timeout_addr != 0) deadline = deadline_after(timeout, 32);
    bool deleted_by_callback = false;
    if (g_guest_running && callbacks && has_pending_callbacks(g_current_thread)) {
        const auto id = static_cast<int32_t>(args[4]);
        if (wait_object_exists(wait_type, id)) {
            fire_pending_callbacks(ctx);
            ctx->r = args;
            deleted_by_callback = !wait_object_exists(wait_type, id);
        }
    }
    attempt(ctx);
    if (deleted_by_callback) ctx->r[2] = TM_ERR_WAIT_DELETE;
    if (ctx->r[2] != TM_WOULD_BLOCK) return;
    if (timeout_addr != 0 && (timeout == 0 || (timeout <= 2 && short_wait_ends_at_once()))) {
        ctx->r[2] = TM_ERR_WAIT_TIMEOUT;
        return;
    }
    ctx->r = args;
    block_guest_thread(ctx, attempt, deadline, wait_type, static_cast<int32_t>(args[4]), callbacks);
    if (deadline) {
        const uint64_t now = tm_now_us();
        const bool timed_out = ctx->r[2] == TM_ERR_WAIT_TIMEOUT;
        tm_put(ctx, timeout_addr, 0,
               !timed_out && *deadline > now ? static_cast<uint32_t>(*deadline - now) : 0u);
    }
}

/// Suspends the current guest thread for `usec`. Returns false outside the
/// guest runtime so the caller can fall back to a host sleep.
bool guest_sleep(CpuContext* ctx, uint64_t usec, bool callbacks) {
    if (!g_guest_running) return false;
    if (const uint32_t error = wait_context_error()) {
        ctx->r[2] = error;
        return true;
    }
    const uint64_t deadline = deadline_after(usec, 23);
    if (callbacks) fire_pending_callbacks(ctx);
    ThreadState& self = current_thread();
    const bool first = !std::exchange(self.delayed_before, true);
    if (usec == 0 ? (first || short_wait_ends_at_once()) : (usec == 1 && first && short_wait_ends_at_once())) {
        ctx->r[2] = TM_OK;
        return true;
    }
    block_guest_thread(ctx, nullptr, deadline, TM_WAIT_DELAY, 0, callbacks);
    if (ctx->r[2] != TM_ERR_RELEASE_WAIT) ctx->r[2] = TM_OK;
    return true;
}

void guest_exit() {
    if (g_guest_running) throw GuestExit{};
}
void guest_thread_exit() {
    if (g_guest_running) throw GuestThreadExit{};
}

void guest_release_thread(CpuContext* ctx, const ThreadState& t) {
    if (!g_guest_running || t.uid == g_root_thread) return;
    if (t.attr & TM_ATTR_CLEAR_STACK) std::memset(ctx->mem->host_ptr(t.stack_addr, t.stack_size), 0, t.stack_size);
    sysmem::release(t.stack_addr);
}

void guest_kill_thread(int32_t uid) {
    if (!g_guest_running || uid == g_root_thread || uid == g_current_thread) return;
    guest_tasks().erase(uid);
}

/// Exit statuses that look like errors are replaced by one.
int32_t reported_exit_status(uint32_t status) {
    return static_cast<int32_t>(status & 0x80000000u ? TM_ERR_ILLEGAL_ARGUMENT : status);
}

void release_thread_objects(int32_t uid);

/// Body of a guest thread's fiber. Ends by switching away for good.
void run_guest_thread(int32_t uid, uint32_t entry) {
    CpuContext* ctx = guest_task(uid)->ctx;
    try {
        host_sleep_until_us(tm_now_us() + 10u); // the way into a new thread, as measured
        anypsp::dispatch(ctx, entry);
        // Returning from the entry point is the same as sceKernelExitThread(v0).
        if (auto it = g_threads.find(uid); it != g_threads.end()) {
            it->second.exit_status = reported_exit_status(ctx->r[2]);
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
        it->second.suspended = false;
    }
    host_sleep_until_us(tm_now_us() + 15u); // and the way out of it
    release_thread_objects(uid);
    auto node = guest_tasks().extract(uid);
    GuestTask& self = *node.mapped();
    self.done = true;
    dead_tasks().push_back(std::move(node.mapped()));
    complete_waits();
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

/// Sets the first word to the thread id and the rest to the fill pattern.
void fill_stack(CpuContext* ctx, const ThreadState& t) {
    if ((t.attr & TM_ATTR_NO_FILL_STACK) == 0u) {
        std::memset(ctx->mem->host_ptr(t.stack_addr, t.stack_size), 0xFF, t.stack_size);
    }
    ctx->mem->write_u32(t.stack_addr, static_cast<uint32_t>(t.uid));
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
    // The top 0x100 bytes of the stack hold the thread's kernel area, which $k0 points to.
    const uint32_t kernel_area = t.stack_addr + t.stack_size - 0x100u;
    uint32_t sp = kernel_area;
    fill_stack(ctx, t);
    std::memset(ctx->mem->host_ptr(kernel_area, 0x100u), 0, 0x100u);
    ctx->mem->write_u32(kernel_area + 0xC0u, static_cast<uint32_t>(t.uid));
    ctx->mem->write_u32(kernel_area + 0xC8u, t.stack_addr);
    ctx->mem->write_u32(kernel_area + 0xF8u, 0xFFFFFFFFu);
    ctx->mem->write_u32(kernel_area + 0xFCu, 0xFFFFFFFFu);
    for (uint32_t i = 1; i < 28u; ++i) c.r[i] = 0xDEADBEEFu;
    c.r[5] = 0u;
    c.r[26] = kernel_area;
    c.r[30] = 0xDEADBEEFu;
    c.f.fill(std::bit_cast<float>(0x7F800001u));
    c.vf.fill(std::bit_cast<float>(0x7F800001u));
    c.fcr31 = 0x00000E00u;
    c.lo = c.hi = 0xDEADBEEFu;
    if (arglen != 0 && argp != 0 && arglen <= t.stack_size - 0x140u && tm_readable(ctx, argp, arglen)) {
        std::vector<uint8_t> args(arglen);
        ctx->mem->read_block(argp, args.data(), arglen);
        sp -= (arglen + 15u) & ~15u;
        ctx->mem->write_block(sp, args.data(), arglen);
        c.r[5] = sp;
    }
    sp -= 0x40u;
    c.r[4] = arglen;
    c.r[28] = ctx->r[28];
    c.r[29] = sp;
    c.r[31] = 0u;
    c.pc = t.entry;
    task->stacks.set_top(sp);
    task->ready_order = ++g_ready_counter;
    const int32_t uid = t.uid;
    const uint32_t entry = t.entry;
    // Native calls need more stack than those of the program. Only what is used takes up memory.
    constexpr size_t kNativeFactor = 16, kLargestStack = size_t{256} << 20;
    const size_t stack = std::clamp(t.stack_size * kNativeFactor, Fiber::kDefaultStackSize, kLargestStack);
    task->fiber = std::make_unique<Fiber>([uid, entry] { run_guest_thread(uid, entry); }, stack);
    t.status = TM_THREAD_READY;
    t.started = true;
    t.suspended = t.delayed_before = false;
    t.callback_depth = 0;
    t.exit_status = static_cast<int32_t>(TM_ERR_NOT_DORMANT);
    t.priority = t.init_priority;
    t.wakeup_count = 0;
    guest_tasks()[uid] = std::move(task);
}

// ---------------------------------------------------------------------------
// ThreadMan resources
// ---------------------------------------------------------------------------
uint32_t g_compiled_sdk_version = 0; // set by the program's start code

/// Ids are unique across all object types.
int32_t next_uid() {
    static int32_t next = 0x10000;
    return next++;
}

struct SemaState {
    std::string name;
    uint32_t attr = 0;
    int32_t init_count = 0;
    int32_t count = 0;
    int32_t max_count = 1;
    bool signaled = false; // the threads that wait may look at the count
};

struct EventFlagState {
    std::string name;
    uint32_t attr = 0;
    uint32_t init_pattern = 0;
    uint32_t pattern = 0;
};

struct MutexState {
    std::string name;
    uint32_t attr = 0;
    int32_t init_count = 0;
    int32_t count = 0;
    int32_t owner = 0;
};

struct LwMutexState {
    std::string name;
    uint32_t workarea = 0;
    int32_t init_count = 0;
};

struct VTimerState {
    std::string name;
    bool active = false;
    uint64_t base = 0;
    uint64_t current = 0;
    uint64_t schedule = 0;
    uint64_t not_before = 0; // the timer hardware cannot fire earlier
    uint32_t handler = 0;
    uint32_t common = 0;
};

struct AlarmState {
    uint32_t handler = 0;
    uint32_t common = 0;
    uint64_t schedule = 0;
    uint64_t not_before = 0; // the timer hardware cannot fire earlier
    uint64_t due() const { return std::max(schedule, not_before); }
};

struct MsgPipeState {
    std::string name;
    uint32_t attr = 0;
    uint32_t buf_size = 0;
    uint32_t memory = 0;
    std::vector<uint8_t> data;
};

/// Equal blocks that are handed out in turn. Shared by FPLs and thread-local pools.
struct BlockPool {
    uint32_t base = 0;
    uint32_t stride = 0;
    std::vector<bool> used;
    size_t next = 0;

    size_t free_count() const { return static_cast<size_t>(std::count(used.begin(), used.end(), false)); }
    std::optional<size_t> take() {
        for (size_t i = 0; i < used.size(); ++i) {
            const size_t block = next;
            next = (next + 1) % used.size();
            if (used[block]) continue;
            used[block] = true;
            return block;
        }
        return std::nullopt;
    }
    uint32_t address(size_t block) const { return base + static_cast<uint32_t>(block) * stride; }
};

struct FplState {
    std::string name;
    uint32_t attr = 0;
    uint32_t block_size = 0;
    BlockPool pool;
};

struct TlsPoolState {
    std::string name;
    uint32_t attr = 0;
    uint32_t index = 0;
    uint32_t block_size = 0;
    BlockPool pool;
    std::map<int32_t, size_t> owners; // thread -> block
};

/// The allocator of the kernel's variable-size pools. Every block has an 8-byte header.
/// Allocations are cut from the end of the first free block that fits, starting the search
/// at the block after the last one used.
class VplHeap {
public:
    VplHeap() = default;
    /// `base` is the start of the pool's memory. Its header and the header of each block are
    /// kept in guest memory as the PSP does, because some programs look at them.
    VplHeap(GuestMemory* mem, uint32_t base, uint32_t size)
        : mem_(mem), base_(base), end_(base + 0x18u + size), rover_(base + 0x18u) {
        free_[base + 0x18u] = size;
        free_[end_] = 0; // the last block is empty and never handed out
        write(0u, base);
        write(4u, base);
        write(8u, base + 7u);
        write(12u, size + 0x18u);
        write_free(free_.begin());
        write_free(std::prev(free_.end()));
        write_state();
    }
    uint32_t free_bytes() const { return end_ - base_ - 0x18u - used_bytes_; }

    /// Returns the address for the program, or 0.
    uint32_t allocate(uint32_t size) {
        const uint32_t need = ((size + 7u) & ~7u) + 8u;
        auto before = free_.find(rover_);
        for (size_t i = 0; i < free_.size(); ++i) {
            const auto block = next(before);
            if (block->second >= need) {
                // A rest with room for a header only stays part of the block.
                const uint32_t taken = block->second - need <= 8u ? block->second : need;
                const uint32_t address = block->first + block->second - taken;
                rover_ = before->first;
                if (taken == block->second) {
                    const bool only = before == block;
                    free_.erase(block);
                    if (only) rover_ = end_;
                    write_free(free_.find(rover_));
                } else {
                    block->second -= taken;
                    write_free(block);
                }
                used_[address] = taken;
                used_bytes_ += taken;
                write(address - base_, base_ + 8u);
                write(address - base_ + 4u, taken / 8u);
                write_state();
                return address + 8u;
            }
            before = block;
        }
        return 0u;
    }
    bool release(uint32_t address) {
        const auto it = used_.find(address - 8u);
        if (it == used_.end()) return false;
        auto [start, size] = *it;
        used_.erase(it);
        used_bytes_ -= size;
        auto after = free_.lower_bound(start);
        if (after->second != 0 && start + size == after->first) {
            size += after->second;
            after = free_.erase(after);
        }
        const auto before = after == free_.begin() ? std::prev(free_.end()) : std::prev(after);
        if (before->second != 0 && before->first + before->second == start) {
            before->second += size;
        } else {
            write_free(free_.emplace(start, size).first);
        }
        write_free(before);
        rover_ = before->first;
        write_state();
        return true;
    }

private:
    using Blocks = std::map<uint32_t, uint32_t>; // address -> size

    /// The free blocks form a ring.
    Blocks::iterator next(Blocks::iterator block) {
        return ++block == free_.end() ? free_.begin() : block;
    }
    void write(uint32_t offset, uint32_t value) {
        if (mem_) mem_->write_u32(base_ + offset, value);
    }
    void write_free(Blocks::iterator block) {
        write(block->first - base_, next(block)->first);
        write(block->first - base_ + 4u, block->second / 8u);
    }
    void write_state() {
        write(16u, used_bytes_ / 8u);
        write(20u, rover_);
    }

    GuestMemory* mem_ = nullptr;
    uint32_t base_ = 0;
    uint32_t end_ = 0;
    uint32_t rover_ = 0;
    uint32_t used_bytes_ = 0;
    Blocks free_;
    Blocks used_;
};

struct VplState {
    std::string name;
    uint32_t attr = 0;
    uint32_t base = 0;
    uint32_t pool_size = 0;
    VplHeap heap;
};

/// The messages form a circular list through their first word, in guest memory.
struct MbxState {
    std::string name;
    uint32_t attr = 0;
    uint32_t last = 0; // the messages form a ring, so this one points to the first
    uint32_t count = 0;
};

struct ThreadEventHandlerState {
    std::string name;
    int32_t thread_id = 0;
    int32_t mask = 0;
    uint32_t handler = 0;
    uint32_t common = 0;
};


std::unordered_map<int32_t, SemaState> g_semas;
std::unordered_map<int32_t, EventFlagState> g_eflags;
std::unordered_map<int32_t, MutexState> g_mutexes;
std::map<int32_t, LwMutexState> g_lwmutexes; // by id
std::unordered_map<int32_t, VTimerState> g_vtimers;
std::unordered_map<int32_t, AlarmState> g_alarms;
std::unordered_map<int32_t, MsgPipeState> g_msgpipes;
std::unordered_map<int32_t, FplState> g_fpls;
std::unordered_map<int32_t, VplState> g_vpls;
std::map<int32_t, TlsPoolState> g_tls_pools;
std::unordered_map<int32_t, MbxState> g_mbxs;
std::unordered_map<int32_t, ThreadEventHandlerState> g_thread_event_handlers;

struct CallbackEntry {
    uint32_t func = 0;
    uint32_t arg = 0;
    uint32_t notify_arg = 0;
    uint32_t notify_count = 0;
    int32_t thread = 0;
    std::string name;
};
std::map<int32_t, CallbackEntry> g_callbacks; // run in the order of their creation
bool msgpipe_has_priority_order(int32_t id, void (*attempt)(CpuContext*));
bool lwmutex_has_priority_order(int32_t address);
bool lwmutex_exists(uint32_t address);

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

bool wait_queue_has_priority_order(int32_t type, int32_t id, void (*attempt)(CpuContext*)) {
    const auto attribute = [id](const auto& map) {
        const auto it = map.find(id);
        return it != map.end() && (it->second.attr & TM_ATTR_PRIORITY) != 0u;
    };
    switch (type) {
    case TM_WAIT_SEMA: return attribute(g_semas);
    case TM_WAIT_MBX: return attribute(g_mbxs);
    case TM_WAIT_VPL: return attribute(g_vpls);
    case TM_WAIT_FPL: return attribute(g_fpls);
    case TM_WAIT_MUTEX: return attribute(g_mutexes);
    case TM_WAIT_TLS: return attribute(g_tls_pools);
    case TM_WAIT_MPP: return msgpipe_has_priority_order(id, attempt);
    case TM_WAIT_LWMUTEX: return lwmutex_has_priority_order(id);
    default: return false;
    }
}

bool wait_object_exists(int32_t type, int32_t id) {
    switch (type) {
    case TM_WAIT_SEMA: return g_semas.contains(id);
    case TM_WAIT_EVENTFLAG: return g_eflags.contains(id);
    case TM_WAIT_MBX: return g_mbxs.contains(id);
    case TM_WAIT_VPL: return g_vpls.contains(id);
    case TM_WAIT_FPL: return g_fpls.contains(id);
    case TM_WAIT_MPP: return g_msgpipes.contains(id);
    case TM_WAIT_MUTEX: return g_mutexes.contains(id);
    case TM_WAIT_THREAD_END: return g_threads.contains(id);
    case TM_WAIT_LWMUTEX: return lwmutex_exists(static_cast<uint32_t>(id));
    default: return true;
    }
}

/// An event flag's pattern is reported even when the wait fails.
void finish_failed_wait(const GuestTask& task, const ThreadState& thread) {
    if (thread.wait_type != TM_WAIT_EVENTFLAG || task.args[7] == 0) return;
    if (const auto flag = g_eflags.find(thread.wait_id); flag != g_eflags.end()) {
        tm_put(task.ctx, task.args[7], 0, flag->second.pattern);
    }
}

// ---------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------
/// Bytes at the bottom of the stack that still hold the fill pattern. The first 16 bytes
/// hold the thread id.
uint32_t unused_stack(CpuContext* ctx, const ThreadState& t) {
    if (!ctx->mem || t.stack_size <= 0x10u) return t.stack_size;
    const uint8_t* bytes = ctx->mem->host_ptr(t.stack_addr, t.stack_size);
    uint32_t size = 0x10u;
    while (size < t.stack_size && bytes[size] == 0xFFu) ++size;
    return size - 0x10u;
}

/// Refuses calls that are not allowed in interrupt handlers.
bool in_interrupt(CpuContext* ctx) {
    if (g_interrupt_depth) ctx->r[2] = TM_ERR_ILLEGAL_CONTEXT;
    return g_interrupt_depth != 0;
}

/// Allocates a thread's stack. Returns 0 with the error in $v0 when that fails.
uint32_t allocate_stack(CpuContext* ctx, uint32_t& size, uint32_t attr) {
    if (size < 0x200u) {
        ctx->r[2] = TM_ERR_ILLEGAL_STACK_SIZE;
        return 0;
    }
    if (size > sysmem::user_end() - sysmem::kUserStart) {
        ctx->r[2] = TM_ERR_NO_MEMORY;
        return 0;
    }
    size = (size + 0xffu) & ~0xffu;
    if (!g_guest_running) return root_stack() - size;
    const bool low = (attr & TM_ATTR_LOW_STACK) != 0u;
    const uint32_t address =
        sysmem::allocate(sysmem::kUserPartition, low ? sysmem::Placement::Low : sysmem::Placement::High, size);
    if (address == 0) ctx->r[2] = TM_ERR_NO_MEMORY;
    return address;
}

/// The kernel works for the calling thread this long, as measured on a PSP. Interrupts and better
/// threads get their turn in between, and their time does not count.
void kernel_work(CpuContext* ctx, uint64_t usec) {
    if (!g_guest_running) return;
    constexpr uint64_t kSlice = 50;
    while (usec != 0u) {
        const uint64_t slice = std::min(usec, kSlice);
        host_sleep_until_us(tm_now_us() + slice);
        usec -= slice;
        guest_poll(ctx);
    }
}

void sceKernelCreateThread(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    ensure_tm();
    const uint32_t entry = ctx->r[5];
    const int32_t prio = static_cast<int32_t>(ctx->r[6]);
    const uint32_t attr = ctx->r[8];
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    if (attr & TM_ATTR_REJECTED) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    if (entry != 0 && (entry >= 0x80000000u || !tm_readable(ctx, entry, 4))) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    const bool kernel = sysmem::called_from_kernel(ctx); // may use more (threads/threads/kernel/priority of pspautotests)
    if (prio < (kernel ? 1 : 8) || prio > (kernel ? 126 : 119)) {
        ctx->r[2] = TM_ERR_ILLEGAL_PRIORITY;
        return;
    }
    ThreadState t;
    t.name = tm_name(ctx, ctx->r[4]);
    t.entry = entry;
    t.stack_size = ctx->r[7];
    t.attr = (attr & TM_ATTR_KEPT) | TM_ATTR_USER;
    t.init_priority = t.priority = prio;
    t.exit_status = static_cast<int32_t>(TM_ERR_DORMANT);
    t.stack_addr = allocate_stack(ctx, t.stack_size, attr);
    if (t.stack_addr == 0) return;
    t.uid = next_uid();
    if (g_guest_running) fill_stack(ctx, t);
    g_threads[t.uid] = t;
    ctx->r[2] = static_cast<uint32_t>(t.uid);
    if (g_guest_running && !interrupts_blocked()) g_dispatch_disabled = 0; // this resumes dispatching
    kernel_work(ctx, 180u + t.stack_size / 235u); // most of it fills the stack
}

/// Finds a thread by id, or sets the error for an unknown one. An id of zero gives
/// `zero_error`, or means the current thread when that is 0.
ThreadState* find_thread(CpuContext* ctx, uint32_t zero_error = TM_ERR_ILLEGAL_THID) {
    ensure_tm();
    if (ctx->r[4] == 0) {
        if (zero_error == 0) return &current_thread();
        ctx->r[2] = zero_error;
        return nullptr;
    }
    const auto it = g_threads.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_threads.end()) ctx->r[2] = TM_ERR_UNKNOWN_THID;
    return it == g_threads.end() ? nullptr : &it->second;
}

void sceKernelStartThread(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    static int g_thread_depth = 0;
    ThreadState* t = find_thread(ctx);
    if (!t) return;
    const int32_t thid = t->uid;
    const uint32_t arglen = ctx->r[5];
    const uint32_t argp = ctx->r[6];
    if (t->status != TM_THREAD_STOPPED) {
        ctx->r[2] = TM_ERR_NOT_DORMANT;
        return;
    }
    if (static_cast<int32_t>(arglen) < 0 ||
        (arglen != 0 && argp != 0 && (argp >= 0x80000000u || !tm_readable(ctx, argp, arglen)))) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    if (g_guest_running) {
        const uint64_t begin = tm_now_us();
        guest_start_thread(ctx, *t, argp ? arglen : 0u, argp);
        host_sleep_until_us(begin + 15u);
        ctx->r[2] = TM_OK;
        if (interrupts_blocked()) {
            g_reschedule = true;
            return;
        }
        g_dispatch_disabled = 0; // starting a thread resumes dispatching
        if (t->priority < current_thread().priority) {
            current_thread().status = TM_THREAD_READY;
            switch_guest_thread(thid); // before any other thread that is ready
        }
        return;
    }
    if (t->entry != 0 && ctx->dispatch_table && g_thread_depth == 0) {
        const uint32_t entry = t->entry;
        const auto saved_r = ctx->r;
        const uint32_t saved_pc = ctx->pc;
        const bool saved_halted = ctx->halted;
        const int32_t prev_thread = g_current_thread;
        const uint64_t started_at = tm_now_us();
        g_current_thread = thid;
        t->status = TM_THREAD_RUNNING;
        t->started = true;
        t->exit_status = 0;
        ++g_thread_depth;
        ctx->r[4] = arglen;
        ctx->r[5] = argp;
        ctx->r[29] = root_stack() - 0x40u;
        ctx->r[31] = 0u;
        ctx->pc = entry;
        try {
            anypsp::dispatch(ctx, entry);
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

void delete_thread(CpuContext* ctx, ThreadState& t) {
    const int32_t uid = t.uid;
    complete_waits(); // threads waiting for this one still get its exit status
    std::erase_if(g_callbacks, [uid](const auto& entry) { return entry.second.thread == uid; });
    guest_release_thread(ctx, t);
    g_threads.erase(uid);
    vfs_forget_thread(static_cast<uint32_t>(uid));
}

void sceKernelDeleteThread(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    ThreadState* t = find_thread(ctx, 0);
    if (!t) return;
    if (t->uid == g_current_thread || t->status != TM_THREAD_STOPPED) {
        ctx->r[2] = TM_ERR_NOT_DORMANT;
        return;
    }
    delete_thread(ctx, *t);
    ctx->r[2] = TM_OK;
    kernel_work(ctx, 60u);
}

void terminate_thread(ThreadState& t) {
    guest_kill_thread(t.uid);
    t.status = TM_THREAD_STOPPED;
    t.suspended = false;
    t.exit_status = static_cast<int32_t>(TM_ERR_THREAD_TERMINATED);
    t.wait_type = TM_WAIT_NONE;
    t.wait_id = 0;
    release_thread_objects(t.uid);
}

/// Threads that a termination wakes run at the next scheduling point, not at once.
void sceKernelTerminateThread(CpuContext* ctx) {
    // Handlers of programs for an older SDK may do this.
    constexpr uint32_t kRefusedInHandlers = 0x03080000u;
    if (g_compiled_sdk_version >= kRefusedInHandlers && in_interrupt(ctx)) return;
    ThreadState* t = find_thread(ctx);
    if (!t) return;
    if (t->uid == g_current_thread || t->status == TM_THREAD_STOPPED) {
        ctx->r[2] = t->uid == g_current_thread ? TM_ERR_ILLEGAL_THID : TM_ERR_DORMANT;
        return;
    }
    terminate_thread(*t);
    host_sleep_until_us(tm_now_us() + 15u);
    complete_waits();
    g_reschedule = false;
    ctx->r[2] = TM_OK;
}

void sceKernelTerminateDeleteThread(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    ThreadState* t = find_thread(ctx);
    if (!t) return;
    if (t->uid == g_current_thread) {
        ctx->r[2] = TM_ERR_ILLEGAL_THID;
        return;
    }
    if (t->status != TM_THREAD_STOPPED) terminate_thread(*t);
    delete_thread(ctx, *t);
    g_reschedule = false;
    ctx->r[2] = TM_OK;
}

void sceKernelExitThread(CpuContext* ctx) {
    ensure_tm();
    auto it = g_threads.find(g_current_thread);
    if (it != g_threads.end()) {
        it->second.exit_status = reported_exit_status(ctx->r[4]);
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
        it->second.exit_status = reported_exit_status(ctx->r[4]);
        it->second.status = TM_THREAD_STOPPED;
        release_thread_objects(cur);
        if (cur != g_root_thread) delete_thread(ctx, it->second);
    }
    ctx->r[2] = TM_OK;
    guest_thread_exit();
    if (cur == g_root_thread) {
        ctx->halted = true;
    }
}

void wait_thread_end_try(CpuContext* ctx) {
    const ThreadState* t = find_thread(ctx);
    if (!t) return;
    if (t->uid == g_current_thread) {
        ctx->r[2] = TM_ERR_ILLEGAL_THID;
        return;
    }
    ctx->r[2] = t->status == TM_THREAD_STOPPED ? static_cast<uint32_t>(t->exit_status)
                                               : would_block(TM_ERR_WAIT_TIMEOUT);
}

void wait_thread_end(CpuContext* ctx, bool callbacks) {
    if (ctx->r[4] == 0) ctx->r[2] = TM_ERR_ILLEGAL_THID; // checked even where waiting is not allowed
    else guest_wait(ctx, &wait_thread_end_try, 5, TM_WAIT_THREAD_END, callbacks);
}
void sceKernelWaitThreadEnd(CpuContext* ctx) { wait_thread_end(ctx, false); }
void sceKernelWaitThreadEndCB(CpuContext* ctx) { wait_thread_end(ctx, true); }

void sceKernelGetThreadId(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    ensure_tm();
    ctx->r[2] = static_cast<uint32_t>(g_current_thread);
}

void sleep_thread_try(CpuContext* ctx) {
    ensure_tm();
    auto& cur = current_thread();
    if (cur.wakeup_count > 0) {
        --cur.wakeup_count;
    } else {
        if (!g_guest_running) cur.wait_type = TM_WAIT_SLEEP;
        ctx->r[2] = would_block(TM_OK);
        return;
    }
    ctx->r[2] = TM_OK;
}

void sceKernelSleepThread(CpuContext* ctx) { guest_wait(ctx, &sleep_thread_try, 0, TM_WAIT_SLEEP); }

void sceKernelSleepThreadCB(CpuContext* ctx) { guest_wait(ctx, &sleep_thread_try, 0, TM_WAIT_SLEEP, true); }

void sceKernelWakeupThread(CpuContext* ctx) {
    ThreadState* t = find_thread(ctx);
    if (!t) return;
    if (g_guest_running && t->status == TM_THREAD_STOPPED) {
        ctx->r[2] = TM_ERR_DORMANT;
        return;
    }
    if (t->wakeup_count < 0x7fffffff) ++t->wakeup_count;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelWakeupThread(CpuContext* ctx) {
    ThreadState* t = find_thread(ctx, 0);
    if (!t) return;
    ctx->r[2] = static_cast<uint32_t>(std::exchange(t->wakeup_count, 0));
}

void sceKernelSuspendThread(CpuContext* ctx) {
    ThreadState* t = find_thread(ctx);
    if (!t) return;
    ctx->r[2] = t->uid == g_current_thread ? TM_ERR_ILLEGAL_THID
                : t->status == TM_THREAD_STOPPED ? TM_ERR_DORMANT
                : t->suspended ? TM_ERR_SUSPENDED : TM_OK;
    if (ctx->r[2] == TM_OK) t->suspended = true;
}

void sceKernelResumeThread(CpuContext* ctx) {
    ThreadState* t = find_thread(ctx);
    if (!t) return;
    ctx->r[2] = t->uid == g_current_thread ? TM_ERR_ILLEGAL_THID
                : t->suspended ? TM_OK : TM_ERR_NOT_SUSPENDED;
    if (ctx->r[2] != TM_OK) return;
    t->suspended = false;
    if (auto* task = guest_task(t->uid)) task->ready_order = ++g_ready_counter;
    g_reschedule = true;
    guest_wake();
}

void sceKernelReleaseWaitThread(CpuContext* ctx) {
    ThreadState* t = find_thread(ctx);
    if (!t) return;
    if (t->uid == g_current_thread || t->status != TM_THREAD_WAITING) {
        ctx->r[2] = t->uid == g_current_thread ? TM_ERR_ILLEGAL_THID : TM_ERR_NOT_WAITING;
        return;
    }
    if (auto* task = guest_task(t->uid)) {
        task->release_code = TM_ERR_RELEASE_WAIT;
        make_ready(t->uid, *task);
    }
    t->wait_type = TM_WAIT_NONE;
    t->wait_id = 0;
    ctx->r[2] = TM_OK;
    guest_wake();
}

/// Reads a priority argument where 0 means the current thread's. Returns 0 with the
/// error in $v0 when it is out of range.
int32_t read_priority(CpuContext* ctx, uint32_t value) {
    const int32_t prio = value ? static_cast<int32_t>(value) : current_thread().priority;
    if (prio >= 8 && prio <= 119) return prio;
    ctx->r[2] = TM_ERR_ILLEGAL_PRIORITY;
    return 0;
}

void sceKernelChangeThreadPriority(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    ThreadState* t = find_thread(ctx, 0);
    if (!t) return;
    if (g_guest_running && t->status == TM_THREAD_STOPPED) {
        ctx->r[2] = TM_ERR_DORMANT;
        return;
    }
    const int32_t prio = read_priority(ctx, ctx->r[5]);
    if (prio == 0) return;
    t->priority = prio;
    if (auto* task = guest_task(t->uid)) task->ready_order = ++g_ready_counter;
    ctx->r[2] = TM_OK;
    guest_requeue();
}

void sceKernelChangeThreadDefaultPriority(CpuContext* ctx) {
    ThreadState* t = find_thread(ctx, 0);
    if (!t) return;
    const int32_t prio = read_priority(ctx, ctx->r[5]);
    if (prio == 0) return;
    t->init_priority = t->priority = prio;
    ctx->r[2] = TM_OK;
}

/// Only the VFPU attribute can be removed ($a0) or added ($a1).
void sceKernelChangeCurrentThreadAttr(CpuContext* ctx) {
    ensure_tm();
    if ((ctx->r[4] | ctx->r[5]) & ~TM_ATTR_VFPU) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    auto& cur = current_thread();
    cur.attr = (cur.attr & ~ctx->r[4]) | ctx->r[5];
    ctx->r[2] = TM_OK;
}

void sceKernelGetThreadCurrentPriority(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = static_cast<uint32_t>(current_thread().priority);
}

void sceKernelGetThreadExitStatus(CpuContext* ctx) {
    const ThreadState* t = find_thread(ctx, TM_ERR_UNKNOWN_THID);
    if (t) ctx->r[2] = static_cast<uint32_t>(t->exit_status);
}

void sceKernelReferThreadStatus(CpuContext* ctx) {
    const ThreadState* t = find_thread(ctx, 0);
    if (!t) return;
    // Programs built with a newer SDK pass a longer structure, and its size is checked.
    const bool newer = g_compiled_sdk_version > 0x02060010u;
    if (newer && tm_u32(ctx, ctx->r[5]) > 108u) {
        ctx->r[2] = TM_ERR_ILLEGAL_SIZE;
        return;
    }
    StatusWriter(newer ? 108 : 104).name(4, t->name).put(36, t->attr).put(40, t->visible_status())
        .put(44, t->entry).put(48, t->stack_addr).put(52, t->stack_size).put(56, ctx->r[28])
        .put(60, static_cast<uint32_t>(t->init_priority)).put(64, static_cast<uint32_t>(t->priority))
        .put(68, static_cast<uint32_t>(t->wait_type)).put(72, static_cast<uint32_t>(t->wait_id))
        .put(76, static_cast<uint32_t>(t->wakeup_count)).put(80, static_cast<uint32_t>(t->exit_status))
        .put_wide(84, t->run_clocks)
        .finish(ctx, ctx->r[5]);
}

void sceKernelReferThreadRunStatus(CpuContext* ctx) {
    const ThreadState* t = find_thread(ctx, 0);
    if (!t) return;
    StatusWriter(44).put(4, t->visible_status()).put(8, static_cast<uint32_t>(t->priority))
        .put(12, static_cast<uint32_t>(t->wait_type)).put(16, static_cast<uint32_t>(t->wait_id))
        .put(20, static_cast<uint32_t>(t->wakeup_count)).put_wide(24, t->run_clocks)
        .finish(ctx, ctx->r[5]);
}

void sceKernelGetThreadStackFreeSize(CpuContext* ctx) {
    const ThreadState* t = find_thread(ctx, 0);
    if (t) ctx->r[2] = unused_stack(ctx, *t);
}

void sceKernelCheckThreadStack(CpuContext* ctx) {
    ensure_tm();
    const auto& cur = current_thread();
    const uint32_t sp = ctx->r[29];
    if (sp > cur.stack_addr && sp <= cur.stack_addr + cur.stack_size) {
        ctx->r[2] = sp - cur.stack_addr;
    } else {
        ctx->r[2] = unused_stack(ctx, cur);
    }
}

/// Calls func(arg) on a new stack of the given size.
void sceKernelExtendThreadStack(CpuContext* ctx) {
    ensure_tm();
    uint32_t size = ctx->r[4];
    const uint32_t func = ctx->r[5];
    const uint32_t arg = ctx->r[6];
    const uint32_t stack = allocate_stack(ctx, size, 0u);
    if (stack == 0) return;
    if (func == 0 || !ctx->dispatch_table) {
        if (g_guest_running) sysmem::release(stack);
        ctx->r[2] = TM_OK;
        return;
    }
    ThreadState& t = current_thread();
    const int32_t thread = t.uid;
    const auto saved_r = ctx->r;
    const uint32_t saved_pc = ctx->pc;
    const std::pair outer{t.stack_addr, t.stack_size};
    t.stack_addr = stack;
    t.stack_size = size;
    if (g_guest_running) fill_stack(ctx, t);
    ctx->r[4] = arg;
    ctx->r[29] = stack + size - 0x10u;
    ctx->r[31] = 0;
    anypsp::dispatch(ctx, func);
    const uint32_t result = ctx->r[2];
    ctx->r = saved_r;
    ctx->pc = saved_pc;
    ctx->r[2] = result;
    if (const auto self = g_threads.find(thread); self != g_threads.end()) {
        std::tie(self->second.stack_addr, self->second.stack_size) = outer;
    }
    if (g_guest_running) sysmem::release(stack);
}

/// sceKernelExtendKernelStack(type, function, argument): the same with a fixed size. What the type does is not known;
/// PPSSPP ignores it, too.
void sceKernelExtendKernelStack(CpuContext* ctx) {
    constexpr uint32_t kSize = 0x4000;
    ctx->r[4] = kSize;
    sceKernelExtendThreadStack(ctx);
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

/// Moves the first thread of a priority's ready queue to its end.
void sceKernelRotateThreadReadyQueue(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    ensure_tm();
    const int32_t prio = read_priority(ctx, ctx->r[4]);
    if (prio == 0) return;
    ctx->r[2] = TM_OK;
    if (!g_guest_running) return;
    GuestTask* first = nullptr;
    if (prio == current_thread().priority) {
        first = guest_task(g_current_thread);
    } else {
        for (const auto& [uid, task] : guest_tasks()) {
            const auto info = g_threads.find(uid);
            if (task->done || (task->blocked && !task->ready) || info == g_threads.end()) continue;
            if (info->second.priority != prio || info->second.suspended) continue;
            if (!first || task->ready_order < first->ready_order) first = task.get();
        }
    }
    if (first) first->ready_order = ++g_ready_counter;
    guest_requeue();
}

/// The state is 1 while threads are switched and 0 while they are not.
void sceKernelSuspendDispatchThread(CpuContext* ctx) {
    ensure_tm();
    if (g_interrupt_depth || !cpu_interrupts_enabled()) {
        ctx->r[2] = g_interrupt_depth ? TM_ERR_ILLEGAL_CONTEXT : TM_ERR_INTERRUPTS_DISABLED;
        return;
    }
    ctx->r[2] = g_dispatch_disabled ? 0u : 1u;
    g_dispatch_disabled = 1;
}

void sceKernelResumeDispatchThread(CpuContext* ctx) {
    ensure_tm();
    if (g_interrupt_depth || !cpu_interrupts_enabled()) {
        ctx->r[2] = g_interrupt_depth ? TM_ERR_ILLEGAL_CONTEXT : TM_ERR_INTERRUPTS_DISABLED;
        return;
    }
    g_dispatch_disabled = ctx->r[4] != 0 ? 0 : 1;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void delay_thread(CpuContext* ctx, uint64_t usec, bool callbacks) {
    if (guest_sleep(ctx, usec, callbacks)) return;
    tm_sleep_us(usec);
    ctx->r[2] = TM_OK;
}

void sceKernelDelayThread(CpuContext* ctx) {
    ensure_tm();
    delay_thread(ctx, ctx->r[4], false);
}

void sceKernelDelayThreadCB(CpuContext* ctx) {
    ensure_tm();
    delay_thread(ctx, ctx->r[4], true);
}

void sceKernelDelaySysClockThread(CpuContext* ctx) {
    ensure_tm();
    delay_thread(ctx, tm_read_clock(ctx, ctx->r[4]), false);
}

void sceKernelDelaySysClockThreadCB(CpuContext* ctx) {
    ensure_tm();
    delay_thread(ctx, tm_read_clock(ctx, ctx->r[4]), true);
}

void sceKernelIsUserModeThread(CpuContext* ctx) {
    ensure_tm();
    constexpr uint32_t kKernelThread = 0x1000u;
    ctx->r[2] = current_thread().attr & kKernelThread ? 0u : 1u;
}

void sceKernelGetThreadmanIdList(CpuContext* ctx) {
    ensure_tm();
    const uint32_t type = ctx->r[4];
    const uint32_t buf = ctx->r[5];
    const int32_t capacity = static_cast<int32_t>(ctx->r[6]);
    std::vector<int32_t> ids;
    const auto add = [&ids](const auto& map) {
        for (const auto& [id, state] : map) ids.push_back(id);
    };
    const auto add_threads = [&ids](auto&& matches) {
        for (const auto& [id, thread] : g_threads) {
            if (matches(thread)) ids.push_back(id);
        }
    };
    const auto waits_for = [](int32_t wait) {
        return [wait](const ThreadState& t) { return t.status == TM_THREAD_WAITING && t.wait_type == wait; };
    };
    switch (type) {
    case 1: add(g_threads); break;
    case 2: add(g_semas); break;
    case 3: add(g_eflags); break;
    case 4: add(g_mbxs); break;
    case 5: add(g_vpls); break;
    case 6: add(g_fpls); break;
    case 7: add(g_msgpipes); break;
    case 8: add(g_callbacks); break;
    case 9: add(g_thread_event_handlers); break;
    case 10: add(g_alarms); break;
    case 11: add(g_vtimers); break;
    case 12: add(g_mutexes); break;
    case 13: add(g_lwmutexes); break;
    case 14: add(g_tls_pools); break;
    case 0x40: add_threads(waits_for(TM_WAIT_SLEEP)); break;
    case 0x41: add_threads(waits_for(TM_WAIT_DELAY)); break;
    case 0x42: add_threads([](const ThreadState& t) { return t.suspended; }); break;
    case 0x43: add_threads([](const ThreadState& t) { return t.status == TM_THREAD_STOPPED; }); break;
    default: ctx->r[2] = TM_ERR_ILLEGAL_TYPE; return;
    }
    if (capacity < 0) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    std::sort(ids.begin(), ids.end());
    uint32_t written = 0;
    for (const int32_t id : ids) {
        if (written >= static_cast<uint32_t>(capacity)) break;
        tm_put(ctx, buf, written * 4u, static_cast<uint32_t>(id));
        ++written;
    }
    if (ctx->r[7] != 0) tm_put(ctx, ctx->r[7], 0, static_cast<uint32_t>(ids.size()));
    ctx->r[2] = written;
}

void sceKernelGetThreadmanIdType(CpuContext* ctx) {
    ensure_tm();
    const int32_t uid = static_cast<int32_t>(ctx->r[4]);
    uint32_t type = TM_ERR_ILLEGAL_ARGUMENT;
    if (g_threads.contains(uid)) type = 1;
    else if (g_semas.contains(uid)) type = 2;
    else if (g_eflags.contains(uid)) type = 3;
    else if (g_mbxs.contains(uid)) type = 4;
    else if (g_vpls.contains(uid)) type = 5;
    else if (g_fpls.contains(uid)) type = 6;
    else if (g_msgpipes.contains(uid)) type = 7;
    else if (g_callbacks.contains(uid)) type = 8;
    else if (g_thread_event_handlers.contains(uid)) type = 9;
    else if (g_alarms.contains(uid)) type = 10;
    else if (g_vtimers.contains(uid)) type = 11;
    else if (g_mutexes.contains(uid)) type = 12;
    else if (g_lwmutexes.contains(uid)) type = 13;
    else if (g_tls_pools.contains(uid)) type = 14;
    ctx->r[2] = type;
}

// ---------------------------------------------------------------------------
// Semaphores
// ---------------------------------------------------------------------------
/// Finds an object by the id in $a0, or sets the error for an unknown one.
template <typename Map>
auto* find_object(CpuContext* ctx, Map& map, uint32_t error) {
    ensure_tm();
    const auto it = map.find(static_cast<int32_t>(ctx->r[4]));
    if (it == map.end()) ctx->r[2] = error;
    return it == map.end() ? nullptr : &it->second;
}

/// Writes the number of released threads to an optional output pointer.
void put_waiter_count(CpuContext* ctx, uint32_t address, uint32_t count) {
    if (address != 0) tm_put(ctx, address, 0, count);
}

void sceKernelCreateSema(CpuContext* ctx) {
    ensure_tm();
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    if (ctx->r[5] >= 0x200u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    SemaState s;
    s.name = tm_name(ctx, ctx->r[4]);
    s.attr = ctx->r[5];
    s.init_count = s.count = static_cast<int32_t>(ctx->r[6]);
    s.max_count = static_cast<int32_t>(ctx->r[7]);
    const int32_t id = next_uid();
    g_semas[id] = std::move(s);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteSema(CpuContext* ctx) {
    if (!find_object(ctx, g_semas, TM_ERR_UNKNOWN_SEMID)) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_SEMA, id, TM_ERR_WAIT_DELETE);
    g_semas.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void wait_sema_try(CpuContext* ctx) {
    SemaState* sema = find_object(ctx, g_semas, TM_ERR_UNKNOWN_SEMID);
    if (!sema) return;
    const int32_t need = static_cast<int32_t>(ctx->r[5]);
    if (need <= 0 || need > sema->max_count) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    // A new waiter goes behind the threads that already wait. Even when the count is enough for it,
    // it waits for its turn, or for a signal, which wakes every thread that can go on.
    const auto id = static_cast<int32_t>(ctx->r[4]);
    const bool first = g_completing_waits ? sema->signaled || !has_waiters_ahead(TM_WAIT_SEMA, id)
                                          : count_waiters(TM_WAIT_SEMA, id) == 0;
    if (first && sema->count >= need) {
        sema->count -= need;
        ctx->r[2] = TM_OK;
        return;
    }
    ctx->r[2] = would_block(TM_ERR_WAIT_TIMEOUT);
}

void sceKernelWaitSema(CpuContext* ctx) { guest_wait(ctx, &wait_sema_try, 6, TM_WAIT_SEMA); }

void sceKernelWaitSemaCB(CpuContext* ctx) { guest_wait(ctx, &wait_sema_try, 6, TM_WAIT_SEMA, true); }

void sceKernelPollSema(CpuContext* ctx) {
    if (static_cast<int32_t>(ctx->r[5]) <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    SemaState* sema = find_object(ctx, g_semas, TM_ERR_UNKNOWN_SEMID);
    if (!sema) return;
    const int32_t need = static_cast<int32_t>(ctx->r[5]);
    if (need <= 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    if (sema->count < need || count_waiters(TM_WAIT_SEMA, static_cast<int32_t>(ctx->r[4])) != 0) {
        ctx->r[2] = TM_ERR_SEMA_ZERO;
        return;
    }
    sema->count -= need;
    ctx->r[2] = TM_OK;
}

void sceKernelSignalSema(CpuContext* ctx) {
    SemaState* sema = find_object(ctx, g_semas, TM_ERR_UNKNOWN_SEMID);
    if (!sema) return;
    const int32_t signal = static_cast<int32_t>(ctx->r[5]);
    const int64_t waiting = count_waiters(TM_WAIT_SEMA, static_cast<int32_t>(ctx->r[4]));
    const int64_t next = static_cast<int64_t>(sema->count) + signal;
    if (next - waiting > sema->max_count) {
        ctx->r[2] = TM_ERR_SEMA_OVF;
        return;
    }
    sema->count = static_cast<int32_t>(next);
    sema->signaled = true;
    complete_waits();
    sema->signaled = false;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelSema(CpuContext* ctx) {
    SemaState* sema = find_object(ctx, g_semas, TM_ERR_UNKNOWN_SEMID);
    if (!sema) return;
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (count > sema->max_count) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    sema->count = count < 0 ? sema->init_count : count;
    put_waiter_count(ctx, ctx->r[6],
                     release_waiters(TM_WAIT_SEMA, static_cast<int32_t>(ctx->r[4]), TM_ERR_WAIT_CANCEL));
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferSemaStatus(CpuContext* ctx) {
    const SemaState* sema = find_object(ctx, g_semas, TM_ERR_UNKNOWN_SEMID);
    if (!sema) return;
    StatusWriter(56).name(4, sema->name).put(36, sema->attr)
        .put(40, static_cast<uint32_t>(sema->init_count)).put(44, static_cast<uint32_t>(sema->count))
        .put(48, static_cast<uint32_t>(sema->max_count))
        .put(52, count_waiters(TM_WAIT_SEMA, static_cast<int32_t>(ctx->r[4])))
        .finish(ctx, ctx->r[5]);
}

// ---------------------------------------------------------------------------
// Event flags
// ---------------------------------------------------------------------------
constexpr uint32_t TM_EVENT_ATTR_MULTI = 0x200u; // several threads may wait

void sceKernelCreateEventFlag(CpuContext* ctx) {
    ensure_tm();
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    if ((ctx->r[5] & 0x100u) != 0u || ctx->r[5] >= 0x300u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    EventFlagState e;
    e.name = tm_name(ctx, ctx->r[4]);
    e.attr = ctx->r[5];
    e.init_pattern = e.pattern = ctx->r[6];
    const int32_t id = next_uid();
    g_eflags[id] = std::move(e);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteEventFlag(CpuContext* ctx) {
    if (!find_object(ctx, g_eflags, TM_ERR_UNKNOWN_EVFID)) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_EVENTFLAG, id, TM_ERR_WAIT_DELETE);
    g_eflags.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelSetEventFlag(CpuContext* ctx) {
    EventFlagState* flag = find_object(ctx, g_eflags, TM_ERR_UNKNOWN_EVFID);
    if (!flag) return;
    flag->pattern |= ctx->r[5];
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelClearEventFlag(CpuContext* ctx) {
    EventFlagState* flag = find_object(ctx, g_eflags, TM_ERR_UNKNOWN_EVFID);
    if (!flag) return;
    flag->pattern &= ctx->r[5]; // the mask names the bits to keep
    ctx->r[2] = TM_OK;
}

/// Checks the pattern and clears the bits that the caller asks to clear.
bool event_flag_matches(CpuContext* ctx, EventFlagState& flag, bool always_report) {
    const uint32_t bits = ctx->r[5];
    const uint32_t mode = ctx->r[6];
    const uint32_t pattern = flag.pattern;
    const bool match = (mode & TM_EVENT_WAITOR) ? (pattern & bits) != 0u : (pattern & bits) == bits;
    if (match) {
        if (mode & TM_EVENT_WAITCLEAR) flag.pattern &= ~bits;
        if (mode & TM_EVENT_WAITCLEARALL) flag.pattern = 0u;
    }
    if (ctx->r[7] != 0 && (match || always_report)) tm_put(ctx, ctx->r[7], 0, pattern);
    return match;
}

uint32_t event_flag_argument_error(CpuContext* ctx) {
    const uint32_t mode = ctx->r[6];
    if ((mode & ~(TM_EVENT_WAITOR | TM_EVENT_WAITCLEAR | TM_EVENT_WAITCLEARALL)) != 0u) return TM_ERR_ILLEGAL_WAIT_MODE;
    if ((mode & TM_EVENT_WAITCLEAR) && (mode & TM_EVENT_WAITCLEARALL)) return TM_ERR_ILLEGAL_WAIT_MODE;
    return ctx->r[5] == 0u ? TM_ERR_EVF_ILPAT : 0u;
}

void event_flag_wait_try(CpuContext* ctx) {
    EventFlagState* flag = nullptr;
    if (const uint32_t error = event_flag_argument_error(ctx)) {
        ctx->r[2] = error;
        return;
    }
    flag = find_object(ctx, g_eflags, TM_ERR_UNKNOWN_EVFID);
    if (!flag) return;
    if (event_flag_matches(ctx, *flag, false)) {
        ctx->r[2] = TM_OK;
        return;
    }
    if (!g_completing_waits && !(flag->attr & TM_EVENT_ATTR_MULTI) &&
        count_waiters(TM_WAIT_EVENTFLAG, static_cast<int32_t>(ctx->r[4])) != 0) {
        ctx->r[2] = TM_ERR_EVF_MULTI;
        return;
    }
    ctx->r[2] = would_block(TM_OK);
}

void event_flag_wait(CpuContext* ctx, bool callbacks) {
    // Bad arguments are found before disabled interrupts, but not in a handler.
    if (const uint32_t error = event_flag_argument_error(ctx); error != 0 && g_interrupt_depth == 0) {
        ctx->r[2] = error;
        return;
    }
    guest_wait(ctx, &event_flag_wait_try, 8, TM_WAIT_EVENTFLAG, callbacks);
}
void sceKernelWaitEventFlag(CpuContext* ctx) { event_flag_wait(ctx, false); }
void sceKernelWaitEventFlagCB(CpuContext* ctx) { event_flag_wait(ctx, true); }

void sceKernelPollEventFlag(CpuContext* ctx) {
    if (const uint32_t error = event_flag_argument_error(ctx)) {
        ctx->r[2] = error;
        return;
    }
    EventFlagState* flag = find_object(ctx, g_eflags, TM_ERR_UNKNOWN_EVFID);
    if (!flag) return;
    if (event_flag_matches(ctx, *flag, true)) {
        ctx->r[2] = TM_OK;
        return;
    }
    const bool taken = !(flag->attr & TM_EVENT_ATTR_MULTI) &&
                       count_waiters(TM_WAIT_EVENTFLAG, static_cast<int32_t>(ctx->r[4])) != 0;
    ctx->r[2] = taken ? TM_ERR_EVF_MULTI : TM_ERR_EVF_COND;
}

void sceKernelCancelEventFlag(CpuContext* ctx) {
    EventFlagState* flag = find_object(ctx, g_eflags, TM_ERR_UNKNOWN_EVFID);
    if (!flag) return;
    flag->pattern = ctx->r[5];
    put_waiter_count(ctx, ctx->r[6],
                     release_waiters(TM_WAIT_EVENTFLAG, static_cast<int32_t>(ctx->r[4]), TM_ERR_WAIT_CANCEL));
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferEventFlagStatus(CpuContext* ctx) {
    const EventFlagState* flag = find_object(ctx, g_eflags, TM_ERR_UNKNOWN_EVFID);
    if (!flag) return;
    StatusWriter(52).name(4, flag->name).put(36, flag->attr).put(40, flag->init_pattern)
        .put(44, flag->pattern)
        .put(48, count_waiters(TM_WAIT_EVENTFLAG, static_cast<int32_t>(ctx->r[4])))
        .finish(ctx, ctx->r[5]);
}

// ---------------------------------------------------------------------------
// Mutexes (ThreadManForUser)
// ---------------------------------------------------------------------------
void sceKernelCreateMutex(CpuContext* ctx) {
    ensure_tm();
    const uint32_t attr = ctx->r[5];
    const int32_t init = static_cast<int32_t>(ctx->r[6]);
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    if ((attr & ~0xBFFu) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    if (init < 0 || (init > 1 && !(attr & TM_MUTEX_ATTR_RECURSIVE))) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    MutexState m;
    m.name = tm_name(ctx, ctx->r[4]);
    m.attr = attr;
    m.init_count = m.count = init;
    m.owner = init > 0 ? g_current_thread : 0;
    const int32_t id = next_uid();
    g_mutexes[id] = std::move(m);
    ctx->r[2] = static_cast<uint32_t>(id);
}

/// The lock rules shared by mutexes and lightweight mutexes. Returns TM_WOULD_BLOCK when
/// another thread owns the lock.
struct LockErrors {
    uint32_t overflow;
    uint32_t recursive;
};
uint32_t take_lock(int32_t& level, int32_t& owner, uint32_t attr, int32_t count, LockErrors errors) {
    const bool recursive = (attr & TM_MUTEX_ATTR_RECURSIVE) != 0u;
    if (count <= 0 || (count > 1 && !recursive)) return TM_ERR_ILLEGAL_COUNT;
    if (level == 0) {
        owner = g_current_thread;
        level = count;
        return TM_OK;
    }
    if (owner != g_current_thread) return TM_WOULD_BLOCK;
    if (!recursive) return errors.recursive;
    if (count > INT32_MAX - level) return errors.overflow;
    level += count;
    return TM_OK;
}

constexpr LockErrors kMutexErrors{TM_ERR_MUTEX_LOCK_OVERFLOW, TM_ERR_MUTEX_RECURSIVE};

void mutex_lock_try(CpuContext* ctx) {
    MutexState* m = find_object(ctx, g_mutexes, TM_ERR_MUTEX_NOT_FOUND);
    if (!m) return;
    const uint32_t result = take_lock(m->count, m->owner, m->attr, static_cast<int32_t>(ctx->r[5]), kMutexErrors);
    ctx->r[2] = result == TM_WOULD_BLOCK ? would_block(TM_ERR_WAIT_TIMEOUT) : result;
}

void sceKernelLockMutex(CpuContext* ctx) { guest_wait(ctx, &mutex_lock_try, 6, TM_WAIT_MUTEX); }
void sceKernelLockMutexCB(CpuContext* ctx) {
    if (const uint32_t error = wait_context_error()) {
        ctx->r[2] = error;
        return;
    }
    // Callbacks do not run when the call fails.
    if (const MutexState* m = find_object(ctx, g_mutexes, TM_ERR_MUTEX_NOT_FOUND)) {
        MutexState trial = *m;
        const uint32_t result =
            take_lock(trial.count, trial.owner, m->attr, static_cast<int32_t>(ctx->r[5]), kMutexErrors);
        if (result == TM_OK || result == TM_WOULD_BLOCK) {
            guest_wait(ctx, &mutex_lock_try, 6, TM_WAIT_MUTEX, true);
        } else {
            ctx->r[2] = result;
        }
    }
}
void sceKernelTryLockMutex(CpuContext* ctx) {
    MutexState* m = find_object(ctx, g_mutexes, TM_ERR_MUTEX_NOT_FOUND);
    if (!m) return;
    const uint32_t result = take_lock(m->count, m->owner, m->attr, static_cast<int32_t>(ctx->r[5]), kMutexErrors);
    ctx->r[2] = result == TM_WOULD_BLOCK ? TM_ERR_MUTEX_LOCKED : result;
}

void sceKernelUnlockMutex(CpuContext* ctx) {
    MutexState* m = find_object(ctx, g_mutexes, TM_ERR_MUTEX_NOT_FOUND);
    if (!m) return;
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (count <= 0 || (count > 1 && !(m->attr & TM_MUTEX_ATTR_RECURSIVE))) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    if (m->count == 0 || m->owner != g_current_thread) {
        ctx->r[2] = TM_ERR_MUTEX_UNLOCKED;
        return;
    }
    if (count > m->count) {
        ctx->r[2] = TM_ERR_MUTEX_UNLOCK_UNDERFLOW;
        return;
    }
    m->count -= count;
    if (m->count == 0) m->owner = 0;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelDeleteMutex(CpuContext* ctx) {
    if (!find_object(ctx, g_mutexes, TM_ERR_MUTEX_NOT_FOUND)) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_MUTEX, id, TM_ERR_WAIT_DELETE);
    g_mutexes.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelMutex(CpuContext* ctx) {
    MutexState* m = find_object(ctx, g_mutexes, TM_ERR_MUTEX_NOT_FOUND);
    if (!m) return;
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (count > 1 && !(m->attr & TM_MUTEX_ATTR_RECURSIVE)) {
        ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
        return;
    }
    put_waiter_count(ctx, ctx->r[6],
                     release_waiters(TM_WAIT_MUTEX, static_cast<int32_t>(ctx->r[4]), TM_ERR_WAIT_CANCEL));
    m->count = std::max(count, 0);
    m->owner = count > 0 ? g_current_thread : 0;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferMutexStatus(CpuContext* ctx) {
    const MutexState* m = find_object(ctx, g_mutexes, TM_ERR_MUTEX_NOT_FOUND);
    if (!m) return;
    StatusWriter(56).name(4, m->name).put(36, m->attr).put(40, static_cast<uint32_t>(m->init_count))
        .put(44, static_cast<uint32_t>(m->count))
        .put(48, m->count > 0 ? static_cast<uint32_t>(m->owner) : UINT32_MAX)
        .put(52, count_waiters(TM_WAIT_MUTEX, static_cast<int32_t>(ctx->r[4])))
        .finish(ctx, ctx->r[5]);
}

// ---------------------------------------------------------------------------
// Lightweight mutexes: the state is in the program's 32-byte work area, which the
// caller names instead of an id.
// ---------------------------------------------------------------------------
struct LwMutexArea {
    int32_t level = 0;
    int32_t owner = 0;
    uint32_t attr = 0;
    uint32_t waiting = 0;
    int32_t id = 0;
};

LwMutexArea read_lwmutex(CpuContext* ctx, uint32_t address) {
    return {static_cast<int32_t>(tm_u32(ctx, address)), static_cast<int32_t>(tm_u32(ctx, address + 4)),
            tm_u32(ctx, address + 8), tm_u32(ctx, address + 12), static_cast<int32_t>(tm_u32(ctx, address + 16))};
}

void write_lwmutex(CpuContext* ctx, uint32_t address, const LwMutexArea& area) {
    tm_put(ctx, address, 0, static_cast<uint32_t>(area.level));
    tm_put(ctx, address, 4, static_cast<uint32_t>(area.owner));
    tm_put(ctx, address, 8, area.attr);
    tm_put(ctx, address, 12, area.waiting);
    tm_put(ctx, address, 16, static_cast<uint32_t>(area.id));
}

bool lwmutex_exists(uint32_t address) {
    return g_lwmutexes.contains(read_lwmutex(guest_tasks().at(g_root_thread)->ctx, address).id);
}

/// Queues are keyed by the work area address, which waiting threads hold in $a0.
int32_t lwmutex_queue(uint32_t address) { return static_cast<int32_t>(address); }

constexpr LockErrors kLwMutexErrors{TM_ERR_LWMUTEX_LOCK_OVERFLOW, TM_ERR_LWMUTEX_RECURSIVE};

/// Returns the result of taking the lock, or TM_WOULD_BLOCK.
uint32_t lwmutex_take(CpuContext* ctx) {
    ensure_tm();
    const uint32_t address = ctx->r[4];
    if (!tm_readable(ctx, address, 32)) return TM_ERR_ACCESS;
    LwMutexArea area = read_lwmutex(ctx, address);
    if (area.id == -1) return TM_ERR_LWMUTEX_NOT_FOUND; // deleted
    const uint32_t result = take_lock(area.level, area.owner, area.attr, static_cast<int32_t>(ctx->r[5]), kLwMutexErrors);
    if (result == TM_OK) write_lwmutex(ctx, address, area);
    return result;
}

/// Only waiting involves the kernel, which has to know the mutex.
uint32_t lwmutex_take_or_wait(CpuContext* ctx) {
    const uint32_t result = lwmutex_take(ctx);
    if (result != TM_WOULD_BLOCK || g_lwmutexes.contains(read_lwmutex(ctx, ctx->r[4]).id)) return result;
    return TM_ERR_LWMUTEX_NOT_FOUND;
}

void lwmutex_lock_try(CpuContext* ctx) {
    const uint32_t result = lwmutex_take_or_wait(ctx);
    ctx->r[2] = result == TM_WOULD_BLOCK ? would_block(TM_ERR_WAIT_TIMEOUT) : result;
}

void lwmutex_lock(CpuContext* ctx, bool callbacks) {
    if (const uint32_t error = wait_context_error()) {
        ctx->r[2] = error;
        return;
    }
    // A free lock is taken without calling the kernel, so no callback runs then.
    const uint32_t result = lwmutex_take_or_wait(ctx);
    if (result != TM_WOULD_BLOCK) ctx->r[2] = result;
    else guest_wait(ctx, &lwmutex_lock_try, 6, TM_WAIT_LWMUTEX, callbacks);
}
void sceKernelLockLwMutex(CpuContext* ctx) { lwmutex_lock(ctx, false); }
void sceKernelLockLwMutexCB(CpuContext* ctx) { lwmutex_lock(ctx, true); }

void lwmutex_try_lock(CpuContext* ctx, bool detailed_errors) {
    const uint32_t result = lwmutex_take(ctx);
    if (result == TM_OK) ctx->r[2] = TM_OK;
    else if (!detailed_errors) ctx->r[2] = TM_ERR_MUTEX_LOCKED;
    else ctx->r[2] = result == TM_WOULD_BLOCK ? TM_ERR_LWMUTEX_LOCKED : result;
}
void sceKernelTryLockLwMutex(CpuContext* ctx) { lwmutex_try_lock(ctx, false); }
void sceKernelTryLockLwMutex600(CpuContext* ctx) { lwmutex_try_lock(ctx, true); }

void sceKernelUnlockLwMutex(CpuContext* ctx) {
    ensure_tm();
    const uint32_t address = ctx->r[4];
    if (!tm_readable(ctx, address, 32)) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    LwMutexArea area = read_lwmutex(ctx, address);
    const int32_t count = static_cast<int32_t>(ctx->r[5]);
    if (area.id == -1) ctx->r[2] = TM_ERR_LWMUTEX_NOT_FOUND;
    else if (count <= 0) ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
    else if (count > 1 && !(area.attr & TM_MUTEX_ATTR_RECURSIVE)) ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
    else if (area.level == 0 || area.owner != g_current_thread) ctx->r[2] = TM_ERR_LWMUTEX_UNLOCKED;
    else if (count > area.level) ctx->r[2] = TM_ERR_LWMUTEX_UNLOCK_UNDERFLOW;
    else {
        area.level -= count;
        if (area.level == 0) area.owner = 0;
        write_lwmutex(ctx, address, area);
        ctx->r[2] = TM_OK;
        guest_wake();
    }
}

void refer_lwmutex(CpuContext* ctx, int32_t id) {
    const auto it = g_lwmutexes.find(id);
    if (it == g_lwmutexes.end()) {
        ctx->r[2] = TM_ERR_LWMUTEX_NOT_FOUND;
        return;
    }
    const uint32_t address = it->second.workarea;
    const LwMutexArea area = read_lwmutex(ctx, address);
    StatusWriter(64).name(4, it->second.name).put(36, area.attr).put(40, static_cast<uint32_t>(id))
        .put(44, address).put(48, static_cast<uint32_t>(it->second.init_count))
        .put(52, static_cast<uint32_t>(area.level))
        .put(56, area.level > 0 ? static_cast<uint32_t>(area.owner) : UINT32_MAX)
        .put(60, count_waiters(TM_WAIT_LWMUTEX, lwmutex_queue(address)))
        .finish(ctx, ctx->r[5]);
}
/// How often the mutex is locked.
void sceKernelQueryLwMutexLockCount(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(read_lwmutex(ctx, ctx->r[4]).level);
}
void sceKernelReferLwMutexStatusByID(CpuContext* ctx) { refer_lwmutex(ctx, static_cast<int32_t>(ctx->r[4])); }
void sceKernelReferLwMutexStatus(CpuContext* ctx) {
    if (!tm_readable(ctx, ctx->r[4], 32)) ctx->r[2] = TM_ERR_ACCESS;
    else refer_lwmutex(ctx, read_lwmutex(ctx, ctx->r[4]).id);
}

bool lwmutex_has_priority_order(int32_t address) {
    CpuContext* ctx = guest_tasks().at(g_root_thread)->ctx;
    return (read_lwmutex(ctx, static_cast<uint32_t>(address)).attr & TM_ATTR_PRIORITY) != 0u;
}

void sceKernelCreateLwMutex(CpuContext* ctx) {
    ensure_tm();
    const uint32_t address = ctx->r[4];
    const uint32_t attr = ctx->r[6];
    const int32_t init = static_cast<int32_t>(ctx->r[7]);
    if (ctx->r[5] == 0) ctx->r[2] = TM_ERR_ERROR;
    else if (attr >= 0x400u) ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
    else if (init < 0 || (init > 1 && !(attr & TM_MUTEX_ATTR_RECURSIVE))) ctx->r[2] = TM_ERR_ILLEGAL_COUNT;
    else if (!tm_readable(ctx, address, 32)) ctx->r[2] = TM_ERR_ACCESS;
    else {
        const int32_t id = next_uid();
        g_lwmutexes[id] = LwMutexState{tm_name(ctx, ctx->r[5]), address, init};
        for (uint32_t offset = 20; offset < 32; offset += 4) tm_put(ctx, address, offset, 0u);
        write_lwmutex(ctx, address, {init, init > 0 ? g_current_thread : 0, attr, 0u, id});
        ctx->r[2] = TM_OK;
    }
}

void sceKernelDeleteLwMutex(CpuContext* ctx) {
    ensure_tm();
    const uint32_t address = ctx->r[4];
    if (!tm_readable(ctx, address, 32)) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    if (g_lwmutexes.erase(read_lwmutex(ctx, address).id) == 0) {
        ctx->r[2] = TM_ERR_LWMUTEX_NOT_FOUND;
        return;
    }
    release_waiters(TM_WAIT_LWMUTEX, lwmutex_queue(address), TM_ERR_WAIT_DELETE);
    write_lwmutex(ctx, address, {0, -1, 0u, 0u, -1});
    ctx->r[2] = TM_OK;
    guest_wake();
}

// ---------------------------------------------------------------------------
// Partition memory, system info & modules
// ---------------------------------------------------------------------------
void sceKernelLibcGettimeofday(CpuContext* ctx) {
    if (ctx->mem && ctx->r[4] != 0) {
        const uint64_t usec = host_date_us();
        ctx->mem->write_u32(ctx->r[4] + 0, static_cast<uint32_t>(usec / 1000000));
        ctx->mem->write_u32(ctx->r[4] + 4, static_cast<uint32_t>(usec % 1000000));
    }
    ctx->r[2] = TM_OK;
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

int32_t g_exit_callback = 0;

/// Programs built before SDK 3.95 get no error for an unknown callback.
void sceKernelRegisterExitCallback(CpuContext* ctx) {
    ensure_tm();
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    const bool checked = g_compiled_sdk_version >= 0x03090500u;
    ctx->r[2] = checked && !g_callbacks.contains(id) ? TM_ERR_ILLEGAL_ARGUMENT : TM_OK;
    if (ctx->r[2] == TM_OK) g_exit_callback = id;
}

/// LoadExecForUser_362A956B: resets a structure that the argument of the registered
/// exit callback belongs to: {mode, parameters, argument}.
void check_exit_callback(CpuContext* ctx) {
    const auto it = g_callbacks.find(g_exit_callback);
    if (it == g_callbacks.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_CBID;
        return;
    }
    const uint32_t arg = it->second.arg;
    if (arg < 8u || !tm_readable(ctx, arg - 8u, 12)) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    if (tm_u32(ctx, arg - 8u) >= 4u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ARGUMENT;
        return;
    }
    const uint32_t parameters = tm_u32(ctx, arg - 4u);
    if (!tm_readable(ctx, parameters, 12)) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    if (tm_u32(ctx, parameters) < 12u) {
        ctx->r[2] = TM_ERR_ILLEGAL_SIZE;
        return;
    }
    tm_put(ctx, parameters, 4, 0u);
    tm_put(ctx, parameters, 8, UINT32_MAX);
    ctx->r[2] = TM_OK;
}

bool has_pending_callbacks(int32_t thread) {
    return std::any_of(g_callbacks.begin(), g_callbacks.end(), [thread](const auto& entry) {
        return entry.second.notify_count != 0 && entry.second.thread == thread;
    });
}

void fire_pending_callbacks(CpuContext* ctx) {
    if (!ctx || !ctx->dispatch_table) return;
    // The guest code may add, delete or notify callbacks, so look again after each one.
    int32_t last = INT32_MIN;
    for (;;) {
        auto it = std::find_if(g_callbacks.upper_bound(last), g_callbacks.end(), [](const auto& entry) {
            const auto& cb = entry.second;
            return cb.notify_count && cb.func && (!g_guest_running || cb.thread == g_current_thread);
        });
        if (it == g_callbacks.end()) return;
        last = it->first;
        auto& cb = it->second;
        const auto saved_r = ctx->r;
        const uint32_t saved_pc = ctx->pc;
        const int32_t thread = g_current_thread;
        ++g_threads.at(thread).callback_depth;
        ctx->r[4] = std::exchange(cb.notify_count, 0u);
        ctx->r[5] = std::exchange(cb.notify_arg, 0u);
        ctx->r[6] = cb.arg;
        ctx->r[31] = 0;
        anypsp::dispatch(ctx, cb.func);
        const bool remove = ctx->r[2] != 0u;
        if (const auto self = g_threads.find(thread); self != g_threads.end()) --self->second.callback_depth;
        ctx->r = saved_r;
        ctx->pc = saved_pc;
        if (remove) g_callbacks.erase(last); // the function asked for it
    }
}

void sceKernelCreateCallback(CpuContext* ctx) {
    ensure_tm();
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    if (ctx->r[5] >= 0x80000000u) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    const int32_t id = next_uid();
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
    if (g_interrupt_depth || current_thread().callback_depth) {
        ctx->r[2] = TM_ERR_ILLEGAL_CONTEXT;
        return;
    }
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
void sceKernelDevkitVersion(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = 0x06060110u; // 6.61
}
void sceKernelSetCompiledSdkVersion(CpuContext* ctx) {
    g_compiled_sdk_version = ctx->r[4];
    ctx->r[2] = TM_OK;
}
void sceKernelGetCompiledSdkVersion(CpuContext* ctx) {
    ctx->r[2] = g_compiled_sdk_version;
}
// The errors of the three with a range follow misc/dcache of pspautotests.
void sceKernelDcacheWritebackAll(CpuContext* ctx) {
    ensure_tm();
    if (ctx->mem) ctx->mem->data_changed(); // from now on the GE sees it
    ctx->r[2] = TM_OK;
}
void sceKernelDcacheWritebackInvalidateAll(CpuContext* ctx) { sceKernelDcacheWritebackAll(ctx); }
void sceKernelDcacheWritebackRange(CpuContext* ctx) {
    constexpr uint32_t kBadSize = 0x80000104u;
    if (static_cast<int32_t>(ctx->r[5]) < 0) ctx->r[2] = kBadSize;
    else sceKernelDcacheWritebackAll(ctx);
}
void sceKernelDcacheWritebackInvalidateRange(CpuContext* ctx) { sceKernelDcacheWritebackRange(ctx); }
void sceKernelDcacheInvalidateRange(CpuContext* ctx) {
    constexpr uint32_t kBadAddress = 0x800200D3u, kNotWholeLines = 0x8002044Cu, kLineMask = 63;
    const uint32_t address = ctx->r[4], size = ctx->r[5];
    const bool beyond_user = ((address | size | (address + size)) & 0x80000000u) != 0u;
    if (beyond_user && !sysmem::called_from_kernel(ctx)) ctx->r[2] = kBadAddress;
    else ctx->r[2] = size != 0u && ((address | size) & kLineMask) != 0u ? kNotWholeLines : TM_OK;
}

// ---------------------------------------------------------------------------
// Message pipes
// ---------------------------------------------------------------------------
/// Checks the partition argument that all pools share. Returns true when it is fine.
bool check_pool_partition(CpuContext* ctx) {
    uint32_t error = sysmem::check_user_partition(ctx->r[5], TM_ERR_ILLEGAL_PERM);
    if (error == TM_ERR_ILLEGAL_PERM && sysmem::called_from_kernel(ctx)) error = 0;
    if (error) ctx->r[2] = error;
    return error == 0u;
}

uint32_t allocate_pool(CpuContext* ctx, uint32_t attr, uint32_t size) {
    const auto placement = (attr & TM_ATTR_HIGH_MEMORY) ? sysmem::Placement::High : sysmem::Placement::Low;
    return sysmem::allocate(ctx->r[5], placement, size);
}

void sceKernelCreateMsgPipe(CpuContext* ctx) {
    ensure_tm();
    MsgPipeState p;
    p.attr = ctx->r[6];
    p.buf_size = ctx->r[7];
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_NO_MEMORY;
        return;
    }
    if (!check_pool_partition(ctx)) return;
    if ((p.attr & ~0x51FFu) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    if (p.buf_size != 0) {
        p.memory = allocate_pool(ctx, p.attr, p.buf_size);
        if (p.memory == 0) {
            ctx->r[2] = TM_ERR_NO_MEMORY;
            return;
        }
    }
    p.name = tm_name(ctx, ctx->r[4]);
    const int32_t id = next_uid();
    g_msgpipes[id] = std::move(p);
    ctx->r[2] = static_cast<uint32_t>(id);
}

constexpr uint32_t TM_MPP_WAIT_ASAP = 1u; // return as soon as any data moved
constexpr uint32_t TM_MPP_ATTR_RECEIVE_PRIORITY = 0x1000u;

/// Bytes the current call has moved so far.
uint32_t& pipe_progress(int32_t thread) {
    static uint32_t single_threaded = 0;
    GuestTask* task = guest_task(thread);
    return task ? task->progress : single_threaded;
}

struct PipeCall {
    uint32_t buffer = 0;
    uint32_t size = 0;
    uint32_t mode = 0;
    uint32_t result = 0;
};
PipeCall pipe_call(const std::array<uint32_t, 32>& r) { return {r[5], r[6], r[7], r[8]}; }

void msgpipe_send_try(CpuContext* ctx);
void msgpipe_receive_try(CpuContext* ctx);

/// One side of a transfer: a waiting thread, or the caller.
struct PipeEnd {
    PipeCall call;
    uint32_t* progress = nullptr;
    bool calls = false; ///< takes or gives all it can, also with "as soon as possible", before it thinks about waiting
    uint32_t left() const { return call.size - *progress; }
    bool done() const { return left() == 0 || (!calls && call.mode == TM_MPP_WAIT_ASAP && *progress != 0); }
};

std::vector<PipeEnd> pipe_ends(CpuContext* ctx, bool senders, bool with_caller) {
    std::vector<PipeEnd> ends;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    const auto attempt = senders ? &msgpipe_send_try : &msgpipe_receive_try;
    bool placed = !with_caller;
    const PipeEnd caller{pipe_call(ctx->r), &pipe_progress(g_current_thread), true};
    if (g_guest_running) {
        const bool by_priority = msgpipe_has_priority_order(id, attempt);
        for (const int32_t uid : waiters_of(TM_WAIT_MPP, id, attempt)) {
            if (!placed && by_priority && g_threads.at(uid).priority > current_thread().priority) {
                ends.push_back(caller);
                placed = true;
            }
            GuestTask& task = *guest_task(uid);
            const PipeEnd end{pipe_call(task.args), &task.progress};
            if (!end.done()) ends.push_back(end);
        }
    }
    if (!placed) ends.push_back(caller);
    return ends;
}

/// Moves as much data as possible: from the buffer to the receivers, then from the
/// senders to the receivers, then from the senders to the buffer. The queues are strict.
void pump_pipe(CpuContext* ctx, MsgPipeState& pipe, std::vector<PipeEnd>& senders, std::vector<PipeEnd>& receivers) {
    auto sender = senders.begin();
    auto receiver = receivers.begin();
    for (;;) {
        while (sender != senders.end() && sender->done()) ++sender;
        while (receiver != receivers.end() && receiver->done()) ++receiver;
        if (receiver != receivers.end() && !pipe.data.empty()) {
            const uint32_t count = std::min(receiver->left(), static_cast<uint32_t>(pipe.data.size()));
            ctx->mem->write_block(receiver->call.buffer + *receiver->progress, pipe.data.data(), count);
            pipe.data.erase(pipe.data.begin(), pipe.data.begin() + static_cast<std::ptrdiff_t>(count));
            *receiver->progress += count;
            continue;
        }
        if (sender == senders.end()) return;
        const uint32_t from = sender->call.buffer + *sender->progress;
        if (receiver != receivers.end()) {
            const uint32_t count = std::min(receiver->left(), sender->left());
            std::vector<uint8_t> bytes(count);
            ctx->mem->read_block(from, bytes.data(), count);
            ctx->mem->write_block(receiver->call.buffer + *receiver->progress, bytes.data(), count);
            *receiver->progress += count;
            *sender->progress += count;
            continue;
        }
        const uint32_t used = static_cast<uint32_t>(pipe.data.size());
        const uint32_t room = pipe.buf_size - used;
        if (room == 0 || (sender->call.mode != TM_MPP_WAIT_ASAP && room < sender->left())) return;
        const uint32_t count = std::min(room, sender->left());
        pipe.data.resize(used + count);
        ctx->mem->read_block(from, pipe.data.data() + used, count);
        *sender->progress += count;
    }
}

void pipe_transfer(CpuContext* ctx, bool sending, bool may_wait) {
    const PipeCall own = pipe_call(ctx->r);
    if (own.size & 0x80000000u) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    if (own.size != 0 && !tm_readable(ctx, own.buffer, 1)) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    if (own.mode > TM_MPP_WAIT_ASAP) {
        ctx->r[2] = TM_ERR_ILLEGAL_WAIT_MODE;
        return;
    }
    MsgPipeState* pipe = find_object(ctx, g_msgpipes, TM_ERR_UNKNOWN_MPPID);
    if (!pipe) return;
    if (pipe->buf_size != 0 && own.size > pipe->buf_size) {
        ctx->r[2] = TM_ERR_ILLEGAL_SIZE;
        return;
    }
    uint32_t& progress = pipe_progress(g_current_thread);
    if (progress < own.size && !g_completing_waits) {
        // A call that cannot wait must not leave a part of its data behind.
        auto senders = pipe_ends(ctx, true, sending && may_wait);
        auto receivers = pipe_ends(ctx, false, !sending && may_wait);
        if (!may_wait && (sending ? senders : receivers).empty()) {
            const auto total = [](const std::vector<PipeEnd>& ends) {
                return std::accumulate(ends.begin(), ends.end(), uint64_t{0},
                                       [](uint64_t sum, const PipeEnd& end) { return sum + end.left(); });
            };
            const uint32_t used = static_cast<uint32_t>(pipe->data.size());
            const uint64_t available = sending ? total(receivers) + pipe->buf_size - used : total(senders) + used;
            if (available >= own.size || (own.mode == TM_MPP_WAIT_ASAP && available != 0)) {
                (sending ? senders : receivers).push_back({own, &progress, true});
            }
        }
        pump_pipe(ctx, *pipe, senders, receivers);
    }
    if (progress == own.size || (own.mode == TM_MPP_WAIT_ASAP && progress != 0)) {
        if (own.result != 0) tm_put(ctx, own.result, 0, progress);
        ctx->r[2] = TM_OK;
        return;
    }
    ctx->r[2] = TM_WOULD_BLOCK;
}

void msgpipe_send_try(CpuContext* ctx) {
    pipe_transfer(ctx, true, g_guest_running);
    if (!g_guest_running && ctx->r[2] == TM_WOULD_BLOCK) ctx->r[2] = TM_ERR_MPP_FULL;
}
void msgpipe_receive_try(CpuContext* ctx) {
    pipe_transfer(ctx, false, g_guest_running);
    if (!g_guest_running && ctx->r[2] == TM_WOULD_BLOCK) {
        if (ctx->r[8] != 0) tm_put(ctx, ctx->r[8], 0, 0u);
        ctx->r[2] = TM_OK;
    }
}

void pipe_wait(CpuContext* ctx, void (*attempt)(CpuContext*), bool callbacks) {
    if (ctx->r[6] & 0x80000000u) { // checked even where waiting is not allowed
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    const uint32_t result = ctx->r[8];
    const int32_t self = g_current_thread;
    pipe_progress(self) = 0;
    guest_wait(ctx, attempt, 9, TM_WAIT_MPP, callbacks);
    const uint32_t code = ctx->r[2];
    const bool interrupted = code == TM_ERR_WAIT_TIMEOUT || code == TM_ERR_WAIT_CANCEL ||
                             code == TM_ERR_RELEASE_WAIT || code == TM_ERR_WAIT_DELETE;
    if (interrupted && result != 0) tm_put(ctx, result, 0, pipe_progress(self));
    if (code == TM_OK) guest_wake();
}

void pipe_try(CpuContext* ctx, bool sending) {
    pipe_progress(g_current_thread) = 0;
    pipe_transfer(ctx, sending, false);
    if (ctx->r[2] == TM_WOULD_BLOCK) {
        const auto pipe = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
        if (pipe != g_msgpipes.end() && pipe->second.buf_size == 0 && ctx->r[7] == TM_MPP_WAIT_ASAP && ctx->r[8] != 0) {
            tm_put(ctx, ctx->r[8], 0, 0u);
        }
        ctx->r[2] = sending ? TM_ERR_MPP_FULL : TM_ERR_MPP_EMPTY;
    }
    if (ctx->r[2] == TM_OK) guest_wake();
}

void sceKernelSendMsgPipe(CpuContext* ctx) { pipe_wait(ctx, &msgpipe_send_try, false); }
void sceKernelSendMsgPipeCB(CpuContext* ctx) { pipe_wait(ctx, &msgpipe_send_try, true); }
void sceKernelTrySendMsgPipe(CpuContext* ctx) { pipe_try(ctx, true); }
void sceKernelReceiveMsgPipe(CpuContext* ctx) { pipe_wait(ctx, &msgpipe_receive_try, false); }
void sceKernelReceiveMsgPipeCB(CpuContext* ctx) { pipe_wait(ctx, &msgpipe_receive_try, true); }
void sceKernelTryReceiveMsgPipe(CpuContext* ctx) { pipe_try(ctx, false); }

bool msgpipe_has_priority_order(int32_t id, void (*attempt)(CpuContext*)) {
    const auto it = g_msgpipes.find(id);
    const uint32_t flag = attempt == &msgpipe_send_try ? TM_ATTR_PRIORITY : TM_MPP_ATTR_RECEIVE_PRIORITY;
    return it != g_msgpipes.end() && (it->second.attr & flag) != 0u;
}

void sceKernelDeleteMsgPipe(CpuContext* ctx) {
    MsgPipeState* pipe = find_object(ctx, g_msgpipes, TM_ERR_UNKNOWN_MPPID);
    if (!pipe) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_MPP, id, TM_ERR_WAIT_DELETE);
    if (pipe->memory != 0) sysmem::release(pipe->memory);
    g_msgpipes.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelMsgPipe(CpuContext* ctx) {
    MsgPipeState* pipe = find_object(ctx, g_msgpipes, TM_ERR_UNKNOWN_MPPID);
    if (!pipe) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    pipe->data.clear();
    put_waiter_count(ctx, ctx->r[5], release_waiters(TM_WAIT_MPP, id, TM_ERR_WAIT_CANCEL, &msgpipe_send_try));
    put_waiter_count(ctx, ctx->r[6], release_waiters(TM_WAIT_MPP, id, TM_ERR_WAIT_CANCEL, &msgpipe_receive_try));
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferMsgPipeStatus(CpuContext* ctx) {
    const MsgPipeState* pipe = find_object(ctx, g_msgpipes, TM_ERR_UNKNOWN_MPPID);
    if (!pipe) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    StatusWriter(56).name(4, pipe->name).put(36, pipe->attr).put(40, pipe->buf_size)
        .put(44, pipe->buf_size - static_cast<uint32_t>(pipe->data.size()))
        .put(48, count_waiters(TM_WAIT_MPP, id, &msgpipe_send_try))
        .put(52, count_waiters(TM_WAIT_MPP, id, &msgpipe_receive_try))
        .finish(ctx, ctx->r[5]);
}

void sceKernelLibcTime(CpuContext* ctx) {
    const auto secs = static_cast<uint32_t>(host_date_us() / 1000000u);
    ctx->r[2] = secs;
    if (!ctx->mem || ctx->r[4] == 0u) return;
    try {
        ctx->mem->write_u32(ctx->r[4], secs);
    } catch (const MemoryAccessError&) {
        ctx->r[2] = 0; // as recorded on a PSP
    }
}

void sceKernelLibcClock(CpuContext* ctx) { sceKernelGetSystemTimeLow(ctx); }

// ---------------------------------------------------------------------------
// Fixed-size pools (FPL)
// ---------------------------------------------------------------------------
/// Creates the blocks of a pool from the arguments that FPLs and thread-local pools
/// share: partition $a1, attributes $a2, block size $a3, count $t0, options $t1.
std::optional<BlockPool> create_block_pool(CpuContext* ctx) {
    const uint32_t attr = ctx->r[6], size = ctx->r[7], count = ctx->r[8], options = ctx->r[9];
    uint32_t alignment = 4;
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_NO_MEMORY;
        return std::nullopt;
    }
    if (!check_pool_partition(ctx)) return std::nullopt;
    if ((attr & ~0x41FFu) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return std::nullopt;
    }
    if (options != 0 && tm_u32(ctx, options) >= 8u) {
        const uint32_t wanted = tm_u32(ctx, options + 4);
        if ((wanted & (wanted - 1u)) != 0u) {
            ctx->r[2] = TM_ERR_ILLEGAL_ARGUMENT;
            return std::nullopt;
        }
        alignment = std::max(alignment, wanted);
    }
    const uint64_t stride = (static_cast<uint64_t>(size) + alignment - 1u) / alignment * alignment;
    if (size == 0 || count == 0 || stride > UINT32_MAX || stride * count > UINT32_MAX) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMSIZE;
        return std::nullopt;
    }
    BlockPool pool;
    pool.stride = static_cast<uint32_t>(stride);
    const bool high = (attr & TM_ATTR_HIGH_MEMORY) != 0u;
    pool.base = sysmem::allocate(ctx->r[5], high ? sysmem::Placement::HighAligned : sysmem::Placement::LowAligned,
                                 static_cast<uint32_t>(stride * count), alignment);
    if (pool.base == 0) {
        ctx->r[2] = TM_ERR_NO_MEMORY;
        return std::nullopt;
    }
    pool.used.assign(count, false);
    return pool;
}

/// The PSP's menu shifts its modules by 0x100, 0x200, 0x300 or 0x400 bytes, which it takes from the clock. Always the
/// same amount, one that it could have chosen, lets them find the code that was recompiled for their addresses.
void settle_random_padding(CpuContext* ctx) {
    const std::string name = tm_name(ctx, ctx->r[4]);
    if (name == "SceVshRandomTopPadding") ctx->r[7] = 0x300u;
    if (name == "SceVshRandomBottomPadding") ctx->r[7] = 0x200u;
}

void sceKernelCreateFpl(CpuContext* ctx) {
    ensure_tm();
    settle_random_padding(ctx);
    const auto pool = create_block_pool(ctx);
    if (!pool) return;
    const int32_t id = next_uid();
    g_fpls[id] = FplState{tm_name(ctx, ctx->r[4]), ctx->r[6], ctx->r[7], *pool};
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteFpl(CpuContext* ctx) {
    FplState* fpl = find_object(ctx, g_fpls, TM_ERR_UNKNOWN_FPLID);
    if (!fpl) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_FPL, id, TM_ERR_WAIT_DELETE);
    sysmem::release(fpl->pool.base);
    g_fpls.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

bool fpl_take(CpuContext* ctx, FplState& fpl) {
    const auto block = fpl.pool.take();
    if (!block) return false;
    tm_put(ctx, ctx->r[5], 0, fpl.pool.address(*block));
    ctx->r[2] = TM_OK;
    return true;
}

void fpl_allocate_try(CpuContext* ctx) {
    FplState* fpl = find_object(ctx, g_fpls, TM_ERR_UNKNOWN_FPLID);
    if (fpl && !fpl_take(ctx, *fpl)) ctx->r[2] = would_block(TM_ERR_NO_MEMORY);
}

void sceKernelAllocateFpl(CpuContext* ctx) { guest_wait(ctx, &fpl_allocate_try, 6, TM_WAIT_FPL); }
void sceKernelAllocateFplCB(CpuContext* ctx) { guest_wait(ctx, &fpl_allocate_try, 6, TM_WAIT_FPL, true); }
void sceKernelTryAllocateFpl(CpuContext* ctx) {
    FplState* fpl = find_object(ctx, g_fpls, TM_ERR_UNKNOWN_FPLID);
    if (fpl && !fpl_take(ctx, *fpl)) ctx->r[2] = TM_ERR_NO_MEMORY;
}

/// Error for a pointer that belongs to no block of a pool.
uint32_t bad_block_error(CpuContext* ctx, uint32_t address) {
    return address == 0 || tm_readable(ctx, address, 1) ? TM_ERR_ILLEGAL_MEMBLOCK : TM_ERR_ACCESS;
}

void sceKernelFreeFpl(CpuContext* ctx) {
    const uint32_t address = ctx->r[5];
    if (address >= 0x80000000u) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    FplState* fpl = find_object(ctx, g_fpls, TM_ERR_UNKNOWN_FPLID);
    if (!fpl) return;
    BlockPool& pool = fpl->pool;
    const uint32_t offset = address - pool.base;
    const size_t block = offset / pool.stride;
    if (address < pool.base || block >= pool.used.size() || offset % pool.stride != 0u || !pool.used[block]) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMBLOCK;
        return;
    }
    pool.used[block] = false;
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelFpl(CpuContext* ctx) {
    if (!find_object(ctx, g_fpls, TM_ERR_UNKNOWN_FPLID)) return;
    put_waiter_count(ctx, ctx->r[5],
                     release_waiters(TM_WAIT_FPL, static_cast<int32_t>(ctx->r[4]), TM_ERR_WAIT_CANCEL));
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferFplStatus(CpuContext* ctx) {
    const FplState* fpl = find_object(ctx, g_fpls, TM_ERR_UNKNOWN_FPLID);
    if (!fpl) return;
    StatusWriter(56).name(4, fpl->name).put(36, fpl->attr).put(40, fpl->block_size)
        .put(44, static_cast<uint32_t>(fpl->pool.used.size()))
        .put(48, static_cast<uint32_t>(fpl->pool.free_count()))
        .put(52, count_waiters(TM_WAIT_FPL, static_cast<int32_t>(ctx->r[4])))
        .finish(ctx, ctx->r[5]);
}

// ---------------------------------------------------------------------------
// Thread-local storage pools. An id holds the pool's index (0-15) in bits 3-6, and
// sceKernelGetTlsAddr only looks at that.
// ---------------------------------------------------------------------------
constexpr uint32_t kMaxTlsPools = 16;

void sceKernelCreateTlspl(CpuContext* ctx) {
    ensure_tm();
    uint32_t index = 0;
    const auto taken = [&index](const auto& entry) { return entry.second.index == index; };
    while (std::any_of(g_tls_pools.begin(), g_tls_pools.end(), taken)) ++index;
    const auto pool = create_block_pool(ctx);
    if (!pool) return;
    if (index >= kMaxTlsPools) {
        sysmem::release(pool->base);
        ctx->r[2] = TM_ERR_TLS_FULL;
        return;
    }
    static uint32_t serial = 0x1000;
    const int32_t id = static_cast<int32_t>((++serial << 7) | (index << 3) | 1u);
    g_tls_pools[id] = TlsPoolState{tm_name(ctx, ctx->r[4]), ctx->r[6], index, ctx->r[7], *pool, {}};
    ctx->r[2] = static_cast<uint32_t>(id);
}

void clear_tls_block(CpuContext* ctx, const TlsPoolState& tls, size_t block) {
    std::memset(ctx->mem->host_ptr(tls.pool.address(block), tls.block_size), 0, tls.block_size);
}

/// The calling thread's block, taking a new one if needed. Returns 0 when none is free.
uint32_t tls_address(CpuContext* ctx, TlsPoolState& tls) {
    if (const auto it = tls.owners.find(g_current_thread); it != tls.owners.end()) {
        return tls.pool.address(it->second);
    }
    const auto block = tls.pool.take();
    if (!block) return 0u;
    tls.owners[g_current_thread] = *block;
    clear_tls_block(ctx, tls, *block);
    return tls.pool.address(*block);
}

void tls_allocate_try(CpuContext* ctx) {
    if ((ctx->r[5] | ctx->r[6]) & 0x80000000u) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    TlsPoolState* tls = find_object(ctx, g_tls_pools, TM_ERR_UNKNOWN_TLSID);
    if (!tls) return;
    const uint32_t address = tls_address(ctx, *tls);
    if (address == 0) {
        ctx->r[2] = would_block(TM_ERR_NO_MEMORY);
        return;
    }
    tm_put(ctx, ctx->r[5], 0, address);
    ctx->r[2] = TM_OK;
}

void sceKernelAllocateTlspl(CpuContext* ctx) { guest_wait(ctx, &tls_allocate_try, 6, TM_WAIT_TLS); }

void tls_get_address_try(CpuContext* ctx) {
    TlsPoolState* tls = find_object(ctx, g_tls_pools, 0u);
    if (!tls) return;
    const uint32_t address = tls_address(ctx, *tls);
    ctx->r[2] = address != 0 ? address : would_block(0u);
}

void sceKernelGetTlsAddr(CpuContext* ctx) {
    ensure_tm();
    const uint32_t index = (ctx->r[4] >> 3) & (kMaxTlsPools - 1u);
    const auto it = std::find_if(g_tls_pools.begin(), g_tls_pools.end(),
                                 [index](const auto& entry) { return entry.second.index == index; });
    if (it == g_tls_pools.end()) {
        ctx->r[2] = 0u;
        return;
    }
    ctx->r[4] = static_cast<uint32_t>(it->first);
    guest_wait(ctx, &tls_get_address_try, 0, TM_WAIT_TLS);
    if (ctx->r[2] & 0x80000000u) ctx->r[2] = 0u;
}

void release_tls_block(CpuContext* ctx, TlsPoolState& tls, int32_t thread) {
    const auto it = tls.owners.find(thread);
    if (it == tls.owners.end()) return;
    clear_tls_block(ctx, tls, it->second);
    tls.pool.used[it->second] = false;
    tls.owners.erase(it);
}

void sceKernelFreeTlspl(CpuContext* ctx) {
    TlsPoolState* tls = find_object(ctx, g_tls_pools, TM_ERR_UNKNOWN_TLSID);
    if (!tls) return;
    release_tls_block(ctx, *tls, g_current_thread);
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelDeleteTlspl(CpuContext* ctx) {
    TlsPoolState* tls = find_object(ctx, g_tls_pools, TM_ERR_UNKNOWN_TLSID);
    if (!tls) return;
    const auto other = [](const auto& entry) { return entry.first != g_current_thread; };
    if (std::any_of(tls->owners.begin(), tls->owners.end(), other)) {
        ctx->r[2] = TM_ERR_TLS_BUSY;
        return;
    }
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_TLS, id, TM_ERR_WAIT_DELETE);
    sysmem::release(tls->pool.base);
    g_tls_pools.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

/// Gives up what the kernel keeps for a thread that ends.
void release_thread_objects(int32_t uid) {
    for (auto& [id, mutex] : g_mutexes) {
        if (mutex.count != 0 && mutex.owner == uid) mutex.count = mutex.owner = 0;
    }
    CpuContext* ctx = g_guest_running ? guest_tasks().at(g_root_thread)->ctx : nullptr;
    for (auto& [id, tls] : g_tls_pools) {
        if (ctx) release_tls_block(ctx, tls, uid);
    }
}

void sceKernelReferTlsplStatus(CpuContext* ctx) {
    const TlsPoolState* tls = find_object(ctx, g_tls_pools, TM_ERR_UNKNOWN_TLSID);
    if (!tls) return;
    StatusWriter(60).name(4, tls->name).put(36, tls->attr).put(40, tls->index).put(44, tls->block_size)
        .put(48, static_cast<uint32_t>(tls->pool.used.size()))
        .put(52, static_cast<uint32_t>(tls->pool.free_count()))
        .put(56, count_waiters(TM_WAIT_TLS, static_cast<int32_t>(ctx->r[4])))
        .finish(ctx, ctx->r[5]);
}

// ---------------------------------------------------------------------------
// Variable-size pools (VPL)
// ---------------------------------------------------------------------------
constexpr uint32_t TM_VPL_ATTR_PASS = 0x200u; // smaller requests may overtake waiting ones

void sceKernelCreateVpl(CpuContext* ctx) {
    ensure_tm();
    const uint32_t attr = ctx->r[6];
    uint32_t size = ctx->r[7];
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    if (!check_pool_partition(ctx)) return;
    if ((attr & ~0x43FFu) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    if (size == 0) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMSIZE;
        return;
    }
    if (size <= 0x30u) size = 0x1000u;
    const uint64_t rounded = (static_cast<uint64_t>(size) + 7u) & ~7ull;
    const uint32_t base = rounded >= 0x80000000ull ? 0u : allocate_pool(ctx, attr, static_cast<uint32_t>(rounded));
    if (base == 0) {
        ctx->r[2] = TM_ERR_NO_MEMORY;
        return;
    }
    VplState v;
    v.name = tm_name(ctx, ctx->r[4]);
    v.attr = attr;
    v.base = base;
    v.pool_size = static_cast<uint32_t>(rounded) - 0x20u;
    v.heap = VplHeap(ctx->mem, base, v.pool_size);
    const int32_t id = next_uid();
    g_vpls[id] = std::move(v);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteVpl(CpuContext* ctx) {
    VplState* vpl = find_object(ctx, g_vpls, TM_ERR_UNKNOWN_VPLID);
    if (!vpl) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_VPL, id, TM_ERR_WAIT_DELETE);
    sysmem::release(vpl->base);
    g_vpls.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

/// Returns false when the caller has to wait for memory.
bool vpl_take(CpuContext* ctx, VplState& vpl, bool may_wait) {
    const uint32_t size = ctx->r[5];
    if (size == 0 || size > vpl.pool_size) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMSIZE;
        return true;
    }
    const bool behind = may_wait && !(vpl.attr & TM_VPL_ATTR_PASS) &&
                        has_waiters_ahead(TM_WAIT_VPL, static_cast<int32_t>(ctx->r[4]));
    const uint32_t address = behind ? 0u : vpl.heap.allocate(size);
    if (address == 0) return false;
    if (ctx->r[6] != 0) tm_put(ctx, ctx->r[6], 0, address);
    ctx->r[2] = TM_OK;
    return true;
}

void vpl_allocate_try(CpuContext* ctx) {
    VplState* vpl = find_object(ctx, g_vpls, TM_ERR_UNKNOWN_VPLID);
    if (vpl && !vpl_take(ctx, *vpl, true)) ctx->r[2] = would_block(TM_ERR_NO_MEMORY);
}

void sceKernelAllocateVpl(CpuContext* ctx) { guest_wait(ctx, &vpl_allocate_try, 7, TM_WAIT_VPL); }
void sceKernelAllocateVplCB(CpuContext* ctx) {
    // Callbacks do not run when the pool can never satisfy the request.
    const auto vpl = g_vpls.find(static_cast<int32_t>(ctx->r[4]));
    const bool possible = vpl == g_vpls.end() || (ctx->r[5] != 0 && ctx->r[5] <= vpl->second.pool_size);
    if (possible || wait_context_error()) guest_wait(ctx, &vpl_allocate_try, 7, TM_WAIT_VPL, true);
    else ctx->r[2] = TM_ERR_ILLEGAL_MEMSIZE;
}
void sceKernelTryAllocateVpl(CpuContext* ctx) {
    VplState* vpl = find_object(ctx, g_vpls, TM_ERR_UNKNOWN_VPLID);
    if (vpl && !vpl_take(ctx, *vpl, false)) ctx->r[2] = TM_ERR_NO_MEMORY;
}

void sceKernelFreeVpl(CpuContext* ctx) {
    if (bad_block_error(ctx, ctx->r[5]) == TM_ERR_ACCESS) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    VplState* vpl = find_object(ctx, g_vpls, TM_ERR_UNKNOWN_VPLID);
    if (!vpl) return;
    if (!vpl->heap.release(ctx->r[5])) {
        ctx->r[2] = TM_ERR_ILLEGAL_MEMBLOCK;
        return;
    }
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelCancelVpl(CpuContext* ctx) {
    if (!find_object(ctx, g_vpls, TM_ERR_UNKNOWN_VPLID)) return;
    put_waiter_count(ctx, ctx->r[5],
                     release_waiters(TM_WAIT_VPL, static_cast<int32_t>(ctx->r[4]), TM_ERR_WAIT_CANCEL));
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferVplStatus(CpuContext* ctx) {
    const VplState* vpl = find_object(ctx, g_vpls, TM_ERR_UNKNOWN_VPLID);
    if (!vpl) return;
    StatusWriter(52).name(4, vpl->name).put(36, vpl->attr).put(40, vpl->pool_size)
        .put(44, vpl->heap.free_bytes())
        .put(48, count_waiters(TM_WAIT_VPL, static_cast<int32_t>(ctx->r[4])))
        .finish(ctx, ctx->r[5]);
}

// ---------------------------------------------------------------------------
// Mailboxes (Mbx)
// ---------------------------------------------------------------------------
constexpr uint32_t TM_MBX_ATTR_MESSAGE_PRIORITY = 0x400u;

void sceKernelCreateMbx(CpuContext* ctx) {
    ensure_tm();
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    if ((ctx->r[5] & ~(0x1FFu | TM_MBX_ATTR_MESSAGE_PRIORITY)) != 0u) {
        ctx->r[2] = TM_ERR_ILLEGAL_ATTR;
        return;
    }
    const int32_t id = next_uid();
    g_mbxs[id] = MbxState{tm_name(ctx, ctx->r[4]), ctx->r[5]};
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteMbx(CpuContext* ctx) {
    if (!find_object(ctx, g_mbxs, TM_ERR_UNKNOWN_MBXID)) return;
    const int32_t id = static_cast<int32_t>(ctx->r[4]);
    release_waiters(TM_WAIT_MBX, id, TM_ERR_WAIT_DELETE);
    g_mbxs.erase(id);
    ctx->r[2] = TM_OK;
    guest_wake();
}

/// Message priority: a byte after the link. Lower values come first.
uint8_t message_priority(CpuContext* ctx, uint32_t message) {
    return static_cast<uint8_t>(tm_u32(ctx, message + 4));
}

void sceKernelSendMbx(CpuContext* ctx) {
    MbxState* mbx = find_object(ctx, g_mbxs, TM_ERR_UNKNOWN_MBXID);
    if (!mbx) return;
    const uint32_t message = ctx->r[5];
    if (!tm_readable(ctx, message, 8)) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    // A waiting thread gets the message directly.
    if (const auto waiting = waiters_of(TM_WAIT_MBX, static_cast<int32_t>(ctx->r[4])); !waiting.empty()) {
        GuestTask& task = *guest_task(waiting.front());
        tm_put(ctx, task.args[5], 0, message);
        task.ctx->r = task.args;
        task.ctx->r[2] = TM_OK;
        make_ready(waiting.front(), task);
        ctx->r[2] = TM_OK;
        guest_wake();
        return;
    }
    if (mbx->count == 0) {
        tm_put(ctx, message, 0, message);
        mbx->last = message;
    } else {
        const uint32_t first = tm_u32(ctx, mbx->last);
        if (message == first || !tm_readable(ctx, first, 8)) {
            ctx->r[2] = message == first ? TM_ERR_MBX_CORRUPT : TM_ERR_ACCESS;
            return;
        }
        uint32_t before = mbx->last;
        bool at_end = true;
        if (mbx->attr & TM_MBX_ATTR_MESSAGE_PRIORITY) {
            const uint8_t priority = message_priority(ctx, message);
            for (uint32_t i = 0; i < mbx->count; ++i) {
                const uint32_t next = tm_u32(ctx, before);
                if (priority < message_priority(ctx, next)) {
                    at_end = false;
                    break;
                }
                before = next;
            }
        }
        tm_put(ctx, message, 0, tm_u32(ctx, before));
        tm_put(ctx, before, 0, message);
        if (at_end) mbx->last = message;
    }
    ++mbx->count;
    ctx->r[2] = TM_OK;
}

uint32_t first_message(CpuContext* ctx, const MbxState& mbx) {
    return mbx.last ? tm_u32(ctx, mbx.last) : 0u;
}

/// Takes the first message off the list. The list is in memory the program can change, so
/// it is checked. Returns false when the mailbox is empty.
bool mbx_take(CpuContext* ctx, MbxState& mbx) {
    if (mbx.count == 0) return false;
    const uint32_t message = first_message(ctx, mbx);
    if (!tm_readable(ctx, message, 8)) {
        ctx->r[2] = TM_ERR_ACCESS;
        return true;
    }
    if (message == mbx.last && mbx.count != 1) {
        ctx->r[2] = TM_ERR_MBX_CORRUPT;
        return true;
    }
    if (message == mbx.last) mbx.last = 0;
    else tm_put(ctx, mbx.last, 0, tm_u32(ctx, message));
    --mbx.count;
    tm_put(ctx, ctx->r[5], 0, message);
    ctx->r[2] = TM_OK;
    return true;
}

void mbx_receive_try(CpuContext* ctx) {
    MbxState* mbx = find_object(ctx, g_mbxs, TM_ERR_UNKNOWN_MBXID);
    if (mbx && !mbx_take(ctx, *mbx)) ctx->r[2] = would_block(TM_ERR_MBX_NOMSG);
}

void sceKernelReceiveMbx(CpuContext* ctx) { guest_wait(ctx, &mbx_receive_try, 6, TM_WAIT_MBX); }
void sceKernelReceiveMbxCB(CpuContext* ctx) { guest_wait(ctx, &mbx_receive_try, 6, TM_WAIT_MBX, true); }
void sceKernelPollMbx(CpuContext* ctx) {
    MbxState* mbx = find_object(ctx, g_mbxs, TM_ERR_UNKNOWN_MBXID);
    if (mbx && !mbx_take(ctx, *mbx)) ctx->r[2] = TM_ERR_MBX_NOMSG;
}

void sceKernelCancelReceiveMbx(CpuContext* ctx) {
    if (!find_object(ctx, g_mbxs, TM_ERR_UNKNOWN_MBXID)) return;
    put_waiter_count(ctx, ctx->r[5],
                     release_waiters(TM_WAIT_MBX, static_cast<int32_t>(ctx->r[4]), TM_ERR_WAIT_CANCEL));
    ctx->r[2] = TM_OK;
    guest_wake();
}

void sceKernelReferMbxStatus(CpuContext* ctx) {
    const MbxState* mbx = find_object(ctx, g_mbxs, TM_ERR_UNKNOWN_MBXID);
    if (!mbx) return;
    StatusWriter(52).name(4, mbx->name).put(36, mbx->attr)
        .put(40, count_waiters(TM_WAIT_MBX, static_cast<int32_t>(ctx->r[4])))
        .put(44, mbx->count).put(48, first_message(ctx, *mbx))
        .finish(ctx, ctx->r[5]);
}

// ---------------------------------------------------------------------------
// Virtual timers, alarms and system clocks
// ---------------------------------------------------------------------------
uint64_t vtimer_elapsed(const VTimerState& t) {
    return t.active ? t.current + (tm_now_us() - t.base) : t.current;
}

void sceKernelCreateVTimer(CpuContext* ctx) {
    ensure_tm();
    if (in_interrupt(ctx)) return;
    if (ctx->r[4] == 0) {
        ctx->r[2] = TM_ERR_ERROR;
        return;
    }
    VTimerState t;
    t.name = tm_name(ctx, ctx->r[4]);
    const int32_t id = next_uid();
    g_vtimers[id] = std::move(t);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteVTimer(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    if (!find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID)) return;
    g_vtimers.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = TM_OK;
}

int32_t g_running_vtimer = 0; // the timer whose handler runs now

/// Lookup for the calls that refuse the timer whose handler is running. Outside of
/// handlers that also covers an id of zero.
VTimerState* find_vtimer(CpuContext* ctx) {
    const bool running = static_cast<int32_t>(ctx->r[4]) == g_running_vtimer;
    return find_object(ctx, g_vtimers, running ? TM_ERR_ILLEGAL_VTID : TM_ERR_UNKNOWN_VTID);
}

/// Start and stop return whether the timer was running.
void sceKernelStartVTimer(CpuContext* ctx) {
    VTimerState* t = find_vtimer(ctx);
    if (!t) return;
    ctx->r[2] = t->active ? 1u : 0u;
    if (t->active) return;
    t->base = tm_now_us();
    t->active = true;
    guest_wake();
}

void sceKernelStopVTimer(CpuContext* ctx) {
    VTimerState* t = find_vtimer(ctx);
    if (!t) return;
    ctx->r[2] = t->active ? 1u : 0u;
    t->current = vtimer_elapsed(*t);
    t->active = false;
    t->base = 0;
}

void sceKernelGetVTimerTime(CpuContext* ctx) {
    const VTimerState* t = find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID);
    if (!t) return;
    tm_write_clock(ctx, ctx->r[5], vtimer_elapsed(*t));
    ctx->r[2] = TM_OK;
}

void sceKernelGetVTimerTimeWide(CpuContext* ctx) {
    const VTimerState* t = find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID);
    tm_write_wide(ctx, t ? vtimer_elapsed(*t) : UINT64_MAX);
}

void sceKernelGetVTimerBase(CpuContext* ctx) {
    const VTimerState* t = find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID);
    if (!t) return;
    tm_write_clock(ctx, ctx->r[5], t->base);
    ctx->r[2] = TM_OK;
}

void sceKernelGetVTimerBaseWide(CpuContext* ctx) {
    const VTimerState* t = find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID);
    tm_write_wide(ctx, t ? t->base : UINT64_MAX);
}

/// Changes the time and returns the previous one.
uint64_t set_vtimer_time(VTimerState& t, uint64_t time) {
    const uint64_t previous = vtimer_elapsed(t);
    t.current = time;
    if (t.active) t.base = tm_now_us();
    return previous;
}

void sceKernelSetVTimerTime(CpuContext* ctx) {
    VTimerState* t = find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID);
    if (!t) return;
    tm_write_clock(ctx, ctx->r[5], set_vtimer_time(*t, tm_read_clock(ctx, ctx->r[5])));
    ctx->r[2] = TM_OK;
}

void sceKernelSetVTimerTimeWide(CpuContext* ctx) {
    VTimerState* t = g_interrupt_depth ? nullptr : find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID);
    const uint64_t time = static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32);
    tm_write_wide(ctx, t ? set_vtimer_time(*t, time) : UINT64_MAX);
}

void set_vtimer_handler(CpuContext* ctx, bool wide) {
    VTimerState* t = find_vtimer(ctx);
    if (!t) return;
    const uint32_t handler = ctx->r[wide ? 8 : 6];
    if (handler == 0) { // the schedule and the argument keep their values
        t->handler = 0;
        ctx->r[2] = TM_OK;
        return;
    }
    // 64-bit arguments start at an even register, so $a1 stays unused.
    t->schedule = wide ? static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32)
                       : tm_read_clock(ctx, ctx->r[5]);
    t->handler = handler;
    t->not_before = deadline_after(0, kInterruptDelay);
    t->common = ctx->r[wide ? 9 : 7];
    ctx->r[2] = TM_OK;
    guest_wake();
}
void sceKernelSetVTimerHandler(CpuContext* ctx) { set_vtimer_handler(ctx, false); }
void sceKernelSetVTimerHandlerWide(CpuContext* ctx) { set_vtimer_handler(ctx, true); }

void sceKernelCancelVTimerHandler(CpuContext* ctx) {
    VTimerState* t = static_cast<int32_t>(ctx->r[4]) == g_running_vtimer ? nullptr : find_vtimer(ctx);
    if (!t) {
        if (static_cast<int32_t>(ctx->r[4]) == g_running_vtimer) ctx->r[2] = TM_ERR_ILLEGAL_VTID;
        return;
    }
    t->handler = 0;
    ctx->r[2] = TM_OK;
}

void sceKernelReferVTimerStatus(CpuContext* ctx) {
    const VTimerState* t = find_object(ctx, g_vtimers, TM_ERR_UNKNOWN_VTID);
    if (!t) return;
    StatusWriter(72).name(4, t->name).put(36, t->active ? 1u : 0u).put_wide(40, t->base)
        .put_wide(48, vtimer_elapsed(*t)).put_wide(56, t->schedule).put(64, t->handler).put(68, t->common)
        .finish(ctx, ctx->r[5]);
}

/// Host time at which a timer's handler is due.
std::optional<uint64_t> vtimer_due(const VTimerState& t) {
    if (!t.active || t.handler == 0) return std::nullopt;
    const uint64_t start = t.base - t.current; // host time at which the timer read zero
    return std::max(t.schedule > UINT64_MAX - start ? UINT64_MAX : start + t.schedule, t.not_before);
}

/// Runs the handlers of expired timers. A handler gets pointers to its schedule and the
/// current time and returns the microseconds to the next call, or 0 to stop.
void run_due_vtimers(CpuContext* ctx) {
    std::vector<std::pair<uint64_t, int32_t>> due;
    const uint64_t now = tm_now_us();
    for (const auto& [id, t] : g_vtimers) {
        const auto time = vtimer_due(t);
        if (time && *time <= now) due.emplace_back(*time, id);
    }
    std::sort(due.begin(), due.end());
    for (const auto& [time, id] : due) {
        const auto it = g_vtimers.find(id);
        if (it == g_vtimers.end() || it->second.handler == 0) continue;
        const uint32_t values = ctx->r[29] - 0x20u;
        const uint32_t sp = ctx->r[29];
        tm_write_clock(ctx, values, it->second.schedule);
        tm_write_clock(ctx, values + 8, vtimer_elapsed(it->second));
        ctx->r[29] = values - 0x20u;
        g_running_vtimer = id;
        const uint32_t again = call_guest_interrupt(ctx, it->second.handler, static_cast<uint32_t>(id), values,
                                                    values + 8, it->second.common);
        g_running_vtimer = 0;
        ctx->r[29] = sp;
        complete_waits();
        const auto after = g_vtimers.find(id);
        if (after == g_vtimers.end()) continue;
        if (again == 0) after->second.handler = 0;
        else after->second.schedule += again;
        after->second.not_before = deadline_after(0, kInterruptDelay);
    }
}

void set_alarm_common(CpuContext* ctx, uint64_t delay_us) {
    ensure_tm();
    AlarmState a;
    a.handler = ctx->r[5];
    a.common = ctx->r[6];
    if (a.handler == 0) {
        ctx->r[2] = TM_ERR_ACCESS;
        return;
    }
    const uint64_t now = tm_now_us();
    a.schedule = now + delay_us; // overflows, as recorded, but such an alarm does not ring
    a.not_before = delay_us > UINT64_MAX / 2 - now ? UINT64_MAX / 2 : deadline_after(0, kInterruptDelay);
    const int32_t id = next_uid();
    g_alarms[id] = a;
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelSetAlarm(CpuContext* ctx) { set_alarm_common(ctx, ctx->r[4]); }

void sceKernelSetSysClockAlarm(CpuContext* ctx) {
    ensure_tm();
    const uint64_t delay = tm_read_clock(ctx, ctx->r[4]);
    set_alarm_common(ctx, delay);
}

// ---------------------------------------------------------------------------
// SysTimerForKernel: four timers of the hardware for drivers. What the functions do is documented by uOFW
// (systimer/systimer.c). A timer counts up 48 times per microsecond (JPCSP's MMIOHandlerTimer), or slower by a ratio,
// and starts again at zero when it reaches the cycle.
//   Handler: uOFW calls it with the timer's id, the count, the common argument and a fourth value that it passes on from
// the interrupt and marks as unknown. AnyPSP assumes 0 for that one. A result of -1 lets the timer go on, others stop it.
//   Count without a handler: uOFW and the PSPSDK (pspsystimer.h) only say that counting begins and that the counter has 22
// bits. AnyPSP assumes that it uses all of them; JPCSP stays at 0 as long as no cycle is set.
//   Count of a stopped timer: assumed to stay as it was.
// ---------------------------------------------------------------------------
constexpr uint32_t TM_ERR_NO_TIMER = 0x80020096u;
constexpr uint32_t TM_ERR_ILLEGAL_TIMER_ID = 0x80020097u;
constexpr uint32_t TM_ERR_ILLEGAL_PRESCALE = 0x80020099u;
constexpr uint32_t TM_ERR_TIMER_BUSY = 0x8002009Au;

struct SystemTimer {
    static constexpr uint32_t kLargestCount = 0x3FFFFFu;

    uint32_t id = 0; // 0 while nobody uses it
    uint32_t cycle = kLargestCount + 1u;
    std::optional<uint32_t> next_cycle; // from the next interrupt on
    uint32_t numerator = 1, denominator = 1;
    uint32_t handler = 0, common = 0;
    uint32_t total = 0; // ticks of the finished cycles that the handler has been told about
    bool running = false;
    uint64_t started = 0;
    int64_t counted = 0; // before that

    double ticks_per_us() const { return 48.0 * numerator / denominator; }
    int64_t ticks() const {
        return running ? counted + static_cast<int64_t>(static_cast<double>(tm_now_us() - started) * ticks_per_us()) : counted;
    }
    uint32_t count() const { return static_cast<uint32_t>(std::max<int64_t>(ticks(), 0) % cycle); }
    void set_count(int64_t value) {
        counted = value;
        started = tm_now_us();
    }
    void stop() {
        set_count(count());
        running = false;
    }
    std::optional<uint64_t> due() const {
        if (!running || handler == 0) return std::nullopt;
        return started + static_cast<uint64_t>(std::ceil(static_cast<double>(cycle - counted) / ticks_per_us()));
    }
};

constexpr uint32_t kFirstSystemTimer = 0x00352341u;
std::array<SystemTimer, 4> g_system_timers;
uint32_t g_next_system_timer = kFirstSystemTimer;

/// The timer with the id in $a0, or nullptr with the error in $v0.
SystemTimer* find_system_timer(CpuContext* ctx) {
    SystemTimer& timer = g_system_timers[ctx->r[4] & 3u];
    const bool found = timer.id != 0u && timer.id == ctx->r[4];
    ctx->r[2] = found ? TM_OK : TM_ERR_ILLEGAL_TIMER_ID;
    return found ? &timer : nullptr;
}

void sceSTimerAlloc(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    for (uint32_t i = 0; i < g_system_timers.size(); ++i) {
        if (g_system_timers[i].id != 0u) continue;
        g_system_timers[i] = {};
        ctx->r[2] = g_system_timers[i].id = ((g_next_system_timer << 2) | i) & 0x7FFFFFFFu;
        g_next_system_timer += 7u;
        return;
    }
    ctx->r[2] = TM_ERR_NO_TIMER;
}

void sceSTimerFree(CpuContext* ctx) {
    if (in_interrupt(ctx)) return;
    if (SystemTimer* const timer = find_system_timer(ctx)) *timer = {};
}

void sceSTimerStartCount(CpuContext* ctx) {
    SystemTimer* const timer = find_system_timer(ctx);
    if (!timer) return;
    if (timer->running) {
        ctx->r[2] = TM_ERR_TIMER_BUSY;
        return;
    }
    timer->started = tm_now_us();
    timer->running = true;
}

void sceSTimerStopCount(CpuContext* ctx) {
    if (SystemTimer* const timer = find_system_timer(ctx)) timer->stop();
}

void sceSTimerResetCount(CpuContext* ctx) {
    SystemTimer* const timer = find_system_timer(ctx);
    if (!timer) return;
    timer->set_count(0);
    timer->total = 0;
}

void sceSTimerGetCount(CpuContext* ctx) {
    if (const SystemTimer* const timer = find_system_timer(ctx)) ctx->mem->write_u32(ctx->r[5], timer->count());
}

// sceSTimerSetPrscl(timer, numerator, denominator): at most one tick for every twelve of the clock.
void sceSTimerSetPrscl(CpuContext* ctx) {
    SystemTimer* const timer = find_system_timer(ctx);
    if (!timer) return;
    const uint32_t numerator = ctx->r[5], denominator = ctx->r[6];
    if (numerator == 0u || denominator == 0u || denominator / numerator < 12u) {
        ctx->r[2] = TM_ERR_ILLEGAL_PRESCALE;
    } else if (timer->running) {
        ctx->r[2] = TM_ERR_TIMER_BUSY;
    } else {
        timer->numerator = numerator;
        timer->denominator = denominator;
    }
}

// sceSTimerSetHandler(timer, cycle, handler, common)
void sceSTimerSetHandler(CpuContext* ctx) {
    SystemTimer* const timer = find_system_timer(ctx);
    if (!timer) return;
    timer->handler = ctx->r[6];
    timer->common = timer->handler ? ctx->r[7] : 0u;
    if (timer->handler == 0u) {
        timer->total = 0;
        timer->stop();
        return;
    }
    const uint32_t cycle = std::min(ctx->r[5], SystemTimer::kLargestCount);
    timer->cycle = cycle ? cycle : SystemTimer::kLargestCount + 1u;
    timer->next_cycle.reset();
    timer->set_count(0);
}

// sceSTimerSetTMCY(timer, cycle): the cycle that has begun keeps its length.
void sceSTimerSetTMCY(CpuContext* ctx) {
    SystemTimer* const timer = find_system_timer(ctx);
    if (!timer) return;
    const uint32_t cycle = std::min(ctx->r[5] - 1u, SystemTimer::kLargestCount);
    const uint32_t length = cycle ? cycle : SystemTimer::kLargestCount + 1u;
    if (timer->due()) timer->next_cycle = length;
    else timer->cycle = length;
}

/// Calls the handlers of the timers that have finished a cycle. One that returns anything but -1 stops its timer.
void run_due_system_timers(CpuContext* ctx) {
    for (SystemTimer& timer : g_system_timers) {
        const auto due = timer.due();
        if (!due || *due > tm_now_us()) continue;
        const int64_t cycles = std::max<int64_t>(timer.ticks() / timer.cycle, 1);
        timer.total += static_cast<uint32_t>(cycles * timer.cycle);
        timer.counted -= cycles * timer.cycle;
        if (timer.next_cycle) timer.cycle = *timer.next_cycle;
        timer.next_cycle.reset();
        const uint32_t ticks = timer.total + static_cast<uint32_t>(std::max<int64_t>(timer.ticks(), 0));
        const uint32_t again = call_guest_interrupt(ctx, timer.handler, timer.id, ticks, timer.common);
        complete_waits();
        if (again != UINT32_MAX) timer.stop();
    }
}

std::optional<uint64_t> next_alarm_time() {
    std::optional<uint64_t> next;
    for (const SystemTimer& timer : g_system_timers) {
        const auto due = timer.due();
        if (due && (!next || *due < *next)) next = due;
    }
    for (const auto& [id, alarm] : g_alarms) {
        if (!next || alarm.due() < *next) next = alarm.due();
    }
    for (const auto& [id, timer] : g_vtimers) {
        const auto due = vtimer_due(timer);
        if (due && (!next || *due < *next)) next = due;
    }
    return next;
}

/// Runs expired alarm handlers. A handler returns the delay in microseconds until
/// its next call, or 0 to delete the alarm.
void run_due_alarms() {
    if (!g_guest_running || g_interrupt_depth) return;
    const bool system_timer = std::any_of(g_system_timers.begin(), g_system_timers.end(), [](const SystemTimer& t) { return t.running; });
    if (g_alarms.empty() && g_vtimers.empty() && !system_timer) return;
    CpuContext* ctx = interrupt_context();
    if (system_timer) run_due_system_timers(ctx);
    run_due_vtimers(ctx);
    const uint64_t now = tm_now_us();
    std::vector<int32_t> due;
    for (const auto& [id, alarm] : g_alarms) {
        if (alarm.due() <= now) due.push_back(id);
    }
    for (const int32_t id : due) {
        const auto it = g_alarms.find(id);
        if (it == g_alarms.end()) continue;
        const uint32_t again = call_guest_interrupt(ctx, it->second.handler, it->second.common);
        complete_waits();
        const auto after = g_alarms.find(id);
        if (after == g_alarms.end()) continue;
        if (again == 0) g_alarms.erase(after);
        else after->second.schedule += again;
        if (again) after->second.not_before = deadline_after(0, kInterruptDelay);
    }
}

void sceKernelCancelAlarm(CpuContext* ctx) {
    ensure_tm();
    auto it = g_alarms.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_alarms.end()) {
        ctx->r[2] = TM_ERR_UNKNOWN_ALMID;
        return;
    }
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
    StatusWriter(20).put_wide(4, a.schedule).put(12, a.handler).put(16, a.common).finish(ctx, ctx->r[5]);
}

/// Whoever does not ask for the seconds gets all microseconds that fit into 32 bits.
void put_seconds_and_rest(CpuContext* ctx, uint64_t us, uint32_t seconds, uint32_t rest) {
    tm_put(ctx, seconds, 0, static_cast<uint32_t>(us / 1000000ull));
    tm_put(ctx, rest, 0, static_cast<uint32_t>(seconds != 0u ? us % 1000000ull : us));
}

void sceKernelSysClock2USec(CpuContext* ctx) {
    ensure_tm();
    put_seconds_and_rest(ctx, tm_read_clock(ctx, ctx->r[4]), ctx->r[5], ctx->r[6]);
    ctx->r[2] = TM_OK;
}

void sceKernelSysClock2USecWide(CpuContext* ctx) {
    ensure_tm();
    const uint64_t us = static_cast<uint64_t>(ctx->r[4]) | (static_cast<uint64_t>(ctx->r[5]) << 32);
    put_seconds_and_rest(ctx, us, ctx->r[6], ctx->r[7]);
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
    const int32_t id = next_uid();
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

/// Like its sibling: no pointer on a PSP from a shop (pspautotests threads/threads/profiler).
void sceKernelReferThreadProfiler(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = 0u;
}

void sceKernelReferCallbackStatus(CpuContext* ctx) {
    const CallbackEntry* cb = find_object(ctx, g_callbacks, TM_ERR_UNKNOWN_CBID);
    if (!cb) return;
    StatusWriter(56).name(4, cb->name).put(36, static_cast<uint32_t>(cb->thread)).put(40, cb->func)
        .put(44, cb->arg).put(48, cb->notify_count).put(52, cb->notify_arg)
        .finish(ctx, ctx->r[5]);
}

void sceKernelGetCallbackNest(CpuContext* ctx) {
    ensure_tm();
    ctx->r[2] = 0u;
}

// Guest return trampolines. These remain safe stubs; see the verdict comments at their registration sites.
void tm_stub_ok(CpuContext* ctx) { ctx->r[2] = 0u; }
void tm_stub_id(CpuContext* ctx) { ctx->r[2] = 1u; }
void tm_stub_zero_wide(CpuContext* ctx) { ctx->r[2] = 0u; ctx->r[3] = 0u; }
void tm_stub_return_from_callback(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_return_from_change_stack(CpuContext* ctx) { tm_stub_ok(ctx); }
void tm_stub_return_from_timer(CpuContext* ctx) { tm_stub_ok(ctx); }

void sceKernelExitGameWithStatus(CpuContext* ctx) {
    g_guest_exit_status = static_cast<int32_t>(ctx->r[4]);
    ctx->halted = true;
    ctx->r[2] = 0u;
    guest_exit();
}

} // namespace

void sceKernelIcacheInvalidateAll(CpuContext* ctx) {
    if (ctx->dispatch_table && ctx->mem) ctx->dispatch_table->check_code(*ctx->mem);
    ctx->r[2] = 0;
}
void sceKernelIcacheInvalidateRange(CpuContext* ctx) {
    // uOFW (sysmem/utils.c): programs get an error for the kernel's addresses.
    if (((ctx->r[4] | ctx->r[5] | (ctx->r[4] + ctx->r[5])) & 0x80000000u) != 0u && !sysmem::called_from_kernel(ctx)) {
        ctx->r[2] = 0x800200D3u;
        return;
    }
    // Other old code cannot be in the cache any more either when as much as it holds goes through it. A game unpacks
    // 218 KB of code and only names the first 16 KB (https://github.com/hrydgard/ppsspp/pull/23053).
    constexpr uint32_t kCacheSize = 16u * 1024u;
    if (ctx->dispatch_table && ctx->mem) {
        if (ctx->r[5] >= kCacheSize) ctx->dispatch_table->check_code(*ctx->mem);
        else ctx->dispatch_table->check_code(*ctx->mem, ctx->r[4], ctx->r[5]);
    }
    ctx->r[2] = 0;
}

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

int32_t run_guest_main(CpuContext* ctx, uint32_t entry, const ProgramInfo& program) {
    if (g_guest_running) throw std::logic_error("run_guest_main is not reentrant");
    constexpr uint32_t kKernelModule = 0x1000u;
    sysmem::reset(program.image_end, ctx->mem);
    reset_power_idle_timer();
    sysmem::set_kernel_program((program.attributes & kKernelModule) != 0u);
    g_threads.clear();
    g_alarms.clear();
    g_vtimers.clear();
    g_system_timers = {};
    g_next_system_timer = kFirstSystemTimer;
    g_callbacks.clear();
    g_tls_pools.clear();
    g_root_stack_size = (program.start_stack + 0xFFu) & ~0xFFu;
    ensure_tm();
    ThreadState& root_thread = g_threads.at(g_root_thread);
    root_thread.priority = root_thread.init_priority = static_cast<int32_t>(program.start_priority);
    g_dispatch_disabled = g_interrupt_depth = 0;
    g_compiled_sdk_version = 0;
    g_reschedule = false;
    g_completing_waits = false;
    g_guest_exiting = g_guest_stalled = false;
    g_guest_exit_status = 0;
    g_guest_failure = nullptr;
    reset_ge();
    reset_atrac();
    reset_audiocodec();
    reset_modules(ctx, entry, program);
    sysmem::allocate(sysmem::kUserPartition, sysmem::Placement::Address, g_root_stack_size, root_stack());
    sysmem::allocate(kInterruptPartition, sysmem::Placement::High, kInterruptStackSize);
    // Like every stack it starts filled. Later stacks are placed here and show what is below.
    if (ctx->mem && ctx->r[29] > root_stack() && ctx->r[29] < sysmem::user_end()) {
        const uint32_t size = ctx->r[29] - root_stack();
        std::memset(ctx->mem->host_ptr(root_stack(), size), 0xff, size);
    }
    enable_cpu_interrupts();
    reset_sub_interrupts();
    set_poll_handler(&guest_poll);
    g_guest_running = true;

    auto root = std::make_unique<GuestTask>();
    root->ctx = ctx;
    root->fiber = Fiber::adopt_current();
    root->stacks.set_top(ctx->r[29]);
    set_guest_stacks_finder([](const CpuContext* running) -> GuestStacks* {
        GuestTask* const task = guest_task(g_current_thread);
        return task && task->ctx == running ? &task->stacks : nullptr;
    });
    GuestTask& root_task = *root;
    guest_tasks().clear();
    guest_tasks()[g_root_thread] = std::move(root);
    const auto stop = [] {
        dead_tasks().clear();
        guest_tasks().clear();
        g_guest_running = false;
        g_current_thread = g_root_thread;
        sysmem::reset(sysmem::kUserStart);
    };
    try {
        try {
            start_menu_modules(ctx, program);
            anypsp::dispatch(ctx, entry);
        } catch (const GuestThreadExit&) {
        }
        // module_start returned; the program lives on in the threads it started.
        root_task.done = true;
        sysmem::release(root_stack());
        g_threads.at(g_root_thread).status = TM_THREAD_STOPPED;
        complete_waits();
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

bool guest_runtime_active() { return g_guest_running; }
void guest_end_program() { guest_exit(); }
bool guest_in_interrupt() { return g_interrupt_depth != 0; }
uint32_t guest_wait_error() { return wait_context_error(); }
void guest_reschedule() { guest_wake(); }

uint32_t& guest_last_vblank() { return current_thread().last_vblank; }

bool guest_wait_vblanks(CpuContext* ctx, uint32_t count, bool callbacks) {
    if (!g_guest_running) return false;
    const auto args = ctx->r;
    ctx->r[4] = get_display_state().vblank_count + count;
    guest_wait(ctx, &wait_vblank_try, 0, TM_WAIT_DELAY, callbacks);
    const uint32_t result = ctx->r[2];
    if (result == TM_OK) {
        guest_last_vblank() = get_display_state().vblank_count;
        host_sleep_until_us(tm_now_us() + 12u); // measured together with the switch of threads
    }
    ctx->r = args;
    ctx->r[2] = result;
    return true;
}

void guest_wait_until(CpuContext* ctx, uint64_t time_us) {
    if (!g_guest_running || wait_context_error() != 0) return;
    const auto args = ctx->r;
    block_guest_thread(ctx, nullptr, time_us, TM_WAIT_DELAY, 0, false);
    ctx->r = args;
}

void guest_wait_for(CpuContext* ctx, void (*attempt)(CpuContext*)) {
    guest_wait(ctx, attempt, 0, TM_WAIT_SEMA); // no semaphore has such an id
}

/// Timers and waiting threads get their turn in the middle of a loop.
void guest_poll(CpuContext* ctx) {
    if (!g_guest_running || interrupts_blocked()) return;
    const auto registers = ctx->r;
    guest_wake();
    ctx->r = registers;
}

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

uint32_t call_guest_interrupt(CpuContext* ctx, uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2,
                              uint32_t a3) {
    if (func == 0 || !ctx || !ctx->dispatch_table) return 0;
    struct Restore {
        CpuContext* ctx;
        CpuContext saved;
        ~Restore() {
            // Keep the vector's storage: outer dispatch() frames refer to it.
            auto call_stack = std::move(ctx->call_stack);
            const bool halted = ctx->halted;
            *ctx = saved;
            ctx->call_stack = std::move(call_stack);
            ctx->halted = halted;
            --g_interrupt_depth;
        }
    } restore{ctx, *ctx};
    ++g_interrupt_depth;
    ctx->r[4] = a0;
    ctx->r[5] = a1;
    ctx->r[6] = a2;
    ctx->r[7] = a3;
    ctx->r[31] = 0;
    anypsp::dispatch(ctx, func);
    return ctx->r[2];
}

uint32_t run_guest_thread_and_wait(CpuContext* ctx, const GuestThreadSpec& spec, uint32_t arg_size, uint32_t args,
                                   int32_t& exit_status) {
    constexpr uint32_t kKernelThread = 0x1000u;
    ensure_tm();
    if (!g_guest_running) return TM_ERR_ILLEGAL_CONTEXT;
    if (spec.attributes & kKernelThread) return TM_ERR_ILLEGAL_ATTR;
    if (spec.priority < 8u || spec.priority > 119u) return TM_ERR_ILLEGAL_PRIORITY;
    const auto registers = ctx->r;
    const auto finish = [&](uint32_t result) {
        ctx->r = registers;
        return result;
    };
    ThreadState created;
    created.name = spec.name;
    created.entry = spec.entry;
    created.attr = (spec.attributes & TM_ATTR_KEPT) | (spec.attributes & TM_ATTR_VFPU) | TM_ATTR_USER;
    created.init_priority = created.priority = static_cast<int32_t>(spec.priority);
    created.stack_size = spec.stack_size;
    created.stack_addr = allocate_stack(ctx, created.stack_size, spec.attributes);
    if (created.stack_addr == 0) return finish(ctx->r[2]);
    const int32_t uid = created.uid = next_uid();
    ThreadState& thread = g_threads[uid] = std::move(created);
    ctx->r[28] = spec.gp;
    guest_start_thread(ctx, thread, args ? arg_size : 0u, args);
    ctx->r = registers;
    ctx->r[4] = static_cast<uint32_t>(uid);
    guest_wait(ctx, &wait_thread_end_try, 0, TM_WAIT_THREAD_END);
    exit_status = static_cast<int32_t>(ctx->r[2]);
    if (const auto it = g_threads.find(uid); it != g_threads.end()) {
        if (it->second.status == TM_THREAD_STOPPED) delete_thread(ctx, it->second);
    }
    return finish(0u);
}

void exit_guest_thread(CpuContext* ctx, uint32_t exit_status) {
    ctx->r[4] = exit_status;
    sceKernelExitThread(ctx);
}

void exit_guest_program(CpuContext* ctx, uint32_t exit_status) {
    ensure_tm();
    g_guest_exit_status = static_cast<int32_t>(exit_status);
    ctx->halted = true;
    ctx->r[2] = TM_OK;
    guest_exit();
}

void start_kernel_thread(CpuContext* ctx, const char* name, void (*function)(CpuContext*), uint32_t argument,
                         int32_t priority, uint32_t stack_size) {
    ensure_tm();
    // Host functions get addresses in the kernel's memory, where no program has code.
    constexpr uint32_t kFirstEntry = 0x88000000u;
    static std::vector<void (*)(CpuContext*)> functions;
    const auto known = std::find(functions.begin(), functions.end(), function);
    const uint32_t entry = kFirstEntry + static_cast<uint32_t>(known - functions.begin()) * 4u;
    if (known == functions.end()) functions.push_back(function);
    if (!ctx->dispatch_table->lookup(entry)) ctx->dispatch_table->register_function(entry, function);

    constexpr uint32_t kKernelPartition = 1;
    stack_size = (stack_size + 0xffu) & ~0xffu;
    ThreadState created;
    created.name = name;
    created.entry = entry;
    created.init_priority = created.priority = priority;
    created.stack_size = stack_size;
    created.stack_addr = sysmem::allocate(kKernelPartition, sysmem::Placement::High, stack_size);
    if (created.stack_addr == 0) throw std::runtime_error("no memory for a kernel thread");
    const int32_t uid = created.uid = next_uid();
    ThreadState& thread = g_threads[uid] = std::move(created);
    const auto registers = ctx->r;
    guest_start_thread(ctx, thread, argument, 0u);
    if (interrupts_blocked()) {
        g_reschedule = true;
    } else {
        g_dispatch_disabled = 0;
        if (priority < current_thread().priority) {
            current_thread().status = TM_THREAD_READY;
            switch_guest_thread(uid);
        }
    }
    ctx->r = registers;
}

void exit_kernel_thread(CpuContext* ctx) {
    ctx->r[4] = 0;
    sceKernelExitDeleteThread(ctx);
}

int32_t current_thread_priority() {
    ensure_tm();
    return current_thread().priority;
}

uint32_t current_thread_id() {
    ensure_tm();
    return static_cast<uint32_t>(g_current_thread);
}

bool thread_exists(uint32_t id) { return id != 0 && g_threads.contains(static_cast<int32_t>(id)); }

uint32_t find_thread_by_name(const std::string& name) {
    int32_t found = 0;
    for (const auto& [id, thread] : g_threads) {
        if (thread.name == name && (found == 0 || id < found)) found = id;
    }
    return static_cast<uint32_t>(found);
}

uint32_t current_thread_stack_left(CpuContext* ctx) {
    const auto registers = ctx->r;
    sceKernelCheckThreadStack(ctx);
    const uint32_t left = ctx->r[2];
    ctx->r = registers;
    return left;
}

uint32_t create_kernel_flag(const char* name, uint32_t pattern) {
    ensure_tm();
    EventFlagState flag;
    flag.name = name;
    flag.attr = TM_EVENT_ATTR_MULTI;
    flag.init_pattern = flag.pattern = pattern;
    const int32_t id = next_uid();
    g_eflags[id] = std::move(flag);
    return static_cast<uint32_t>(id);
}

namespace {
void call_with(CpuContext* ctx, void (*function)(CpuContext*), uint32_t a0, uint32_t a1, uint32_t a2) {
    const auto registers = ctx->r;
    ctx->r[4] = a0, ctx->r[5] = a1, ctx->r[6] = a2;
    function(ctx);
    ctx->r = registers;
}
} // namespace

bool kernel_flag_exists(uint32_t id, const char* name) {
    const auto it = g_eflags.find(static_cast<int32_t>(id));
    return it != g_eflags.end() && it->second.name == name;
}

void delete_kernel_flag(CpuContext* ctx, uint32_t id) { call_with(ctx, &sceKernelDeleteEventFlag, id, 0, 0); }

void change_kernel_flag(CpuContext* ctx, uint32_t id, uint32_t pattern) {
    if (const auto it = g_eflags.find(static_cast<int32_t>(id)); it != g_eflags.end()) {
        it->second.pattern = 0;
        call_with(ctx, &sceKernelSetEventFlag, id, pattern, 0);
    }
}

void cancel_kernel_flag_waits(CpuContext* ctx, uint32_t id, uint32_t pattern) {
    call_with(ctx, &sceKernelCancelEventFlag, id, pattern, 0);
}

uint32_t wait_kernel_flag(CpuContext* ctx, uint32_t id, uint32_t bits, uint32_t timeout_us, bool callbacks) {
    const auto registers = ctx->r;
    ctx->r[29] -= 0x40u; // room for the timeout, out of the way of callbacks
    const uint32_t timeout = ctx->r[29] + 0x20u;
    if (timeout_us != 0) ctx->mem->write_u32(timeout, timeout_us);
    ctx->r[4] = id;
    ctx->r[5] = bits;
    ctx->r[6] = TM_EVENT_WAITOR;
    ctx->r[7] = 0;
    ctx->r[8] = timeout_us != 0 ? timeout : 0u;
    event_flag_wait(ctx, callbacks);
    const uint32_t result = ctx->r[2];
    ctx->r = registers;
    return result;
}

uint32_t compiled_sdk_version() { return g_compiled_sdk_version; }
void tm_set_compiled_sdk_version(CpuContext* ctx) { sceKernelSetCompiledSdkVersion(ctx); }

bool guest_delay_us(CpuContext* ctx, uint64_t usec, bool callbacks) {
    if (!ctx && g_guest_running) ctx = guest_task(g_current_thread)->ctx;
    return guest_sleep(ctx, usec, callbacks);
}

void tm_register_exit_callback(CpuContext* ctx) { sceKernelRegisterExitCallback(ctx); }
void tm_check_exit_callback(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_exit_callback); }
void tm_invoke_exit_callback(CpuContext* ctx) {
    constexpr uint32_t kErrNoExitCallback = 0x8002014Du;
    if (!tm_has_exit_callback()) g_exit_callback = 0; // deleted meanwhile
    ctx->r[2] = g_exit_callback != 0 ? TM_OK : kErrNoExitCallback;
    tm_notify_exit_callback();
}
void tm_unregister_exit_callback(CpuContext* ctx) {
    g_exit_callback = 0;
    ctx->r[2] = TM_OK;
}
bool tm_has_exit_callback() { return g_callbacks.contains(g_exit_callback); }
void tm_notify_exit_callback() {
    if (notify_kernel_callback(static_cast<uint32_t>(g_exit_callback), 0)) guest_wake();
}
void tm_get_thread_id(CpuContext* ctx) { sceKernelGetThreadId(ctx); }
void tm_get_tls_address(CpuContext* ctx) { sceKernelGetTlsAddr(ctx); }
void tm_check_thread_stack(CpuContext* ctx) { sceKernelCheckThreadStack(ctx); }
void tm_lock_lwmutex(CpuContext* ctx) { sceKernelLockLwMutex(ctx); }
void tm_lock_lwmutex_cb(CpuContext* ctx) { sceKernelLockLwMutexCB(ctx); }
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
    // A thread in a callback-aware wait becomes ready to run it.
    if (GuestTask* task = guest_task(cb.thread);
        task && task->blocked && task->callbacks && !task->ready && !task->interrupted) {
        task->interrupted = true;
        task->ready_order = ++g_ready_counter;
        g_reschedule = true;
    }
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
    reg.register_by_name("ThreadManForKernel", "sceKernelIsUserModeThread", &sceKernelIsUserModeThread, true);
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

void register_sce_kernel(nid::NidRegistry& reg) {
    reg.stands_for_missing(&tm_stub_ok);
    reg.register_by_name("LoadExecForUser", "sceKernelExitGame", &sceKernelExitGame, true);
    reg.register_handler("LoadExecForUser", 0x362A956Bu, "LoadExecForUser_362A956B", &check_exit_callback, true);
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
    reg.register_by_name("ThreadManForUser", "_sceKernelAllocateTlspl", &sceKernelAllocateTlspl, true);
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
    reg.register_by_name("ThreadManForUser", "sceKernelCreateTlspl", &sceKernelCreateTlspl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDcacheWritebackAll", &sceKernelDcacheWritebackAll, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDcacheWritebackInvalidateAll", &sceKernelDcacheWritebackInvalidateAll, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelaySysClockThread", &sceKernelDelaySysClockThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelaySysClockThreadCB", &sceKernelDelaySysClockThreadCB, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteTlspl", &sceKernelDeleteTlspl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDonateWakeupThread", &sceKernelDonateWakeupThread, true);
    reg.register_by_name("ThreadManForUser", "sceKernelExtendThreadStack", &sceKernelExtendThreadStack, true);
    reg.register_by_name("ThreadManForKernel", "sceKernelExtendKernelStack", &sceKernelExtendKernelStack, true);
    reg.register_handler("SysTimerForKernel", 0xC99073E3u, "sceSTimerAlloc", &sceSTimerAlloc, true);
    reg.register_handler("SysTimerForKernel", 0xC105CF38u, "sceSTimerFree", &sceSTimerFree, true);
    reg.register_handler("SysTimerForKernel", 0xA95143E2u, "sceSTimerStartCount", &sceSTimerStartCount, true);
    reg.register_handler("SysTimerForKernel", 0x4A01F9D3u, "sceSTimerStopCount", &sceSTimerStopCount, true);
    reg.register_handler("SysTimerForKernel", 0x54BB5DB4u, "sceSTimerResetCount", &sceSTimerResetCount, true);
    reg.register_handler("SysTimerForKernel", 0x228EDAE4u, "sceSTimerGetCount", &sceSTimerGetCount, true);
    reg.register_handler("SysTimerForKernel", 0x975D8E84u, "sceSTimerSetHandler", &sceSTimerSetHandler, true);
    reg.register_handler("SysTimerForKernel", 0xB53534B4u, "sceSTimerSetPrscl", &sceSTimerSetPrscl, true);
    reg.register_handler("SysTimerForKernel", 0x53231A15u, "sceSTimerSetTMCY", &sceSTimerSetTMCY, true);
    reg.register_by_name("ThreadManForUser", "sceKernelFreeTlspl", &sceKernelFreeTlspl, true);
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
    reg.register_handler("Kernel_Library", 0x3AD10D4Du, "sceKernelQueryLwMutexLockCount", &sceKernelQueryLwMutexLockCount, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferLwMutexStatusByID", &sceKernelReferLwMutexStatusByID, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferMbxStatus", &sceKernelReferMbxStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferMutexStatus", &sceKernelReferMutexStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferSystemStatus", &sceKernelReferSystemStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadEventHandlerStatus", &sceKernelReferThreadEventHandlerStatus, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadProfiler", &sceKernelReferThreadProfiler, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferTlsplStatus", &sceKernelReferTlsplStatus, true);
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
    // Additional ModuleMgrForUser: still safe stubs (module loading is not
    // implemented beyond ID allocation); see report.
    // Additional SysMemUserForUser
    reg.register_by_name("SysMemUserForUser", "sceKernelGetPTRIG", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetPTRIG", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelQueryMemoryInfo", &tm_stub_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetCompilerVersion", &tm_stub_ok, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("SysMemForKernel", 0x5E8DCA05u, "sceKernelDevkitVersion",
                         &sceKernelDevkitVersion, true);
    reg.register_handler("SysMemForKernel", 0xFE9BC18Bu, "sceKernelDevkitVersion",
                         &sceKernelDevkitVersion, true);
}

} // namespace anypsp::prx
