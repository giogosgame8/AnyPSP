#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"
#include "unit/test_framework.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace {

struct TmFixture {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    TmFixture() {
        anypsp::prx::register_all_prx_modules(nids);
        ctx.mem = &mem;
    }

    const anypsp::nid::NidEntry* entry(const char* lib, const char* name) const {
        return nids.lookup(lib, anypsp::nid::compute_nid(name));
    }

    uint32_t call(const char* lib, const char* name, uint32_t a = 0, uint32_t b = 0,
                  uint32_t c = 0, uint32_t d = 0, uint32_t e = 0) {
        const auto* ent = entry(lib, name);
        EXPECT_TRUE(ent && ent->handler);
        if (!ent || !ent->handler) return 0xffffffffu;
        ctx.r[2] = 0xdeadbeefu;
        ctx.r[4] = a;
        ctx.r[5] = b;
        ctx.r[6] = c;
        ctx.r[7] = d;
        ctx.r[8] = e;
        ent->handler(&ctx);
        return ctx.r[2];
    }
};

constexpr uint32_t kName = 0x08900000u;
constexpr uint32_t kInfo = 0x08910000u;
constexpr uint32_t kWork = 0x08920000u;
constexpr uint32_t kOut = 0x08930000u;
constexpr uint32_t kClock = 0x08940000u;

void thread_tests(TmFixture& f) {
    auto& m = f.mem;
    m.write_block(kName, "worker", 7);

    const uint32_t self = f.call("ThreadManForUser", "sceKernelGetThreadId");
    EXPECT_TRUE(self >= 0x10000u && self < 0x80000000u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCreateThread", kName, 0x08901000u, 32u, 0x4000u, 0u) > self, true);
    const uint32_t uid = f.call("ThreadManForUser", "sceKernelCreateThread", kName, 0x08901000u, 32u, 0x4000u, 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCreateThread", kName, 0x08901000u, 5u, 0x4000u, 0u), 0x80020193u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCreateThread", kName, 0x08901000u, 32u, 0x100u, 0u), 0x80020194u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelChangeThreadPriority", uid, 48u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelChangeThreadPriority", uid, 1u), 0x80020193u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCreateThread", kName, 0x08901000u, 32u, 0x4000u, 0u), uid + 1u);

    // Status struct layout: size 104, name at +4, priority fields at +60/+64.
    m.write_block(kInfo, std::string(128, '\0').c_str(), 128);
    m.write_u32(kInfo, 104u); // the caller says how much to write
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferThreadStatus", uid, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 104u);
    EXPECT_EQ(m.read_cstr(kInfo + 4), std::string("worker"));
    EXPECT_EQ(m.read_u32(kInfo + 40), 16u);  // STOPPED
    EXPECT_EQ(m.read_u32(kInfo + 44), 0x08901000u);
    EXPECT_EQ(m.read_u32(kInfo + 52), 0x4000u);
    EXPECT_EQ(m.read_u32(kInfo + 60), 32u);
    EXPECT_EQ(m.read_u32(kInfo + 64), 48u);

    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelWakeupThread", uid), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferThreadStatus", uid, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 76), 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelWakeupThread", uid), 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferThreadStatus", uid, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 76), 0u);

    // A thread that is not running cannot be suspended, resumed or terminated.
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSuspendThread", uid), 0x800201a2u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelResumeThread", uid), 0x800201a5u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelTerminateThread", uid), 0x800201a2u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelGetThreadExitStatus", uid), 0x800201a2u);

    // Only the VFPU attribute can be changed: $a0 is removed and $a1 is added.
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelChangeCurrentThreadAttr", 0x4000u, 0u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferThreadStatus", self, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 36), 0x800000ffu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelChangeCurrentThreadAttr", 0u, 0x4000u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferThreadStatus", self, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 36), 0x800040ffu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelChangeCurrentThreadAttr", 0u, 0x2000u), 0x80020191u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelGetThreadExitStatus", self), 0x800201a4u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteThread", uid), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteThread", uid), 0x80020198u);

    m.write_u32(kOut, 0u);
    const uint32_t n = f.call("ThreadManForUser", "sceKernelGetThreadmanIdList", 1u, 0x08931000u, 8u, kOut);
    EXPECT_TRUE(n >= 1u);
    EXPECT_EQ(m.read_u32(kOut), n);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelGetThreadmanIdType", self), 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelGetThreadmanIdType", 0x123456u), 0x800200d2u);

    // SysClock conversions.
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelUSec2SysClockWide", 1500000u), 1500000u);
    EXPECT_EQ(f.ctx.r[3], 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSysClock2USecWide", 1500000u, 0u, 0x08932000u, 0x08932004u), 0u);
    EXPECT_EQ(m.read_u32(0x08932000u), 1u);
    EXPECT_EQ(m.read_u32(0x08932004u), 500000u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelUSec2SysClock", 2000000u, kClock), 0u);
    EXPECT_EQ(m.read_u32(kClock), 2000000u);
    EXPECT_EQ(m.read_u32(kClock + 4), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSysClock2USec", kClock, 0x08932008u, 0x0893200cu), 0u);
    EXPECT_EQ(m.read_u32(0x08932008u), 2u);
    EXPECT_EQ(m.read_u32(0x0893200cu), 0u);

    // System status struct: size 36.
    m.write_u32(kInfo, 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferSystemStatus", kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 36u);
}

void sync_tests(TmFixture& f) {
    auto& m = f.mem;
    m.write_block(kName, "sema", 5);
    const uint32_t sema = f.call("ThreadManForUser", "sceKernelCreateSema", kName, 0u, 1u, 2u);
    EXPECT_TRUE(sema >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCreateSema", kName, 0x200u, 1u, 2u), 0x80020191u);
    m.write_u32(kInfo, 56u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelPollSema", sema, 1u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelPollSema", sema, 1u), 0x800201adu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSignalSema", sema, 2u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSignalSema", sema, 1u), 0x800201aeu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelWaitSema", sema, 2u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferSemaStatus", sema, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 56u);
    EXPECT_EQ(m.read_u32(kInfo + 40), 1u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 48), 2u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelSema", sema, 1u, kOut), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteSema", sema), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteSema", sema), 0x80020199u);

    // Event flags.
    m.write_block(kName, "evf", 4);
    const uint32_t evf = f.call("ThreadManForUser", "sceKernelCreateEventFlag", kName, 0u, 0x3u);
    EXPECT_TRUE(evf >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelPollEventFlag", evf, 0x5u, 0u, kOut), 0x800201afu);
    EXPECT_EQ(m.read_u32(kOut), 0x3u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSetEventFlag", evf, 0x4u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelPollEventFlag", evf, 0x5u, 0x20u, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 0x7u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferEventFlagStatus", evf, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 52u);
    EXPECT_EQ(m.read_u32(kInfo + 40), 0x3u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 0x2u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelClearEventFlag", evf, 0xffffffffu), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSetEventFlag", evf, 0x1u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelClearEventFlag", evf, 0x2u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferEventFlagStatus", evf, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 0x2u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelEventFlag", evf, 0xcu, kOut), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferEventFlagStatus", evf, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 0xcu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteEventFlag", evf), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteEventFlag", evf), 0x8002019au);

    // Mutexes.
    m.write_block(kName, "mutex", 6);
    const uint32_t mtx = f.call("ThreadManForUser", "sceKernelCreateMutex", kName, 0u, 0u);
    EXPECT_TRUE(mtx >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelLockMutex", mtx, 1u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelTryLockMutex", mtx, 1u), 0x800201c8u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelUnlockMutex", mtx, 2u), 0x800201bdu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferMutexStatus", mtx, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 1u);
    EXPECT_EQ(m.read_u32(kInfo + 48), f.call("ThreadManForUser", "sceKernelGetThreadId"));
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelUnlockMutex", mtx, 1u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelUnlockMutex", mtx, 1u), 0x800201c5u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteMutex", mtx), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteMutex", mtx), 0x800201c3u);

    const uint32_t rmtx = f.call("ThreadManForUser", "sceKernelCreateMutex", kName, 0x200u, 1u);
    EXPECT_TRUE(rmtx >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelLockMutex", rmtx, 2u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferMutexStatus", rmtx, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 3u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelUnlockMutex", rmtx, 3u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteMutex", rmtx), 0u);
}

void lwmutex_tests(TmFixture& f) {
    auto& m = f.mem;
    m.write_block(kName, "lw", 3);
    for (uint32_t off = 0; off < 32; off += 4) m.write_u32(kWork + off, 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCreateLwMutex", kWork, kName, 0x200u, 0u, 0u), 0u);
    const uint32_t uid = m.read_u32(kWork + 16);
    EXPECT_TRUE(uid >= 1u);
    EXPECT_EQ(m.read_u32(kWork + 0), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "_sceKernelLockLwMutex", kWork, 2u), 0u);
    EXPECT_EQ(m.read_u32(kWork + 0), 2u);
    EXPECT_EQ(m.read_u32(kWork + 4), f.call("ThreadManForUser", "sceKernelGetThreadId"));
    EXPECT_EQ(f.call("ThreadManForUser", "_sceKernelTryLockLwMutex", kWork, 1u), 0u);
    EXPECT_EQ(m.read_u32(kWork + 0), 3u);
    EXPECT_EQ(f.call("ThreadManForUser", "_sceKernelUnlockLwMutex", kWork, 2u), 0u);
    EXPECT_EQ(m.read_u32(kWork + 0), 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "_sceKernelUnlockLwMutex", kWork, 2u), 0x800201ceu);
    EXPECT_EQ(f.call("ThreadManForUser", "_sceKernelUnlockLwMutex", kWork, 1u), 0u);
    EXPECT_EQ(m.read_u32(kWork + 0), 0u);
    EXPECT_EQ(m.read_u32(kWork + 4), 0u);
    m.write_u32(kInfo, 64u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferLwMutexStatusByID", uid, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 40), uid);
    EXPECT_EQ(m.read_u32(kInfo + 44), kWork);
    EXPECT_EQ(m.read_u32(kInfo + 52), 0u);

    // Kernel_Library LwMutex exports operate on the same workarea state.
    const uint32_t klock = f.call("Kernel_Library", "sceKernelLockLwMutex", kWork, 1u);
    EXPECT_EQ(klock, 0u);
    EXPECT_EQ(m.read_u32(kWork + 0), 1u);
    const uint32_t kstat = f.call("Kernel_Library", "sceKernelReferLwMutexStatus", kWork, kInfo);
    EXPECT_EQ(kstat, 0u);
    EXPECT_EQ(m.read_u32(kInfo + 52), 1u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelUnlockLwMutex", kWork, 1u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteLwMutex", kWork), 0u);
    EXPECT_EQ(m.read_u32(kWork + 16), 0xffffffffu);
    EXPECT_EQ(f.call("ThreadManForUser", "_sceKernelLockLwMutex", kWork, 1u), 0x800201cau);
}

void timer_alarm_tests(TmFixture& f) {
    auto& m = f.mem;
    m.write_block(kName, "vtimer", 7);
    const uint32_t vt = f.call("ThreadManForUser", "sceKernelCreateVTimer", kName);
    EXPECT_TRUE(vt >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelStartVTimer", vt), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelGetVTimerTimeWide", vt) & 0x80000000u, 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSetVTimerTimeWide", vt, 0u, 5000u, 0u) & 0x80000000u, 0u);
    const uint32_t lo = f.call("ThreadManForUser", "sceKernelGetVTimerTimeWide", vt);
    EXPECT_TRUE(lo >= 5000u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelStopVTimer", vt), 1u); // it was running
    m.write_u32(kInfo, 72u);
    m.write_u32(kClock, 123456u);
    m.write_u32(kClock + 4, 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSetVTimerHandler", vt, kClock, 0x0890cafeu, 0x77u), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferVTimerStatus", vt, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 72u);
    EXPECT_EQ(m.read_u32(kInfo + 36), 0u); // stopped
    EXPECT_EQ(m.read_u32(kInfo + 64), 0x0890cafeu);
    EXPECT_EQ(m.read_u32(kInfo + 68), 0x77u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelVTimerHandler", vt), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferVTimerStatus", vt, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 64), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteVTimer", vt), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteVTimer", vt), 0x800201beu);

    const uint32_t alarm = f.call("ThreadManForUser", "sceKernelSetAlarm", 1000000u, 0x0890abcd, 0x1234u);
    EXPECT_TRUE(alarm >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferAlarmStatus", alarm, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 20u);
    EXPECT_EQ(m.read_u32(kInfo + 12), 0x0890abcdu);
    EXPECT_EQ(m.read_u32(kInfo + 16), 0x1234u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelAlarm", alarm), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelAlarm", alarm), 0x8002019fu);
    m.write_u32(kClock, 500000u);
    m.write_u32(kClock + 4, 0u);
    const uint32_t salarm = f.call("ThreadManForUser", "sceKernelSetSysClockAlarm", kClock, 0x0890abce, 0x99u);
    EXPECT_TRUE(salarm >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelAlarm", salarm), 0u);
}

void pool_mbx_tests(TmFixture& f) {
    auto& m = f.mem;
    m.write_u32(kInfo, 56u);
    // The amounts by which the PSP's menu shifts its modules are always the same.
    m.write_block(kName, "SceVshRandomTopPadding", 23);
    for (const uint32_t size : {0x100u, 0x400u}) {
        const uint32_t padding = f.call("ThreadManForUser", "sceKernelCreateFpl", kName, 2u, 0u, size, 1u);
        EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferFplStatus", padding, kInfo), 0u);
        EXPECT_EQ(m.read_u32(kInfo + 40u), 0x300u);
        EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteFpl", padding), 0u);
    }
    m.write_block(kName, "fpl", 4);
    const uint32_t fpl = f.call("ThreadManForUser", "sceKernelCreateFpl", kName, 2u, 0u, 0x100u, 2u);
    EXPECT_TRUE(fpl >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelAllocateFpl", fpl, kOut), 0u);
    const uint32_t b1 = m.read_u32(kOut);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelAllocateFpl", fpl, kOut), 0u);
    const uint32_t b2 = m.read_u32(kOut);
    EXPECT_TRUE(b1 != b2);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelAllocateFpl", fpl, kOut), 0x80020190u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelFreeFpl", fpl, b1), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelFreeFpl", fpl, b1), 0x800201b6u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferFplStatus", fpl, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 56u);
    EXPECT_EQ(m.read_u32(kInfo + 40), 0x100u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 2u);
    EXPECT_EQ(m.read_u32(kInfo + 48), 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelFpl", fpl, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 0u); // nobody was waiting
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteFpl", fpl), 0u);

    m.write_block(kName, "vpl", 4);
    const uint32_t vpl = f.call("ThreadManForUser", "sceKernelCreateVpl", kName, 2u, 0u, 0x100u);
    EXPECT_TRUE(vpl >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelAllocateVpl", vpl, 0x40u, kOut), 0u);
    const uint32_t p1 = m.read_u32(kOut);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelAllocateVpl", vpl, 0x40u, kOut), 0u);
    const uint32_t p2 = m.read_u32(kOut);
    // Blocks come from the end of the pool and have an 8-byte header.
    EXPECT_EQ(p2, p1 - 0x48u);
    const auto free_bytes = [&] {
        m.write_u32(kInfo, 52u);
        EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferVplStatus", vpl, kInfo), 0u);
        EXPECT_EQ(m.read_u32(kInfo + 40), 0xe0u);
        return m.read_u32(kInfo + 44);
    };
    EXPECT_EQ(free_bytes(), 0x50u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelFreeVpl", vpl, p1), 0u);
    EXPECT_EQ(free_bytes(), 0x98u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelFreeVpl", vpl, p2), 0u);
    EXPECT_EQ(free_bytes(), 0xe0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelAllocateVpl", vpl, 0xd8u, kOut), 0u);
    EXPECT_EQ(free_bytes(), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelVpl", vpl, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteVpl", vpl), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteVpl", vpl), 0x8002019cu);

    m.write_block(kName, "mbx", 4);
    const uint32_t mbx = f.call("ThreadManForUser", "sceKernelCreateMbx", kName, 0u);
    EXPECT_TRUE(mbx >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelPollMbx", mbx, kOut), 0x800201b2u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSendMbx", mbx, 0x0890bbbbu), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelSendMbx", mbx, 0x0890ccccu), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferMbxStatus", mbx, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 52u);
    EXPECT_EQ(m.read_u32(kInfo + 44), 2u);
    EXPECT_EQ(m.read_u32(kInfo + 48), 0x0890bbbbu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReceiveMbx", mbx, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 0x0890bbbbu);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelCancelReceiveMbx", mbx, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteMbx", mbx), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteMbx", mbx), 0x8002019bu);

    m.write_block(kName, "teh", 4);
    const uint32_t teh = f.call("ThreadManForUser", "sceKernelRegisterThreadEventHandler", kName, 0u,
                                0x0fu, 0x0890dddd, 0x42u);
    EXPECT_TRUE(teh >= 1u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReferThreadEventHandlerStatus", teh, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 36), 0u);
    EXPECT_EQ(m.read_u32(kInfo + 40), 0x0fu);
    EXPECT_EQ(m.read_u32(kInfo + 44), 0x0890ddddu);
    EXPECT_EQ(m.read_u32(kInfo + 48), 0x42u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReleaseThreadEventHandler", teh), 0u);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelReleaseThreadEventHandler", teh), 0x800201a0u);
}

void interrupt_tests(TmFixture& f) {
    auto& m = f.mem;
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelIsCpuIntrEnable"), 1u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelCpuSuspendIntr"), 1u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelIsCpuIntrEnable"), 0u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelIsCpuIntrSuspended", 0u), 1u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelCpuSuspendIntr"), 0u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelCpuResumeIntr", 1u), 0u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelIsCpuIntrEnable"), 1u);
    EXPECT_EQ(f.call("Kernel_Library", "sceKernelIsCpuIntrSuspended", 1u), 0u);

    // InterruptManagerForKernel aliases resolve to the same real handlers.
    const auto* kl_suspend = f.entry("Kernel_Library", "sceKernelCpuSuspendIntr");
    const auto* imk_suspend = f.entry("InterruptManagerForKernel", "sceKernelCpuSuspendIntr");
    EXPECT_TRUE(kl_suspend && imk_suspend && kl_suspend->handler == imk_suspend->handler);
    EXPECT_EQ(f.call("InterruptManagerForKernel", "sceKernelGetThreadId"),
              f.call("ThreadManForUser", "sceKernelGetThreadId"));
    const auto* kl_tid = f.entry("Kernel_Library", "sceKernelGetThreadId");
    const auto* imk_tid = f.entry("InterruptManagerForKernel", "sceKernelGetThreadId");
    EXPECT_TRUE(kl_tid && imk_tid && kl_tid->handler == imk_tid->handler);

    // Sub-interrupt table.
    EXPECT_EQ(f.call("InterruptManager", "sceKernelRegisterSubIntrHandler", 30u, 2u, 0x0890beefu, 0x55u), 0u);
    EXPECT_EQ(f.call("InterruptManager", "QueryIntrHandlerInfo", 30u, 2u, kInfo), 0x80020001u); // always fails
    EXPECT_EQ(f.call("InterruptManager", "sceKernelSuspendSubIntr", 30u, 2u), 0u);
    EXPECT_EQ(f.call("InterruptManager", "sceKernelIsSubInterruptOccurred", 30u, 2u), 0u);
    EXPECT_EQ(f.call("InterruptManager", "sceKernelResumeSubIntr", 30u, 2u), 0u);
    EXPECT_EQ(f.call("InterruptManager", "sceKernelDisableSubIntr", 30u, 2u), 0u);
    EXPECT_EQ(f.call("InterruptManager", "sceKernelEnableSubIntr", 30u, 2u), 0u);
    EXPECT_EQ(f.call("InterruptManager", "sceKernelReleaseSubIntrHandler", 30u, 2u), 0u);
    EXPECT_EQ(f.call("InterruptManagerForKernel", "sceKernelCallSubIntrHandler", 30u, 2u), 0x80020068u);

    // Top-level interrupt handler registration via InterruptManagerForKernel.
    EXPECT_EQ(f.call("InterruptManagerForKernel", "sceKernelRegisterIntrHandler", 4u, 0u, 0x0890c0deu, 0x66u), 0u);
    EXPECT_EQ(f.call("InterruptManagerForKernel", "sceKernelDisableIntr", 4u), 0u);
    EXPECT_EQ(f.call("InterruptManagerForKernel", "sceKernelEnableIntr", 4u), 0u);
    EXPECT_EQ(f.call("InterruptManagerForKernel", "sceKernelReleaseIntrHandler", 4u), 0u);
    const char* const stack = "sceKernelRegisterUserSpaceIntrStack";
    EXPECT_EQ(f.call("InterruptManager", stack, 0x08950000u, 0x1000u), 0x80000104u);
    EXPECT_EQ(f.call("InterruptManager", stack, 0x88950000u, 0x2000u), 0x8002006Cu);
    EXPECT_EQ(f.call("InterruptManager", stack, 0x08950000u, 0x2000u), 0u);
    EXPECT_EQ(f.call("InterruptManager", stack, 0x08950000u, 0x2000u), 0x8002006Du);
    EXPECT_EQ(f.call("InterruptManagerForKernel", "sceKernelIsIntrContext"), 0u);

    // Error codes as recorded on hardware (pspautotests intr/registersub, releasesub, enablesub).
    constexpr uint32_t kIllegalCode = 0x80020065u, kTaken = 0x80020067u, kNotFound = 0x80020068u;
    const auto sub = [&](const char* name, uint32_t intr, uint32_t number, uint32_t handler = 0u) {
        return f.call("InterruptManager", name, intr, number, handler, 0u);
    };
    const char* const reg = "sceKernelRegisterSubIntrHandler";
    const char* const release = "sceKernelReleaseSubIntrHandler";
    EXPECT_EQ(sub(reg, 0xffffffffu, 0u, 0x08900000u), kIllegalCode);
    EXPECT_EQ(sub(reg, 0u, 0u, 0x08900000u), kNotFound);
    EXPECT_EQ(sub(reg, 4u, 0u, 0x08900000u), kIllegalCode);
    EXPECT_EQ(sub(release, 4u, 0u), kNotFound);
    EXPECT_EQ(sub(reg, 67u, 0u, 0x08900000u), kIllegalCode);
    EXPECT_EQ(sub(reg, 30u, 16u, 0x08900000u), kIllegalCode);
    EXPECT_EQ(sub(reg, 30u, 18u, 0x08900000u), kTaken);
    EXPECT_EQ(sub(release, 30u, 18u), kNotFound);
    EXPECT_EQ(sub(release, 30u, 32u), kIllegalCode);
    EXPECT_EQ(sub(reg, 30u, 1u, 0u), 0u); // accepted, but nothing is registered
    EXPECT_EQ(sub(release, 30u, 1u), kNotFound);
    EXPECT_EQ(sub(reg, 30u, 1u, 0x08900000u), 0u);
    EXPECT_EQ(sub(reg, 30u, 1u, 0x08900000u), kTaken);
    EXPECT_EQ(sub(release, 30u, 1u), 0u);
    EXPECT_EQ(sub(release, 30u, 1u), kNotFound);
    EXPECT_EQ(sub("sceKernelEnableSubIntr", 70u, 1u), kIllegalCode);
    EXPECT_EQ(sub("sceKernelEnableSubIntr", 30u, 70u), kIllegalCode);
    EXPECT_EQ(sub("sceKernelEnableSubIntr", 30u, 3u), 0u);
    EXPECT_EQ(sub("sceKernelDisableSubIntr", 30u, 3u), 0u);
}

void utility_tests(TmFixture& f) {
    auto& m = f.mem;
    // Modules can be loaded once.
    EXPECT_EQ(f.call("sceUtility", "sceUtilityLoadModule", 0x0300u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityLoadModule", 0x0300u), 0x80111102u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityUnloadModule", 0x0300u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityUnloadModule", 0x0300u), 0x80111103u);
    // Those for the network show up in the list of modules.
    const auto modules = [&] {
        EXPECT_EQ(f.call("ModuleMgrForUser", "sceKernelGetModuleIdList", kOut, 4u, kOut + 4u), 0u);
        return m.read_u32(kOut + 4u);
    };
    const uint32_t modules_before = modules();
    EXPECT_EQ(f.call("sceUtility", "sceUtilityLoadNetModule", 1u), 0u);
    EXPECT_EQ(modules(), modules_before + 2u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityLoadNetModule", 2u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityLoadNetModule", 2u), 0u);
    EXPECT_EQ(modules(), modules_before + 7u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityUnloadNetModule", 2u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityUnloadNetModule", 1u), 0u);
    EXPECT_EQ(modules(), modules_before);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityLoadAvModule", 1u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityUnloadAvModule", 1u), 0u);
    // Sound and video are in the same list, with errors of their own. Some need others.
    const auto module = [&](const char* name, uint32_t number) { return f.call("sceUtility", name, number); };
    EXPECT_EQ(module("sceUtilityLoadModule", 0x302u), 0x8002013cu); // ATRAC3+ without AVCODEC
    EXPECT_EQ(module("sceUtilityLoadAvModule", 2u), 0x8002013cu);
    EXPECT_EQ(module("sceUtilityUnloadModule", 0x302u), 0x80111103u); // and it was not loaded
    EXPECT_EQ(module("sceUtilityUnloadAvModule", 2u), 0x80110f03u);
    EXPECT_EQ(module("sceUtilityLoadAvModule", 0u), 0u); // AVCODEC from the one, the others from the other
    for (const uint32_t number : {0x302u, 0x303u, 0x308u}) {
        EXPECT_EQ(module("sceUtilityLoadModule", number), 0u);
        EXPECT_EQ(module("sceUtilityLoadModule", number), 0x80111102u); // stays loaded after the error
        EXPECT_EQ(module("sceUtilityUnloadModule", number), 0u);
    }
    EXPECT_EQ(module("sceUtilityUnloadAvModule", 0u), 0u);
    EXPECT_EQ(module("sceUtilityLoadModule", 0x300u), 0u); // the other way round; MP4 has no number there
    for (const uint32_t number : {2u, 3u}) {
        EXPECT_EQ(module("sceUtilityLoadAvModule", number), 0u);
        EXPECT_EQ(module("sceUtilityUnloadAvModule", number), 0u);
    }
    EXPECT_EQ(module("sceUtilityUnloadModule", 0x300u), 0u);
    EXPECT_EQ(module("sceUtilityLoadAvModule", 0u), 0u);
    EXPECT_EQ(module("sceUtilityLoadAvModule", 0u), 0x80110f02u);
    EXPECT_EQ(module("sceUtilityLoadModule", 0x300u), 0x80111102u);
    EXPECT_EQ(module("sceUtilityLoadModule", 0x302u), 0u);
    EXPECT_EQ(module("sceUtilityUnloadAvModule", 2u), 0u);
    EXPECT_EQ(module("sceUtilityUnloadAvModule", 2u), 0x80110f03u);
    EXPECT_EQ(module("sceUtilityUnloadModule", 0x300u), 0u);
    EXPECT_EQ(module("sceUtilityLoadAvModule", 8u), 0x80110f01u);
    EXPECT_EQ(module("sceUtilityUnloadAvModule", 8u), 0x80110f01u);
    EXPECT_EQ(module("sceUtilityLoadModule", 0x309u), 0x80111101u);
    EXPECT_EQ(module("sceUtilityUnloadModule", 0x309u), 0x80111101u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityLoadUsbModule", 1u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityUnloadUsbModule", 1u), 0u);

    // System parameter overrides.
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetSystemParamInt", 8u, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 1u);
    // Programs can only change the channel and the saving of power (PPSSPP and JPCSP), and no text (JPCSP).
    EXPECT_EQ(f.call("sceUtility", "sceUtilitySetSystemParamInt", 8u, 5u), 0x80110103u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetSystemParamInt", 8u, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 1u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilitySetSystemParamInt", 2u, 5u), 0x80110104u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilitySetSystemParamInt", 2u, 6u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetSystemParamInt", 2u, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), 6u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilitySetSystemParamInt", 2u, 0u), 0u);
    m.write_block(kOut, "Zed", 4);
    EXPECT_EQ(f.call("sceUtility", "sceUtilitySetSystemParamString", 1u, kOut), 0x80110103u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetSystemParamString", 1u, 0x08935000u, 32u), 0u);
    EXPECT_TRUE(m.read_cstr(0x08935000u) != std::string("Zed"));
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetSystemParamString", 1u, 0x08935040u, 3u), 0x80110102u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetSystemParamString", 2u, 0x08935040u, 32u), 0x80110103u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetSystemParamInt", 1u, kOut), 0x80110103u);

    // Offline network parameters.
    EXPECT_EQ(f.call("sceUtility", "sceUtilityCheckNetParam", 0u), 0u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityCheckNetParam", 1u), 0x80110601u);
    EXPECT_EQ(f.call("sceUtility", "sceUtilityGetNetParam", 1u), 0x80110601u);
}

void io_kernel_alias_tests() {
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("anypsp-iokernel-test-" + std::to_string(suffix));
    anypsp::prx::set_vfs_root(root.string());

    TmFixture f;
    auto& m = f.mem;
    constexpr uint32_t path = 0x08900000u, buf = 0x08901000u;
    m.write_block(path, "ms0:/kernel.txt", 15);
    m.write_block(buf, "hello", 5);

    m.write_block(0x08900040u, "ms0:/sub", 8);
    const uint32_t mkdir = f.call("IoFileMgrForKernel", "sceIoMkdir", 0x08900040u);
    EXPECT_EQ(mkdir, 0u);

    m.write_block(path, "ms0:/kernel.txt", 15);
    const uint32_t fd = f.call("IoFileMgrForKernel", "sceIoOpen", path, 0x603u);
    EXPECT_TRUE(fd >= 1u && fd < 0x80000000u);
    EXPECT_EQ(f.call("IoFileMgrForKernel", "sceIoWrite", fd, buf, 5u), 5u);
    EXPECT_EQ(f.call("IoFileMgrForKernel", "sceIoLseek32", fd, 0u, 0u), 0u);
    m.write_block(buf, "XXXXX", 5);
    EXPECT_EQ(f.call("IoFileMgrForKernel", "sceIoRead", fd, buf, 5u), 5u);
    EXPECT_EQ(m.read_cstr(buf, 5), std::string("hello"));
    EXPECT_EQ(f.call("IoFileMgrForKernel", "sceIoClose", fd), 0u);

    // IoFileMgrForKernel aliases share handlers with IoFileMgrForUser.
    const auto* user_open = f.entry("IoFileMgrForUser", "sceIoOpen");
    const auto* kern_open = f.entry("IoFileMgrForKernel", "sceIoOpen");
    EXPECT_TRUE(user_open && kern_open && user_open->handler == kern_open->handler);
    const auto* user_read = f.entry("IoFileMgrForUser", "sceIoRead");
    const auto* kern_read = f.entry("IoFileMgrForKernel", "sceIoRead");
    EXPECT_TRUE(user_read && kern_read && user_read->handler == kern_read->handler);

    m.write_block(path, "ms0:/kernel.txt", 15);
    EXPECT_EQ(f.call("IoFileMgrForKernel", "sceIoRemove", path), 0u);
    m.write_block(path, "ms0:/sub\0", 9);
    EXPECT_EQ(f.call("IoFileMgrForKernel", "sceIoRmdir", path), 0u);
    std::error_code ec;
    fs::remove_all(root, ec);
}

void kernel_heap_query_tests(TmFixture& f) {
    auto& m = f.mem;
    const char* const lib = "SysMemForKernel";
    const auto by_nid = [&](uint32_t nid, uint32_t a, uint32_t b, uint32_t c = 0, uint32_t d = 0) {
        f.ctx.r[4] = a, f.ctx.r[5] = b, f.ctx.r[6] = c, f.ctx.r[7] = d;
        f.nids.lookup(lib, nid)->handler(&f.ctx);
        return f.ctx.r[2];
    };
    constexpr uint32_t kHeapInfo = 0x79BD1975u, kBlockInfo = 0x476B244Fu, kIds = 0xF5228C40u;
    m.write_block(kName, "drivers", 8);
    const uint32_t heap = f.call(lib, "sceKernelCreateHeap", 1u, 0x1000u, 1u, kName);
    const uint32_t piece = f.call(lib, "sceKernelAllocHeapMemory", heap, 0x100u);
    EXPECT_TRUE(piece != 0u);
    m.write_u32(kInfo, 60u);
    EXPECT_EQ(by_nid(kHeapInfo, heap, kInfo), 0x80020001u);
    m.write_u32(kInfo, 128u);
    EXPECT_EQ(by_nid(kHeapInfo, heap, kInfo), 0u);
    EXPECT_EQ(m.read_u32(kInfo), 68u);
    EXPECT_EQ(m.read_cstr(kInfo + 4), std::string("drivers"));
    EXPECT_EQ(m.read_u32(kInfo + 40), 1u); // it may grow
    EXPECT_EQ(m.read_u32(kInfo + 44), 0x1000u);
    EXPECT_EQ(m.read_u32(kInfo + 52), 0xF00u);
    EXPECT_EQ(m.read_u32(kInfo + 56), 0xF00u);
    EXPECT_EQ(m.read_u32(kInfo + 60), 1u);
    const uint32_t block = m.read_u32(kInfo + 64);
    m.write_u32(kInfo, 128u);
    EXPECT_EQ(by_nid(kBlockInfo, block + 4u, kInfo), 0x800200DEu);
    EXPECT_EQ(by_nid(kBlockInfo, block, kInfo), 2u);
    EXPECT_EQ(m.read_u32(kInfo), 40u);
    EXPECT_EQ(m.read_u32(kInfo + 8), 0x100u);
    EXPECT_EQ(m.read_u32(kInfo + 12), 0xF00u);
    EXPECT_EQ(m.read_u32(kInfo + 24), piece | 1u);
    EXPECT_EQ(m.read_u32(kInfo + 28), 0x100u);

    // By the number of every firmware it is the heap's free memory, not the partition's.
    EXPECT_EQ(by_nid(0x01810023u, heap, 0u), 0xF00u);
    EXPECT_EQ(by_nid(0xA823047Eu, heap, 0u), 0xF00u);

    EXPECT_EQ(by_nid(kIds, 3u, kWork, 8u, kOut), 0x800201BBu);
    const uint32_t count = by_nid(kIds, 0u, kWork, 256u, kOut);
    EXPECT_TRUE(count >= 1u && count <= 256u);
    EXPECT_EQ(m.read_u32(kWork + (count - 1u) * 4u), heap);
    EXPECT_EQ(m.read_u32(kOut), count);
    EXPECT_EQ(by_nid(kIds, 0u, kWork, 0u, kOut), 0u);
    EXPECT_EQ(m.read_u32(kOut), count);
    EXPECT_EQ(f.call(lib, "sceKernelDeleteHeap", heap), 0u);
}

constexpr uint32_t kDriverMain = 0x08900000u, kOnTimer = 0x08900100u, kOnSubInterrupt = 0x08900200u, kOnStack = 0x08900300u;
const anypsp::nid::NidRegistry* g_driver_nids = nullptr;
std::vector<std::array<uint32_t, 3>> g_timer_calls;
std::array<uint32_t, 3> g_sub_interrupt{};
uint32_t g_outer_stack = 0;

uint32_t driver_call(anypsp::CpuContext* ctx, const char* lib, const char* name, const std::vector<uint32_t>& args) {
    const auto* const entry = g_driver_nids->lookup(lib, anypsp::nid::compute_nid(name));
    EXPECT_TRUE(entry && entry->handler);
    if (!entry || !entry->handler) return 0xFFFFFFFFu;
    for (size_t i = 0; i < args.size(); ++i) ctx->r[4 + i] = args[i];
    entry->handler(ctx);
    return ctx->r[2];
}

void on_timer(anypsp::CpuContext* ctx) {
    g_timer_calls.push_back({ctx->r[4], ctx->r[5], ctx->r[6]});
    ctx->r[2] = g_timer_calls.size() < 3u ? 0xFFFFFFFFu : 0u; // the third one stops the timer
}
void on_sub_interrupt(anypsp::CpuContext* ctx) {
    g_sub_interrupt = {ctx->r[4], ctx->r[5], ctx->r[6]};
    ctx->r[2] = 321u;
}
void on_stack(anypsp::CpuContext* ctx) {
    EXPECT_EQ(ctx->r[4], 5u);
    EXPECT_TRUE(ctx->r[29] < g_outer_stack - 0x1000u || ctx->r[29] > g_outer_stack + 0x1000u);
    ctx->r[2] = 77u;
}

void driver_main(anypsp::CpuContext* ctx) {
    auto& m = *ctx->mem;
    const auto timer = [&](const char* name, const std::vector<uint32_t>& args) { return driver_call(ctx, "SysTimerForKernel", name, args); };
    const auto wait = [&](uint32_t us) { driver_call(ctx, "ThreadManForUser", "sceKernelDelayThread", {us}); };
    const auto count = [&](uint32_t id) {
        EXPECT_EQ(timer("sceSTimerGetCount", {id, kOut}), 0u);
        return m.read_u32(kOut);
    };
    anypsp::host_clock_only_waits(); // so the times below are exact
    const uint32_t id = timer("sceSTimerAlloc", {});
    EXPECT_EQ(id, 0x00352341u << 2);
    EXPECT_EQ(timer("sceSTimerStartCount", {id + 4u}), 0x80020097u);
    uint64_t start = anypsp::host_now_us();
    EXPECT_EQ(timer("sceSTimerStartCount", {id}), 0u);
    EXPECT_EQ(timer("sceSTimerStartCount", {id}), 0x8002009Au);
    EXPECT_EQ(timer("sceSTimerSetPrscl", {id, 1u, 48u}), 0x8002009Au);
    wait(1000u);
    EXPECT_EQ(count(id), static_cast<uint32_t>(anypsp::host_now_us() - start) * 48u);
    EXPECT_EQ(timer("sceSTimerStopCount", {id}), 0u);
    const uint32_t stopped = count(id);
    EXPECT_TRUE(stopped >= 48000u);
    wait(1000u);
    EXPECT_EQ(count(id), stopped);
    EXPECT_EQ(timer("sceSTimerResetCount", {id}), 0u);
    EXPECT_EQ(count(id), 0u);

    EXPECT_EQ(timer("sceSTimerSetPrscl", {id, 1u, 11u}), 0x80020099u);
    EXPECT_EQ(timer("sceSTimerSetPrscl", {id, 0u, 11u}), 0x80020099u);
    EXPECT_EQ(timer("sceSTimerSetPrscl", {id, 1u, 48u}), 0u); // once per microsecond
    EXPECT_EQ(timer("sceSTimerSetHandler", {id, 1000u, kOnTimer, 0x1234u}), 0u);
    wait(3000u);
    EXPECT_TRUE(g_timer_calls.empty()); // not started yet
    EXPECT_EQ(timer("sceSTimerStartCount", {id}), 0u);
    wait(10000u);
    EXPECT_EQ(g_timer_calls.size(), 3u);
    for (uint32_t i = 0; i < g_timer_calls.size(); ++i) {
        EXPECT_EQ(g_timer_calls[i][0], id);
        EXPECT_TRUE(g_timer_calls[i][1] >= 1000u * (i + 1u) && g_timer_calls[i][1] < 1000u * (i + 2u));
        EXPECT_EQ(g_timer_calls[i][2], 0x1234u);
    }
    EXPECT_EQ(timer("sceSTimerSetHandler", {id, 0u, 0u, 0u}), 0u);

    std::array<uint32_t, 3> others{};
    for (uint32_t& other : others) other = timer("sceSTimerAlloc", {});
    EXPECT_EQ(others[0], ((0x00352341u + 7u) << 2) | 1u);
    EXPECT_EQ(timer("sceSTimerAlloc", {}), 0x80020096u); // there are four
    EXPECT_EQ(timer("sceSTimerFree", {id}), 0u);
    EXPECT_EQ(timer("sceSTimerFree", {id}), 0x80020097u);
    for (const uint32_t other : others) EXPECT_EQ(timer("sceSTimerFree", {other}), 0u);

    driver_call(ctx, "InterruptManager", "sceKernelRegisterSubIntrHandler", {30u, 5u, kOnSubInterrupt, 0x55u});
    EXPECT_EQ(driver_call(ctx, "InterruptManagerForKernel", "sceKernelCallSubIntrHandler", {30u, 5u, 7u, 9u}), 321u);
    EXPECT_TRUE((g_sub_interrupt == std::array<uint32_t, 3>{7u, 0x55u, 9u}));

    g_outer_stack = ctx->r[29];
    EXPECT_EQ(driver_call(ctx, "ThreadManForKernel", "sceKernelExtendKernelStack", {0u, kOnStack, 5u}), 77u);
    EXPECT_EQ(ctx->r[29], g_outer_stack);
    EXPECT_EQ(driver_call(ctx, "ThreadManForUser", "sceKernelReferThreadProfiler", {}), 0u);
    EXPECT_EQ(driver_call(ctx, "InitForKernel", "sceKernelApplicationType", {}), 0x200u);
    anypsp::host_clock_resume();
    driver_call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {6u});
}

/// What only drivers call, in a running program.
void driver_tests() {
    TmFixture f;
    g_driver_nids = &f.nids;
    anypsp::DispatchTable table;
    table.register_function(kDriverMain, &driver_main);
    table.register_function(kOnTimer, &on_timer);
    table.register_function(kOnSubInterrupt, &on_sub_interrupt);
    table.register_function(kOnStack, &on_stack);
    f.ctx.nids = &f.nids;
    f.ctx.dispatch_table = &table;
    f.ctx.r[29] = 0x09FFFF00u;
    EXPECT_EQ(anypsp::prx::run_guest_main(&f.ctx, kDriverMain, {.image_end = 0x08A00000u}), 6);
    g_driver_nids = nullptr;
}

} // namespace

void run_threadman_and_utility_tests() {
    TmFixture f;
    thread_tests(f);
    sync_tests(f);
    lwmutex_tests(f);
    timer_alarm_tests(f);
    pool_mbx_tests(f);
    interrupt_tests(f);
    utility_tests(f);
    io_kernel_alias_tests();
    kernel_heap_query_tests(f);
    driver_tests();
}
