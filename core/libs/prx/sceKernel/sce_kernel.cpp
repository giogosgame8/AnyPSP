#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_callbacks.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/scheduler.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

Scheduler g_scheduler;
int32_t g_next_sema = 1;
int32_t g_next_eflag = 1;
int32_t g_next_mem = 1;
uint32_t g_heap_cursor = 0x09000000u;

struct SemaState {
    int32_t count = 0;
    int32_t max_count = 1;
};

std::unordered_map<int32_t, SemaState> g_semas;
std::unordered_map<int32_t, uint32_t> g_eflags;
std::unordered_map<int32_t, uint32_t> g_mem_blocks;

void sceKernelExitGame(CpuContext* ctx) {
    ctx->halted = true;
    ctx->r[2] = 0;
}

void sceKernelCreateThread(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(
        g_scheduler.create_thread("guest_thread", ctx->r[5], static_cast<int32_t>(ctx->r[6]), ctx->r[7]));
}

void sceKernelStartThread(CpuContext* ctx) {
    static int g_thread_depth = 0;
    const int32_t thid = static_cast<int32_t>(ctx->r[4]);
    const uint32_t arglen = ctx->r[5];
    const uint32_t argp = ctx->r[6];
    const auto* ti = g_scheduler.find_thread(thid);
    if (ti && ti->entry_addr != 0 && ctx->dispatch_table && g_thread_depth == 0) {
        ++g_thread_depth;
        const auto saved_r = ctx->r;
        const uint32_t saved_pc = ctx->pc;
        ctx->r[4] = arglen;
        ctx->r[5] = argp;
        ctx->r[29] = 0x09F7FFC0u; // dedicated main thread stack
        ctx->r[31] = 0u;
        ctx->pc = ti->entry_addr;
        try {
            anypsp::dispatch(ctx, ti->entry_addr);
        } catch (const std::exception&) {
            --g_thread_depth;
            throw;
        }
        ctx->r = saved_r;
        ctx->pc = saved_pc;
        --g_thread_depth;
    }
    ctx->r[2] = 0;
}

void sceKernelDelayThread(CpuContext* ctx) {
    const uint32_t usec = ctx->r[4];
    if (usec > 0 && usec <= 100000) {
        std::this_thread::sleep_for(std::chrono::microseconds(usec));
    }
    ctx->r[2] = 0;
}

void sceKernelExitDeleteThread(CpuContext* ctx) {
    ctx->halted = true;
    ctx->r[2] = 0;
}

void sceKernelCreateSema(CpuContext* ctx) {
    const int32_t id = g_next_sema++;
    g_semas[id] = SemaState{static_cast<int32_t>(ctx->r[6]), static_cast<int32_t>(ctx->r[7])};
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteSema(CpuContext* ctx) {
    g_semas.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}

void sceKernelWaitSema(CpuContext* ctx) {
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_semas.end()) {
        const int32_t need = static_cast<int32_t>(ctx->r[5]);
        if (it->second.count >= need) {
            it->second.count -= need;
        }
    }
    ctx->r[2] = 0;
}

void sceKernelSignalSema(CpuContext* ctx) {
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_semas.end()) {
        const int64_t next = static_cast<int64_t>(it->second.count) + static_cast<int32_t>(ctx->r[5]);
        if (next > it->second.max_count) {
            ctx->r[2] = 0x800201A3u; // SCE_KERNEL_ERROR_SEMA_OVF
            return;
        }
        it->second.count = static_cast<int32_t>(next);
    }
    ctx->r[2] = 0;
}

void sceKernelCreateEventFlag(CpuContext* ctx) {
    const int32_t id = g_next_eflag++;
    g_eflags[id] = ctx->r[6];
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelSetEventFlag(CpuContext* ctx) {
    g_eflags[static_cast<int32_t>(ctx->r[4])] |= ctx->r[5];
    ctx->r[2] = 0;
}

void sceKernelWaitEventFlag(CpuContext* ctx) {
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_eflags.end() && ctx->mem && ctx->r[7] != 0) {
        ctx->mem->write_u32(ctx->r[7], it->second);
    }
    ctx->r[2] = 0;
}
void sceKernelPollEventFlag(CpuContext* ctx) { sceKernelWaitEventFlag(ctx); }

void sceKernelAllocPartitionMemory(CpuContext* ctx) {
    const uint64_t aligned_size = (static_cast<uint64_t>(ctx->r[7]) + 15ull) & ~15ull;
    if (aligned_size == 0 || aligned_size > (0x09F00000u - g_heap_cursor)) {
        ctx->r[2] = 0x800200D9u; // out of memory
        return;
    }
    const uint32_t size = static_cast<uint32_t>(aligned_size);
    const int32_t id = g_next_mem++;
    g_mem_blocks[id] = g_heap_cursor;
    g_heap_cursor += size;
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelFreePartitionMemory(CpuContext* ctx) {
    g_mem_blocks.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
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
    ctx->r[2] = 0;
}

int32_t g_next_module_id = 1;
int32_t g_next_mutex_id = 1;
std::unordered_map<int32_t, int32_t> g_mutex_locks;

void sceKernelLoadModule(CpuContext* ctx) {
    ctx->r[2] = static_cast<uint32_t>(g_next_module_id++);
}

void sceKernelCreateMutex(CpuContext* ctx) {
    const int32_t id = g_next_mutex_id++;
    g_mutex_locks[id] = static_cast<int32_t>(ctx->r[6]);
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelLockMutex(CpuContext* ctx) {
    g_mutex_locks[static_cast<int32_t>(ctx->r[4])] += static_cast<int32_t>(ctx->r[5]);
    ctx->r[2] = 0;
}

void sceKernelUnlockMutex(CpuContext* ctx) {
    auto it = g_mutex_locks.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_mutex_locks.end()) {
        it->second -= static_cast<int32_t>(ctx->r[5]);
        if (it->second < 0) it->second = 0;
    }
    ctx->r[2] = 0;
}

void sceKernelDeleteMutex(CpuContext* ctx) {
    g_mutex_locks.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}

void sceKernelGetSystemTimeLow(CpuContext* ctx) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
    ctx->r[2] = static_cast<uint32_t>(us & 0xFFFFFFFFu);
}

void sceKernelGetSystemTimeWide(CpuContext* ctx) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
    ctx->r[2] = static_cast<uint32_t>(us & 0xFFFFFFFFu);
    ctx->r[3] = static_cast<uint32_t>((us >> 32) & 0xFFFFFFFFu);
}

void sceKernelGetSystemTime(CpuContext* ctx) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
    if (ctx->mem && ctx->r[4] != 0) {
        ctx->mem->write_u32(ctx->r[4] + 0, static_cast<uint32_t>(us & 0xFFFFFFFFu));
        ctx->mem->write_u32(ctx->r[4] + 4, static_cast<uint32_t>((us >> 32) & 0xFFFFFFFFu));
    }
    ctx->r[2] = 0;
}

void sceKernelWaitThreadEnd(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDeleteThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelTerminateThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelGetThreadId(CpuContext* ctx) { ctx->r[2] = 1; }
void sceKernelSleepThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelSleepThreadCB(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDcacheWritebackAll(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDcacheWritebackInvalidateAll(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelIcacheInvalidateAll(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelMaxFreeMemSize(CpuContext* ctx) {
    ctx->r[2] = (g_heap_cursor < 0x09F00000u) ? (0x09F00000u - g_heap_cursor) : 0u;
}
void sceKernelTotalFreeMemSize(CpuContext* ctx) { sceKernelMaxFreeMemSize(ctx); }
void sceKernelStartModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStopModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelUnloadModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelRegisterExitCallback(CpuContext* ctx) { ctx->r[2] = 0; }
struct CallbackEntry {
    uint32_t func = 0;
    uint32_t arg = 0;
    uint32_t notify_arg = 0;
    uint32_t notify_count = 0;
};
int32_t g_next_cbid = 1;
std::unordered_map<int32_t, CallbackEntry> g_callbacks;

void fire_pending_callbacks(CpuContext* ctx) {
    if (!ctx || !ctx->dispatch_table) return;
    // Guest code may add or delete callbacks while it is being dispatched.
    std::vector<int32_t> ready;
    for (const auto& [id, cb] : g_callbacks)
        if (cb.notify_count && cb.func)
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
    const int32_t id = g_next_cbid++;
    g_callbacks[id] = CallbackEntry{ctx->r[5], ctx->r[6], 0, 0};
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceKernelDeleteCallback(CpuContext* ctx) {
    g_callbacks.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}
void sceKernelCheckCallback(CpuContext* ctx) {
    int32_t fired = 0;
    for (const auto& [id, cb] : g_callbacks) {
        if (cb.notify_count > 0) fired = 1;
    }
    fire_pending_callbacks(ctx);
    ctx->r[2] = static_cast<uint32_t>(fired);
}
void sceKernelSelfStopUnloadModule(CpuContext* ctx) { ctx->halted = true; ctx->r[2] = 0; }
void sceKernelDevkitVersion(CpuContext* ctx) { ctx->r[2] = 0x06060110u; } // 6.61
uint32_t g_compiled_sdk_version = 0x06060110u;
void sceKernelSetCompiledSdkVersion(CpuContext* ctx) {
    g_compiled_sdk_version = ctx->r[4];
    ctx->r[2] = 0;
}
void sceKernelGetCompiledSdkVersion(CpuContext* ctx) {
    ctx->r[2] = g_compiled_sdk_version;
}
void sceKernelDcacheWritebackInvalidateRange(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDcacheInvalidateRange(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDcacheWritebackRange(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDeleteEventFlag(CpuContext* ctx) { g_eflags.erase(static_cast<int32_t>(ctx->r[4])); ctx->r[2] = 0; }
void sceKernelClearEventFlag(CpuContext* ctx) { g_eflags[static_cast<int32_t>(ctx->r[4])] &= ctx->r[5]; ctx->r[2] = 0; }
void sceKernelReferEventFlagStatus(CpuContext* ctx) {
    auto it = g_eflags.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_eflags.end() && ctx->mem && ctx->r[5] != 0) {
        // SceKernelEventFlagInfo.currentPattern at offset 44
        ctx->mem->write_u32(ctx->r[5] + 44, it->second);
    }
    ctx->r[2] = 0;
}
void sceKernelCreateLwMutex(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDeleteLwMutex(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelPollSema(CpuContext* ctx) { sceKernelWaitSema(ctx); }
void sceKernelReferThreadStatus(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelExitThread(CpuContext* ctx) { ctx->halted = true; ctx->r[2] = 0; }
void sceKernelWaitThreadEndCB(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelWakeupThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelChangeThreadPriority(CpuContext* ctx) { ctx->r[2] = 0; }

// Message Pipes (real in-memory FIFO byte queue)
int32_t g_next_msgpipe_id = 1;
std::unordered_map<int32_t, std::vector<uint8_t>> g_msgpipes;

void sceKernelCreateMsgPipe(CpuContext* ctx) {
    const int32_t id = g_next_msgpipe_id++;
    g_msgpipes[id] = {};
    ctx->r[2] = static_cast<uint32_t>(id);
}

void sceKernelDeleteMsgPipe(CpuContext* ctx) {
    g_msgpipes.erase(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = 0;
}

void sceKernelSendMsgPipe(CpuContext* ctx) {
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_msgpipes.end() || !ctx->mem) {
        ctx->r[2] = 0x8002019Du;
        return;
    }
    const uint32_t buf = ctx->r[5];
    const uint32_t size = ctx->r[6];
    if (size > 0 && buf != 0) {
        const size_t old = it->second.size();
        it->second.resize(old + size);
        ctx->mem->read_block(buf, it->second.data() + old, size);
    }
    ctx->r[2] = 0;
}

void sceKernelTrySendMsgPipe(CpuContext* ctx) { sceKernelSendMsgPipe(ctx); }

void sceKernelReceiveMsgPipe(CpuContext* ctx) {
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_msgpipes.end() || !ctx->mem) {
        ctx->r[2] = 0x8002019Du;
        return;
    }
    const uint32_t buf = ctx->r[5];
    const uint32_t req = ctx->r[6];
    const size_t avail = std::min<size_t>(req, it->second.size());
    if (avail > 0 && buf != 0) {
        ctx->mem->write_block(buf, it->second.data(), avail);
        it->second.erase(it->second.begin(), it->second.begin() + static_cast<std::ptrdiff_t>(avail));
    }
    ctx->r[2] = 0;
}

void sceKernelTryReceiveMsgPipe(CpuContext* ctx) { sceKernelReceiveMsgPipe(ctx); }

void sceKernelReferMsgPipeStatus(CpuContext* ctx) {
    auto it = g_msgpipes.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_msgpipes.end() && ctx->mem && ctx->r[5] != 0) {
        // SceKernelMppInfo.freeSize at +44
        ctx->mem->write_u32(ctx->r[5] + 44, static_cast<uint32_t>(it->second.size()));
    }
    ctx->r[2] = 0;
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

void sceKernelGetThreadCurrentPriority(CpuContext* ctx) { ctx->r[2] = 0x20u; }

// Fixed-size & Variable-size memory pools (FPL / VPL)
struct PoolState {
    uint32_t base = 0;
    uint32_t block_size = 0;
    uint32_t total_size = 0;
    uint32_t cursor = 0;
};
int32_t g_next_fpl_id = 1;
int32_t g_next_vpl_id = 1;
std::unordered_map<int32_t, PoolState> g_fpls;
std::unordered_map<int32_t, PoolState> g_vpls;

void sceKernelCreateFpl(CpuContext* ctx) {
    const uint32_t bsz = ctx->r[7] ? ctx->r[7] : 64u;
    const uint32_t blocks = (ctx->mem && ctx->r[29]) ? ctx->mem->read_u32(ctx->r[29] + 16) : 16u;
    const uint64_t total = static_cast<uint64_t>(bsz) * (blocks ? blocks : 1u);
    if (total == 0 || total > (0x09F00000u - g_heap_cursor)) { ctx->r[2] = 0x800200D9u; return; }
    const int32_t id = g_next_fpl_id++;
    g_fpls[id] = PoolState{g_heap_cursor, bsz, static_cast<uint32_t>(total), 0u};
    g_heap_cursor += static_cast<uint32_t>((total + 15ull) & ~15ull);
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceKernelDeleteFpl(CpuContext* ctx) { g_fpls.erase(static_cast<int32_t>(ctx->r[4])); ctx->r[2] = 0; }
void sceKernelAllocateFpl(CpuContext* ctx) {
    auto it = g_fpls.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_fpls.end() || it->second.cursor + it->second.block_size > it->second.total_size) {
        ctx->r[2] = 0x800201C6u; return;
    }
    const uint32_t addr = it->second.base + it->second.cursor;
    it->second.cursor += it->second.block_size;
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], addr);
    ctx->r[2] = 0;
}
void sceKernelFreeFpl(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelReferFplStatus(CpuContext* ctx) { ctx->r[2] = 0; }

void sceKernelCreateVpl(CpuContext* ctx) {
    const uint64_t size = (static_cast<uint64_t>(ctx->r[7]) + 15ull) & ~15ull;
    if (size == 0 || size > (0x09F00000u - g_heap_cursor)) { ctx->r[2] = 0x800200D9u; return; }
    const int32_t id = g_next_vpl_id++;
    g_vpls[id] = PoolState{g_heap_cursor, 16u, static_cast<uint32_t>(size), 0u};
    g_heap_cursor += static_cast<uint32_t>(size);
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceKernelDeleteVpl(CpuContext* ctx) { g_vpls.erase(static_cast<int32_t>(ctx->r[4])); ctx->r[2] = 0; }
void sceKernelAllocateVpl(CpuContext* ctx) {
    auto it = g_vpls.find(static_cast<int32_t>(ctx->r[4]));
    const uint32_t req = (ctx->r[5] + 15u) & ~15u;
    if (it == g_vpls.end() || it->second.cursor + req > it->second.total_size) {
        ctx->r[2] = 0x800201C6u; return;
    }
    const uint32_t addr = it->second.base + it->second.cursor;
    it->second.cursor += req;
    if (ctx->mem && ctx->r[6] != 0) ctx->mem->write_u32(ctx->r[6], addr);
    ctx->r[2] = 0;
}
void sceKernelFreeVpl(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelReferVplStatus(CpuContext* ctx) { ctx->r[2] = 0; }

// Mailboxes (Mbx)
int32_t g_next_mbx_id = 1;
std::unordered_map<int32_t, std::vector<uint32_t>> g_mbxs;

void sceKernelCreateMbx(CpuContext* ctx) {
    const int32_t id = g_next_mbx_id++;
    g_mbxs[id] = {};
    ctx->r[2] = static_cast<uint32_t>(id);
}
void sceKernelDeleteMbx(CpuContext* ctx) { g_mbxs.erase(static_cast<int32_t>(ctx->r[4])); ctx->r[2] = 0; }
void sceKernelSendMbx(CpuContext* ctx) {
    g_mbxs[static_cast<int32_t>(ctx->r[4])].push_back(ctx->r[5]);
    ctx->r[2] = 0;
}
void sceKernelReceiveMbx(CpuContext* ctx) {
    auto it = g_mbxs.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_mbxs.end() || it->second.empty()) { ctx->r[2] = 0x800201A4u; return; }
    if (ctx->mem && ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], it->second.front());
    it->second.erase(it->second.begin());
    ctx->r[2] = 0;
}
void sceKernelPollMbx(CpuContext* ctx) { sceKernelReceiveMbx(ctx); }
void sceKernelReceiveMbxCB(CpuContext* ctx) { sceKernelReceiveMbx(ctx); }

// Virtual Timers & Alarms
int32_t g_next_vtimer_id = 1;
int32_t g_next_alarm_id = 1;
void sceKernelCreateVTimer(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_vtimer_id++); }
void sceKernelDeleteVTimer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStartVTimer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelStopVTimer(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelGetVTimerTime(CpuContext* ctx) { sceKernelGetSystemTimeWide(ctx); }
void sceKernelSetAlarm(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_next_alarm_id++); }
void sceKernelCancelAlarm(CpuContext* ctx) { ctx->r[2] = 0; }

void sceKernelRotateThreadReadyQueue(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelDelayThreadCB(CpuContext* ctx) { sceKernelDelayThread(ctx); }
void sceKernelChangeThreadDefaultPriority(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelReleaseWaitThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelChangeCurrentThreadAttr(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelReferThreadRunStatus(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelGetThreadmanIdList(CpuContext* ctx) {
    if (ctx->mem && ctx->r[7] != 0) ctx->mem->write_u32(ctx->r[7], 0);
    ctx->r[2] = 0;
}
void sceKernelReferSemaStatus(CpuContext* ctx) {
    auto it = g_semas.find(static_cast<int32_t>(ctx->r[4]));
    if (it != g_semas.end() && ctx->mem && ctx->r[5] != 0) {
        // SceKernelSemaInfo.currentCount at +44, maxCount at +48
        ctx->mem->write_u32(ctx->r[5] + 44, static_cast<uint32_t>(it->second.count));
        ctx->mem->write_u32(ctx->r[5] + 48, static_cast<uint32_t>(it->second.max_count));
    }
    ctx->r[2] = 0;
}
void sceKernelTerminateDeleteThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelResumeThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelSuspendThread(CpuContext* ctx) { ctx->r[2] = 0; }
void sceKernelNotifyCallback(CpuContext* ctx) {
    ctx->r[2] = notify_kernel_callback(ctx->r[4], ctx->r[5]) ? 0 : 0x800201A1u;
}
void sceKernelCancelCallback(CpuContext* ctx) {
    auto it = g_callbacks.find(static_cast<int32_t>(ctx->r[4]));
    if (it == g_callbacks.end()) {
        ctx->r[2] = 0x800201A1u;
        return;
    }
    it->second.notify_arg = it->second.notify_count = 0;
    ctx->r[2] = 0;
}
void sceKernelGetCallbackCount(CpuContext* ctx) {
    auto it = g_callbacks.find(static_cast<int32_t>(ctx->r[4]));
    ctx->r[2] = it == g_callbacks.end() ? 0x800201A1u : it->second.notify_count;
}
void sceKernelLibcClock(CpuContext* ctx) { sceKernelGetSystemTimeLow(ctx); }
void sceKernelLoadExec(CpuContext* ctx) { ctx->halted = true; ctx->r[2] = 0; }
void sceKernelGetThreadStackFreeSize(CpuContext* ctx) { ctx->r[2] = 0x10000u; }
void sceKernelWaitSemaCB(CpuContext* ctx) { sceKernelWaitSema(ctx); }

void sceKernelUtilsMd5Digest(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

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
    return true;
}

void register_sce_kernel(nid::NidRegistry& reg) {
    reg.register_by_name("LoadExecForUser", "sceKernelExitGame", &sceKernelExitGame, true);
    reg.register_by_name("LoadExecForUser", "sceKernelRegisterExitCallback", &sceKernelRegisterExitCallback, true);
    reg.register_by_name("LoadExecForUser", "sceKernelLoadExec", &sceKernelLoadExec, true);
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
    reg.register_by_name("UtilsForUser", "sceKernelUtilsMd5Digest", &sceKernelUtilsMd5Digest, true);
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
    // Additional ThreadManForUser
    auto tm_ok = [](CpuContext* ctx) { ctx->r[2] = 0; };
    auto tm_id = [](CpuContext* ctx) { ctx->r[2] = 1; };
    auto tm_check_stack = [](CpuContext* ctx) { ctx->r[2] = 0x10000u; };
    auto tm_vtimer_wide_zero = [](CpuContext* ctx) { ctx->r[2] = 0; ctx->r[3] = 0; };
    auto le_exit_game_with_status = [](CpuContext* ctx) { ctx->halted = true; ctx->r[2] = 0; };
    reg.register_by_name("ThreadManForUser", "_sceKernelAllocateTlspl", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelExitThread", &sceKernelExitThread, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelLockLwMutex", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelLockLwMutexCB", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelReturnFromCallback", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelReturnFromTimerHandler", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelTryLockLwMutex", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "_sceKernelUnlockLwMutex", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelAllocateFplCB", &sceKernelAllocateFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelAllocateVplCB", &sceKernelAllocateVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelCallback", &sceKernelCancelCallback,
                         true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelEventFlag", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelFpl", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelMsgPipe", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelMutex", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelReceiveMbx", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelSema", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelVTimerHandler", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelVpl", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCancelWakeupThread", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCheckThreadStack", tm_check_stack, true);
    reg.register_by_name("ThreadManForUser", "sceKernelCreateTlspl", tm_id, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDcacheWritebackAll", &sceKernelDcacheWritebackAll, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDcacheWritebackInvalidateAll", &sceKernelDcacheWritebackInvalidateAll, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelaySysClockThread", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDelaySysClockThreadCB", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDeleteTlspl", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelDonateWakeupThread", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelExtendThreadStack", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelFreeTlspl", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetCallbackCount",
                         &sceKernelGetCallbackCount, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadExitStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetThreadmanIdType", tm_id, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetVTimerBase", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetVTimerBaseWide", tm_vtimer_wide_zero, true);
    reg.register_by_name("ThreadManForUser", "sceKernelGetVTimerTimeWide", tm_vtimer_wide_zero, true);
    reg.register_by_name("ThreadManForUser", "sceKernelLibcClock", &sceKernelLibcClock, true);
    reg.register_by_name("ThreadManForUser", "sceKernelLibcGettimeofday", &sceKernelLibcGettimeofday, true);
    reg.register_by_name("ThreadManForUser", "sceKernelLockMutexCB", &sceKernelLockMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReceiveMsgPipeCB", &sceKernelReceiveMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferAlarmStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferCallbackStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferGlobalProfiler", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferLwMutexStatusByID", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferMbxStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferMutexStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferSystemStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadEventHandlerStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferThreadProfiler", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferTlsplStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReferVTimerStatus", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelRegisterThreadEventHandler", tm_id, true);
    reg.register_by_name("ThreadManForUser", "sceKernelReleaseThreadEventHandler", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelResumeDispatchThread", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSendMsgPipeCB", &sceKernelSendMsgPipe, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetSysClockAlarm", tm_id, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerHandler", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerHandlerWide", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerTime", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSetVTimerTimeWide", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSuspendDispatchThread", tm_id, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSysClock2USec", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelSysClock2USecWide", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTryAllocateFpl", &sceKernelAllocateFpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTryAllocateVpl", &sceKernelAllocateVpl, true);
    reg.register_by_name("ThreadManForUser", "sceKernelTryLockMutex", &sceKernelLockMutex, true);
    reg.register_by_name("ThreadManForUser", "sceKernelUSec2SysClock", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelUSec2SysClockWide", tm_ok, true);
    reg.register_by_name("ThreadManForUser", "sceKernelWaitEventFlagCB", &sceKernelWaitEventFlag, true);
    // Additional ModuleMgrForUser
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleGPByAddress", tm_ok, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleId", tm_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleIdByAddress", tm_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleIdList", tm_ok, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleBufferUsbWlan", tm_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleByID", tm_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleMs", tm_id, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelQueryModuleInfo", tm_ok, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelStopUnloadSelfModule", &sceKernelSelfStopUnloadModule, true);
    // Additional SysMemUserForUser & LoadExecForUser
    reg.register_by_name("SysMemUserForUser", "sceKernelGetPTRIG", tm_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetPTRIG", tm_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelPrintf", tm_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelQueryMemoryInfo", tm_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetCompilerVersion", tm_ok, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetUsersystemLibWork", tm_ok, true);
    reg.register_by_name("LoadExecForUser", "sceKernelExitGameWithStatus", le_exit_game_with_status, true);

    // Public firmware NIDs grouped by API. See docs/dev/driver-exports.md.
    reg.register_handler("SysMemForKernel", 0x5E8DCA05u, "sceKernelDevkitVersion",
                         &sceKernelDevkitVersion, true);
    reg.register_handler("SysMemForKernel", 0xFE9BC18Bu, "sceKernelDevkitVersion",
                         &sceKernelDevkitVersion, true);
}

} // namespace anypsp::prx
