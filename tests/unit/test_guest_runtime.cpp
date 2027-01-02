#include "gpu/ge_parser.hpp"
#include "gpu/software_rasterizer.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/load_exec.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "libs/prx/sceUtility/dialog_screen.hpp"
#include "recompiler/cfg.hpp"
#include "recompiler/emitter.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/code_recorder.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/fpu.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"
#include "runtime/interpreter.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <thread>
#include <string>
#include <vector>

// Behavior that only shows up when whole programs run: guest threads, calling
// convention, control flow translation and drawing into guest VRAM.

namespace {

using anypsp::CpuContext;

anypsp::nid::NidRegistry* g_nids = nullptr;
std::string g_order;

uint32_t call(CpuContext* ctx, const char* lib, const char* name, std::vector<uint32_t> args = {}) {
    const auto* e = g_nids->lookup(lib, anypsp::nid::compute_nid(name));
    EXPECT_TRUE(e && e->handler);
    if (!e || !e->handler) return 0xffffffffu;
    for (size_t i = 0; i < args.size(); ++i) ctx->r[4 + i] = args[i];
    e->handler(ctx);
    return ctx->r[2];
}
uint32_t kernel(CpuContext* ctx, const char* name, std::vector<uint32_t> args = {}) {
    return call(ctx, "ThreadManForUser", name, std::move(args));
}

constexpr uint32_t kRoot = 0x08900000u, kMain = 0x08900100u, kHigh = 0x08900200u, kLow = 0x08900300u,
                   kExits = 0x08900400u, kCallback = 0x08900500u, kSleeper = 0x08900600u, kAlarm = 0x08900700u,
                   kLocker = 0x08900800u, kGreedy = 0x08900900u, kDeep = 0x08900A00u, kStorage = 0x08900B00u,
                   kEvent = 0x08900C00u, kSleep = 0x08900D00u;
constexpr uint32_t kNameAddr = 0x08910000u, kScratch = 0x08911000u;
uint32_t g_sema = 0, g_callback = 0, g_callback_sum = 0, g_alarms = 0;

uint32_t start(CpuContext* ctx, uint32_t entry, uint32_t priority, uint32_t arglen = 0, uint32_t argp = 0) {
    const uint32_t id = kernel(ctx, "sceKernelCreateThread", {kNameAddr, entry, priority, 0x1000u, 0u, 0u});
    EXPECT_TRUE(id < 0x80000000u);
    EXPECT_EQ(kernel(ctx, "sceKernelStartThread", {id, arglen, argp}), 0u);
    return id;
}

void high_thread(CpuContext* ctx) {
    g_order += "h";
    EXPECT_EQ(kernel(ctx, "sceKernelWaitSema", {g_sema, 1u, 0u}), 0u);
    g_order += "H";
    ctx->r[2] = 7u; // returned value becomes the exit status
}
void low_thread(CpuContext* ctx) {
    EXPECT_EQ(ctx->r[4], 4u);
    EXPECT_EQ(ctx->mem->read_u32(ctx->r[5]), 0x1234u); // copied before the caller changed it
    g_order += "l";
    ctx->r[2] = 0;
}
void exiting_thread(CpuContext* ctx) {
    kernel(ctx, "sceKernelExitThread", {42u});
    g_order += "!"; // sceKernelExitThread must not return
}
void callback_thread(CpuContext* ctx) {
    g_callback = kernel(ctx, "sceKernelCreateCallback", {kNameAddr, kCallback, 5u});
    EXPECT_EQ(kernel(ctx, "sceKernelSleepThreadCB"), 0u);
    ctx->r[2] = 0;
}
void on_callback(CpuContext* ctx) {
    g_callback_sum += ctx->r[5] * 10u + ctx->r[6];
    ctx->r[2] = 0;
}
void locker_thread(CpuContext* ctx) {
    EXPECT_EQ(call(ctx, "scePower", "scePowerVolatileMemLock", {0u, kScratch, 0u}), 0u);
    EXPECT_EQ(ctx->mem->read_u32(kScratch), 0x08400000u);
    g_order += "v";
    ctx->r[2] = call(ctx, "scePower", "scePowerVolatileMemUnlock", {0u});
}
/// Calls itself until the thread's stack is nearly full.
uint32_t g_deepest = 0;
void deep_thread(CpuContext* ctx) {
    ctx->r[29] -= 32u;
    if (ctx->r[29] > g_deepest) anypsp::dispatch(ctx, kDeep);
    ctx->r[29] += 32u;
    ctx->r[2] = 11u;
}

/// A driver's function for events of the system: event, name, parameter, result.
std::string g_events;
uint32_t g_event_answer = 0;
void on_event(CpuContext* ctx) {
    g_events += std::to_string(ctx->r[4]) + ":" + std::to_string(ctx->r[6]) + ":" + std::to_string(ctx->r[28] & 0xFFu) + " ";
    ctx->r[2] = g_event_answer;
}
void on_sleep(CpuContext* ctx) {
    g_events += std::to_string(ctx->r[4]) + "/" + std::to_string(ctx->r[5]) + " ";
    ctx->r[2] = 0;
}

uint32_t g_queue = 0;
/// Waits for news of the USB connection, as the PSP's menu does.
void storage_thread(CpuContext* ctx) { ctx->r[2] = call(ctx, "sceUsbstormln", "sceUsbstormlnWaitStatus", {kScratch}) == 0x800201A9u ? 12u : 0u; }

void greedy_thread(CpuContext* ctx) {
    EXPECT_EQ(kernel(ctx, "sceKernelWaitSema", {g_queue, 2u, 0u}), 0u);
    ctx->r[2] = 9u;
}
void on_alarm(CpuContext* ctx) {
    ++g_alarms;
    ctx->r[2] = g_alarms < 3u ? 200u : 0u; // run three times
}

void main_thread(CpuContext* ctx) {
    auto& mem = *ctx->mem;
    // Lower-priority threads wait their turn; higher-priority ones preempt.
    mem.write_u32(kScratch, 0x1234u);
    const uint32_t low = start(ctx, kLow, 0x40u, 4u, kScratch);
    mem.write_u32(kScratch, 0u);
    g_order += "a";
    g_sema = kernel(ctx, "sceKernelCreateSema", {kNameAddr, 0u, 0u, 1u, 0u});
    const uint32_t high = start(ctx, kHigh, 0x10u);
    g_order += "b";
    EXPECT_EQ(kernel(ctx, "sceKernelSignalSema", {g_sema, 1u}), 0u);
    g_order += "c";
    EXPECT_EQ(kernel(ctx, "sceKernelWaitThreadEnd", {high, 0u}), 7u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitThreadEnd", {low, 0u}), 0u);
    EXPECT_EQ(g_order, std::string("ahbHcl"));

    const uint32_t exits = start(ctx, kExits, 0x10u);
    EXPECT_EQ(kernel(ctx, "sceKernelGetThreadExitStatus", {exits}), 42u);

    // Timeouts expire, report zero time left and do not hang.
    mem.write_u32(kScratch, 2000u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitSema", {g_sema, 1u, kScratch}), 0x800201a8u);
    EXPECT_EQ(mem.read_u32(kScratch), 0u);

    // A callback runs in the thread that created it, inside its CB wait.
    const uint32_t sleeper = start(ctx, kSleeper, 0x11u);
    EXPECT_EQ(kernel(ctx, "sceKernelNotifyCallback", {g_callback, 3u}), 0u);
    EXPECT_EQ(g_callback_sum, 35u);
    EXPECT_EQ(kernel(ctx, "sceKernelWakeupThread", {sleeper}), 0u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitThreadEnd", {sleeper, 0u}), 0u);

    // Stacks are recycled: far more threads than would fit at once.
    for (int i = 0; i < 400; ++i) {
        const uint32_t id = kernel(ctx, "sceKernelCreateThread", {kNameAddr, kExits, 0x10u, 0x10000u, 0u, 0u});
        if (id >= 0x80000000u) { EXPECT_EQ(id, 0u); break; }
        kernel(ctx, "sceKernelStartThread", {id, 0u, 0u});
        kernel(ctx, "sceKernelDeleteThread", {id});
    }

    // A locked volatile memory makes the next thread wait until it is unlocked.
    EXPECT_EQ(call(ctx, "sceSuspendForUser", "sceKernelVolatileMemLock", {0u, 0u, 0u}), 0u);
    const uint32_t locker = start(ctx, kLocker, 0x10u);
    EXPECT_EQ(g_order.find('v'), std::string::npos);
    EXPECT_EQ(call(ctx, "sceSuspendForUser", "sceKernelVolatileMemUnlock", {0u}), 0u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitThreadEnd", {locker, 0u}), 0u);
    EXPECT_TRUE(g_order.find('v') != std::string::npos);

    // Reading the controller again waits for the next sample. On a busy computer more could pass. Other tests may have
    // left any number of samples, so all are read first, and then 64 new ones get the time they need.
    anypsp::host_clock_only_waits();
    call(ctx, "sceCtrl", "sceCtrlReadBufferPositive", {kScratch, 64u});
    kernel(ctx, "sceKernelDelayThread", {1100000u});
    EXPECT_EQ(call(ctx, "sceCtrl", "sceCtrlReadBufferPositive", {kScratch, 64u}), 64u);
    EXPECT_EQ(call(ctx, "sceCtrl", "sceCtrlReadBufferPositive", {kScratch, 64u}), 1u);

    // Creating a thread takes the time of a PSP, in which better threads run.
    const uint64_t before = anypsp::host_now_us();
    const uint32_t big = kernel(ctx, "sceKernelCreateThread", {kNameAddr, kExits, 0x10u, 0x40000u, 0u, 0u});
    EXPECT_EQ(anypsp::host_now_us() - before, 180u + 0x40000u / 235u);
    EXPECT_EQ(kernel(ctx, "sceKernelDeleteThread", {big}), 0u);

    // A kernel module may use more priorities than a program (threads/threads/kernel/priority of pspautotests).
    const auto create = [&](uint32_t priority) {
        const uint32_t id = kernel(ctx, "sceKernelCreateThread", {kNameAddr, kExits, priority, 0x1000u, 0u, 0u});
        if (id < 0x80000000u) kernel(ctx, "sceKernelDeleteThread", {id});
        return id;
    };
    EXPECT_EQ(create(7u), 0x80020193u);
    EXPECT_EQ(create(120u), 0x80020193u);
    anypsp::prx::sysmem::set_kernel_program(true);
    EXPECT_TRUE(create(1u) < 0x80000000u);
    EXPECT_TRUE(create(126u) < 0x80000000u);
    EXPECT_EQ(create(0xFFFFFFFFu), 0x80020193u);
    EXPECT_EQ(create(127u), 0x80020193u);
    anypsp::prx::sysmem::set_kernel_program(false);

    // Nothing is ever connected to the USB port.
    const auto usb = [&](const char* name, std::vector<uint32_t> args) { return call(ctx, "sceUsb", name, std::move(args)); };
    mem.write_block(kScratch + 0x20u, "USBBusDriver", 13);
    EXPECT_EQ(usb("sceUsbGetState", {}), 0x80243007u);
    EXPECT_EQ(usb("sceUsbActivate", {0x1C8u}), 0x80243007u);
    EXPECT_EQ(usb("sceUsbStart", {kScratch + 0x20u, 0u, 0u}), 0u);
    EXPECT_EQ(usb("sceUsbGetDrvState", {kScratch + 0x20u}), 1u);
    EXPECT_EQ(usb("sceUsbGetState", {}), 0x112u);
    EXPECT_EQ(usb("sceUsbActivate", {0x1C8u}), 0u);
    EXPECT_EQ(usb("sceUsbWaitState", {0x202u, 0u, 0u}), 0x212u);
    EXPECT_EQ(usb("sceUsbWaitState", {0x220u, 1u, 0u}), 0x212u); // one of them is enough
    mem.write_u32(kScratch, 5000u);
    const uint64_t asked = anypsp::host_now_us();
    EXPECT_EQ(usb("sceUsbWaitState", {0x220u, 0u, kScratch}), 0x800201a8u);
    EXPECT_TRUE(anypsp::host_now_us() - asked >= 5000u);
    EXPECT_EQ(usb("sceUsbStop", {kScratch + 0x20u, 0u, 0u}), 0u);
    EXPECT_EQ(usb("sceUsbGetDrvState", {kScratch + 0x20u}), 2u);

    // The camera: never attached, which is not the same as working (uOFW usbcam.c, usbacc.c).
    const auto camera = [&](const char* name, std::vector<uint32_t> args) { return call(ctx, "sceUsbCam", name, std::move(args)); };
    const auto by_nid = [&](const char* library, uint32_t nid, std::vector<uint32_t> args) {
        const auto* entry = g_nids->lookup(library, nid);
        EXPECT_TRUE(entry && entry->handler);
        if (!entry || !entry->handler) return 0u;
        for (size_t i = 0; i < args.size(); ++i) ctx->r[4 + i] = args[i];
        entry->handler(ctx);
        return ctx->r[2];
    };
    constexpr uint32_t kNotStarted = 0x80243908u, kNotAttached = 0x80243902u;
    EXPECT_EQ(call(ctx, "sceUsbAcc", "sceUsbAccGetAuthStat", {}), 0x80243007u);
    EXPECT_EQ(call(ctx, "sceUsbAcc", "sceUsbAccGetInfo", {kScratch}), 0x80243007u);
    EXPECT_EQ(by_nid("sceUsbAcc_internal", 0x2E251404u, {2u}), 0u);
    EXPECT_EQ(by_nid("sceUsbAcc_internal", 0x2E251404u, {2u}), 0x80243001u);
    EXPECT_EQ(by_nid("sceUsbAcc_internal", 0x18B04C82u, {2u}), 0u);
    EXPECT_EQ(by_nid("sceUsbAcc_internal", 0x18B04C82u, {2u}), 0x80243005u);
    const std::vector<const char*> video{"sceUsbCamSetupVideo", "sceUsbCamStartVideo", "sceUsbCamReadVideoFrame",
        "sceUsbCamWaitReadVideoFrameEnd", "sceUsbCamStillInput", "sceUsbCamSetZoom", "sceUsbCamGetZoom"};
    const std::vector<const char*> microphone{"sceUsbCamSetupMic", "sceUsbCamStartMic", "sceUsbCamReadMicBlocking"};
    for (const char* name : video) EXPECT_EQ(camera(name, {kScratch, 0u, 0u}), kNotStarted);
    for (const char* name : microphone) EXPECT_EQ(camera(name, {kScratch, 0u, 0u}), kNotStarted);
    EXPECT_EQ(camera("sceUsbCamGetLensDirection", {}), 0x8002019Au);
    mem.write_block(kScratch + 0x40u, "USBCamDriver", 13);
    mem.write_block(kScratch + 0x60u, "USBCamMicDriver", 16);
    EXPECT_EQ(usb("sceUsbStart", {kScratch + 0x40u, 0u, 0u}), 0u);
    for (const char* name : video) EXPECT_EQ(camera(name, {kScratch, 0u, 0u}), kNotAttached);
    for (const char* name : microphone) EXPECT_EQ(camera(name, {kScratch, 0u, 0u}), kNotStarted);
    EXPECT_EQ(usb("sceUsbStart", {kScratch + 0x60u, 0u, 0u}), 0u);
    for (const char* name : microphone) EXPECT_EQ(camera(name, {kScratch, 0u, 0u}), kNotAttached);
    EXPECT_EQ(camera("sceUsbCamGetLensDirection", {}), kNotAttached);
    EXPECT_EQ(camera("sceUsbCamGetZoom", {0x80000000u}), 0x80243904u);
    for (const char* library : {"sceUsbCam", "sceUsbCam_driver"}) {
        EXPECT_EQ(by_nid(library, 0x1E958148u, {5u, 0u}), 0x80243907u);           // sceUsbCamIoctl
        EXPECT_EQ(by_nid(library, 0x1E958148u, {8u, kScratch}), 0x8024390Du);     // no such command
        EXPECT_EQ(by_nid(library, 0x1E958148u, {0x80000005u, kScratch}), kNotAttached);
        EXPECT_EQ(by_nid(library, 0xD865997Bu, {0u}), kNotAttached);              // sceUsbCamSetResolution
        EXPECT_EQ(by_nid(library, 0x00631D06u, {}), kNotAttached);
    }
    EXPECT_EQ(by_nid("sceUsbCam_driver", 0x574A8C3Fu, {}), kNotAttached); // sceUsbCamStartVideo
    // The GPS receiver: its driver runs, but finds none (PSPSDK, pspusbgps.h).
    const auto gps = [&](const char* name, std::vector<uint32_t> args) { return call(ctx, "sceUsbGps", name, std::move(args)); };
    EXPECT_EQ(gps("sceUsbGpsOpen", {}), 0x80244001u);
    mem.write_block(kScratch + 0x80u, "USBGps_Driver", 14);
    EXPECT_EQ(usb("sceUsbStart", {kScratch + 0x80u, 0u, 0u}), 0u);
    EXPECT_EQ(gps("sceUsbGpsGetState", {kScratch}), 0x80244002u);
    EXPECT_EQ(gps("sceUsbGpsOpen", {}), 0u);
    EXPECT_EQ(gps("sceUsbGpsOpen", {}), 0x80244003u);
    mem.write_u32(kScratch, 77u);
    EXPECT_EQ(gps("sceUsbGpsGetState", {kScratch}), 0u);
    EXPECT_EQ(mem.read_u32(kScratch), 0u);
    EXPECT_EQ(gps("sceUsbGpsGetData", {kScratch, 0u}), 0x80244004u);
    EXPECT_EQ(gps("sceUsbGpsSaveInitData", {}), 0x802440FFu);
    EXPECT_EQ(gps("sceUsbGpsSetPowerSaveMode", {10u, 29u}), 0x80244007u);
    EXPECT_EQ(gps("sceUsbGpsSetPowerSaveMode", {10u, 600u}), 0u);
    EXPECT_EQ(by_nid("sceUsbGps_driver", 0x31F95CDEu, {kScratch, kScratch + 4u}), 0u); // sceUsbGpsGetPowerSaveMode
    EXPECT_TRUE(mem.read_u32(kScratch) == 10u && mem.read_u32(kScratch + 4u) == 600u);
    EXPECT_EQ(gps("sceUsbGpsClose", {}), 0u);
    EXPECT_EQ(gps("sceUsbGpsClose", {}), 0x80244002u);
    // These two do not need a camera.
    EXPECT_EQ(camera("sceUsbCamAutoImageReverseSW", {5u}), 0u);
    EXPECT_EQ(camera("sceUsbCamGetAutoImageReverseState", {}), 1u);
    EXPECT_EQ(camera("sceUsbCamAutoImageReverseSW", {0u}), 0u);
    EXPECT_EQ(camera("sceUsbCamGetAutoImageReverseState", {}), 0u);
    EXPECT_EQ(camera("sceUsbCamUnregisterLensRotationCallback", {}), 0x8024390Fu);
    EXPECT_EQ(camera("sceUsbCamRegisterLensRotationCallback", {0u}), 0x80243905u);
    EXPECT_EQ(camera("sceUsbCamRegisterLensRotationCallback", {g_callback}), 0u);
    EXPECT_EQ(camera("sceUsbCamUnregisterLensRotationCallback", {}), g_callback);
    EXPECT_EQ(camera("sceUsbCamRegisterLensRotationCallback", {g_callback}), 0u);
    EXPECT_EQ(camera("sceUsbCamRegisterLensRotationCallback", {g_callback}), 0x80243910u); // and forgets it
    EXPECT_EQ(camera("sceUsbCamUnregisterLensRotationCallback", {}), 0x8024390Fu);
    EXPECT_EQ(usb("sceUsbStop", {kScratch + 0x60u, 0u, 0u}), 0u);
    EXPECT_EQ(usb("sceUsbStop", {kScratch + 0x40u, 0u, 0u}), 0u);
    EXPECT_EQ(camera("sceUsbCamStartVideo", {}), kNotStarted);

    // Events of the system, sent by the program itself. Drivers see their own global data (uOFW sysevent.c).
    const auto events = [&](const char* name, std::vector<uint32_t> args) { return call(ctx, "sceSysEventForKernel", name, std::move(args)); };
    constexpr uint32_t kFirst = kScratch + 0x200u, kSecond = kScratch + 0x240u;
    const uint32_t globals = ctx->r[28];
    const auto add_handler = [&](uint32_t at, uint32_t types, uint32_t gp) {
        const uint32_t fields[7] = {64u, kNameAddr, types, kEvent, 0u, 1u, 0u};
        mem.write_block(at, fields, sizeof(fields));
        ctx->r[28] = gp;
        const uint32_t result = events("sceKernelRegisterSysEventHandler", {at});
        ctx->r[28] = globals;
        return result;
    };
    EXPECT_EQ(add_handler(kFirst, 0xFFu, 0x11u), 0u);
    EXPECT_EQ(add_handler(kSecond, 0x0Fu, 0x22u), 0u);
    EXPECT_EQ(add_handler(kFirst, 0xFFu, 0x11u), 0x80020067u);
    mem.write_u32(kFirst + 16u, 0x11u); // the test has written over it
    mem.write_u32(kFirst + 20u, 0u);
    EXPECT_EQ(by_nid("sceSysEventForKernel", 0x68D55505u, {}), kSecond);
    EXPECT_EQ(mem.read_u32(kSecond + 24u), kFirst);
    EXPECT_EQ(by_nid("sceSysEventForKernel", 0xAEB300AEu, {kFirst}), 1u);
    EXPECT_EQ(by_nid("sceSysEventForKernel", 0xAEB300AEu, {kScratch}), 0u);
    constexpr uint32_t kDispatch = 0x36331294u;
    EXPECT_EQ(by_nid("sceSysEventForKernel", kDispatch, {0x01u, 7u, kNameAddr, 9u, 0u, 0u, 0u}), 0u);
    EXPECT_EQ(by_nid("sceSysEventForKernel", kDispatch, {0x10u, 8u, kNameAddr, 9u, 0u, 0u, 0u}), 0u);
    EXPECT_EQ(g_events, std::string("7:9:34 7:9:17 8:9:17 "));
    EXPECT_EQ(ctx->r[28], globals);
    g_events.clear();
    g_event_answer = 0x80000000u;
    EXPECT_EQ(by_nid("sceSysEventForKernel", kDispatch, {0x01u, 7u, kNameAddr, 9u, 0u, 0u, 0u}), 0u); // goes on
    EXPECT_EQ(by_nid("sceSysEventForKernel", kDispatch, {0x01u, 6u, kNameAddr, 9u, 0u, 1u, kScratch}), 0x80000000u);
    EXPECT_EQ(mem.read_u32(kScratch), kSecond);
    EXPECT_EQ(g_events, std::string("7:9:34 7:9:17 6:9:34 "));
    EXPECT_EQ(events("sceKernelUnregisterSysEventHandler", {kFirst}), 0u);
    EXPECT_EQ(events("sceKernelUnregisterSysEventHandler", {kFirst}), 0x80020068u);
    mem.write_u32(kSecond + 20u, 1u); // it is being called
    EXPECT_EQ(events("sceKernelUnregisterSysEventHandler", {kSecond}), 0x80020001u);
    mem.write_u32(kSecond + 20u, 0u);
    EXPECT_EQ(events("sceKernelUnregisterSysEventHandler", {kSecond}), 0u);
    EXPECT_EQ(by_nid("sceSysEventForKernel", 0x68D55505u, {}), 0u);

    // Going to sleep calls from the first to the last, waking up the other way around (uOFW suspend.c).
    g_events.clear();
    for (const uint32_t nid : {0x91A77137u, 0xB43D1A8Cu}) {
        EXPECT_EQ(by_nid("sceSuspendForKernel", nid, {31u, kSleep, 31u}), 0u);
        EXPECT_EQ(by_nid("sceSuspendForKernel", nid, {2u, kSleep, 2u}), 0u);
        EXPECT_EQ(by_nid("sceSuspendForKernel", nid, {32u, kSleep, 0u}), 0xFFFFFFFFu);
    }
    EXPECT_EQ(by_nid("sceSuspendForKernel", 0x8F58B1ECu, {5u}), 0u);
    EXPECT_EQ(by_nid("sceSuspendForKernel", 0x0AB0C6F3u, {6u}), 0u);
    EXPECT_EQ(g_events, std::string("5/2 5/31 6/31 6/2 "));
    EXPECT_EQ(by_nid("sceSuspendForKernel", 0xB53B2147u, {1u}), 0x80000107u);
    EXPECT_EQ(by_nid("sceSuspendForKernel", 0xB53B2147u, {0u}), 0u);
    EXPECT_EQ(by_nid("sceSuspendForKernel", 0xC7C928C7u, {0u}), 0u);

    // The files for passwords and cookies of web pages (uOFW http_storage.c).
    const auto web = [&](uint32_t nid, std::vector<uint32_t> args) { return by_nid("sceHttpStorage", nid, std::move(args)); };
    constexpr uint32_t kOpen = 0x700AAD44u, kClose = 0xCDA3D8F6u, kRead = 0xCDDF1103u, kWrite = 0x24AA94F4u, kSize = 0xB33389CEu;
    EXPECT_EQ(web(kOpen, {2u, 1u, 0u}), 0x80000100u);
    EXPECT_EQ(web(kRead, {1u, kScratch, 4u}), 0x80000001u);
    EXPECT_EQ(web(kClose, {1u}), 0u);
    EXPECT_EQ(web(kOpen, {1u, 0x602u, 0x1A4u}), 0u);
    EXPECT_EQ(web(kOpen, {1u, 0x602u, 0x1A4u}), 0x80000020u);
    mem.write_block(kScratch, "cookie", 6);
    EXPECT_EQ(web(kWrite, {1u, kScratch, 6u}), 6u);
    EXPECT_EQ(web(kWrite, {1u, 0x80000000u, 6u}), 0x800001FFu);
    EXPECT_EQ(web(kSize, {1u}), 6u);
    EXPECT_EQ(web(kClose, {1u}), 0u);
    EXPECT_EQ(web(kOpen, {1u, 1u, 0u}), 0u);
    EXPECT_EQ(web(kRead, {1u, kScratch + 0x20u, 32u}), 6u);
    EXPECT_EQ(mem.read_u8(kScratch + 0x25u), uint8_t{'e'});
    EXPECT_EQ(web(0x2D8DAE58u, {1u, kScratch + 0x100u}), 0u);
    EXPECT_EQ(mem.read_u32(kScratch + 0x108u), 6u); // the size in SceIoStat
    EXPECT_EQ(by_nid("sceHttpStorage_driver", 0xC59AC98Au, {}), 0u);
    EXPECT_EQ(web(kSize, {1u}), 0x80000001u);

    // Another file under the same number, also for what the program prints (uOFW iofilemgr.c, stdio.c).
    const auto io = [&](const char* name, std::vector<uint32_t> args) { return call(ctx, "IoFileMgrForKernel", name, std::move(args)); };
    const auto console = [&](const char* name, std::vector<uint32_t> args) { return call(ctx, "StdioForKernel", name, std::move(args)); };
    constexpr uint32_t kFileA = kScratch + 0x300u, kFileB = kScratch + 0x320u, kCreate = 0x602u;
    mem.write_block(kFileA, "flash1:/a", 10);
    mem.write_block(kFileB, "flash1:/b", 10);
    mem.write_block(kScratch, "hello", 6);
    const uint32_t file = io("sceIoOpen", {kFileA, kCreate, 0x1FFu});
    EXPECT_EQ(io("sceIoReopen", {kFileB, kCreate, 0x1FFu, file}), file);
    EXPECT_EQ(io("sceIoWrite", {file, kScratch, 5u}), 5u);
    EXPECT_EQ(io("sceIoReopen", {kFileB, 1u, 0u, 60u}), 0x80020323u);
    EXPECT_EQ(console("sceKernelStdout", {}), 1u);
    EXPECT_EQ(console("sceKernelStderr", {}), 2u);
    EXPECT_EQ(console("sceKernelStdoutReopen", {kFileA, kCreate, 0x1FFu}), 1u);
    EXPECT_EQ(io("sceIoWrite", {1u, kScratch, 3u}), 3u);
    // Tabs reach the next eighth column and lines end in "\r\n".
    mem.write_block(kScratch + 0x340u, "\na\tb\0%d\n", 9);
    EXPECT_EQ(console("fdputs", {kScratch + 0x340u, 1u}), 0u); // 11 characters
    EXPECT_EQ(console("fdprintf", {1u, kScratch + 0x345u, 42u}), 3u); // 4
    EXPECT_EQ(console("putchar", {'\n'}), 10u); // 2
    EXPECT_EQ(console("sceKernelStdoutReset", {}), 0u);
    EXPECT_EQ(console("puts", {kScratch + 0x340u}), 0u); // no longer into the file
    call(ctx, "IoFileMgrForKernel", "sceIoCloseAll", {});
    EXPECT_EQ(io("sceIoClose", {file}), 0x80020323u);
    EXPECT_EQ(io("sceIoWrite", {1u, kScratch, 0u}), 0u); // the console again
    for (const auto& [path, size] : {std::pair{kFileA, 20u}, {kFileB, 5u}}) {
        EXPECT_EQ(io("sceIoGetstat", {path, kScratch + 0x100u}), 0u);
        EXPECT_EQ(mem.read_u32(kScratch + 0x108u), size);
    }
    const uint32_t lines = io("sceIoOpen", {kFileB, 1u, 0u});
    EXPECT_EQ(console("fdgetc", {lines}), static_cast<uint32_t>('h'));
    EXPECT_EQ(console("fdgets", {kScratch + 0x340u, lines}), kScratch + 0x340u);
    EXPECT_EQ(mem.read_cstr(kScratch + 0x340u), std::string("ello"));
    EXPECT_EQ(console("fdgets", {kScratch + 0x340u, lines}), 0u);
    EXPECT_EQ(console("fdgetc", {lines}), 0xFFFFFFFFu);
    EXPECT_EQ(io("sceIoClose", {lines}), 0u);

    // The callback for the end of the program (uOFW loadexec.c).
    constexpr uint32_t kCheckExit = 0x2E96EDF8u, kInvokeExit = 0x1F08547Au, kForgetExit = 0x2124A18Du;
    const uint32_t before_exit = by_nid("LoadExecForKernel", kCheckExit, {});
    EXPECT_EQ(by_nid("LoadExecForKernel", kForgetExit, {}), 0u);
    EXPECT_EQ(by_nid("LoadExecForKernel", kInvokeExit, {}), 0x8002014Du);
    const uint32_t exit_callback = kernel(ctx, "sceKernelCreateCallback", {kNameAddr, kCallback, 0u});
    EXPECT_EQ(call(ctx, "LoadExecForUser", "sceKernelRegisterExitCallback", {exit_callback}), 0u);
    EXPECT_EQ(by_nid("LoadExecForKernel", kCheckExit, {}), exit_callback);
    EXPECT_EQ(by_nid("LoadExecForKernel", kInvokeExit, {}), 0u);
    EXPECT_EQ(kernel(ctx, "sceKernelGetCallbackCount", {exit_callback}), 1u);
    EXPECT_EQ(kernel(ctx, "sceKernelDeleteCallback", {exit_callback}), 0u);
    EXPECT_EQ(by_nid("LoadExecForKernel", kInvokeExit, {}), 0x8002014Du);
    call(ctx, "LoadExecForUser", "sceKernelRegisterExitCallback", {before_exit});
    EXPECT_EQ(by_nid("LoadExecForKernel", 0x7B7C47EFu, {}), 0x80020002u);
    EXPECT_EQ(by_nid("SysMemForKernel", 0x1F01A9E2u, {}), 0x04000000u);
    EXPECT_EQ(by_nid("InterruptManagerForKernel", 0x02475AAFu, {63u}), 0u);
    EXPECT_EQ(by_nid("InterruptManagerForKernel", 0x02475AAFu, {64u}), 0x80020065u);

    // Switches of the hardware tell their state before (uOFW lowio/sysreg_driver.c). The numbers of different
    // firmware versions share it: here sceSysregMeResetEnable and Disable, MsifReset, AwRegABusClock.
    const auto system = [&](uint32_t nid, std::vector<uint32_t> args) { return by_nid("sceSysreg_driver", nid, std::move(args)); };
    EXPECT_EQ(system(0xDE59DACBu, {}), 0u);
    EXPECT_EQ(system(0x457FEBA9u, {}), 1u);
    EXPECT_EQ(system(0x44F6CDA7u, {}), 0u); // the clock is another register
    EXPECT_EQ(system(0x48F1C4ADu, {}), 1u);
    EXPECT_EQ(system(0x2DB0EB28u, {}), 0u);
    EXPECT_EQ(system(0x00C2628Eu, {1u}), 0u);
    EXPECT_EQ(system(0xEC4BF81Fu, {0u}), 0u);
    EXPECT_EQ(system(0xEC4BF81Fu, {1u}), 1u);
    EXPECT_EQ(system(0xEC4BF81Fu, {2u}), 0x80000102u);
    EXPECT_EQ(system(0x4D4CE2B8u, {}), 0u);
    EXPECT_EQ(system(0x789BD609u, {}), 1u);
    EXPECT_EQ(system(0x73B3E52Du, {}), 0u);
    for (const uint32_t nid : {0x17099F0Au, 0xC01EC829u, 0xDBA273FAu}) { // both libraries offer the same decoder
        EXPECT_TRUE(g_nids->lookup("sceVideoc", nid)->handler == g_nids->lookup("sceVideocodec", nid)->handler);
    }

    const uint32_t storage = start(ctx, kStorage, 0x10u);
    EXPECT_TRUE(kernel(ctx, "sceKernelGetThreadExitStatus", {storage}) >= 0x80000000u); // still waits
    EXPECT_EQ(call(ctx, "sceUsbstormln", "sceUsbstormlnCancelWaitStatus", {}), 0u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitThreadEnd", {storage, 0u}), 12u);

    // Deep calls fit whatever stack the program chose.
    const uint32_t deep = kernel(ctx, "sceKernelCreateThread", {kNameAddr, kDeep, 0x10u, 0x80000u, 0u, 0u});
    mem.write_u32(kScratch + 0x100u, 104u);
    EXPECT_EQ(kernel(ctx, "sceKernelReferThreadStatus", {deep, kScratch + 0x100u}), 0u);
    g_deepest = mem.read_u32(kScratch + 0x100u + 48u) + 0x1000u; // SceKernelThreadInfo::stack
    EXPECT_EQ(kernel(ctx, "sceKernelStartThread", {deep, 0u, 0u}), 0u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitThreadEnd", {deep, 0u}), 11u);

    // A thread that waits for less than the count still stays behind one that waits for more.
    const uint32_t queue = kernel(ctx, "sceKernelCreateSema", {kNameAddr, 0u, 1u, 2u, 0u});
    g_queue = queue;
    const uint32_t greedy = start(ctx, kGreedy, 0x10u);
    mem.write_u32(kScratch, 300u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitSema", {queue, 1u, kScratch}), 0x800201a8u);
    EXPECT_EQ(kernel(ctx, "sceKernelSignalSema", {queue, 1u}), 0u);
    EXPECT_EQ(kernel(ctx, "sceKernelWaitThreadEnd", {greedy, 0u}), 9u);
    anypsp::host_clock_resume();

    EXPECT_TRUE(kernel(ctx, "sceKernelSetAlarm", {100u, kAlarm, 0u}) < 0x80000000u);
    ctx->r[16] = 0xabcdu;
    kernel(ctx, "sceKernelDelayThread", {20000u});
    EXPECT_EQ(g_alarms, 3u);
    EXPECT_EQ(ctx->r[16], 0xabcdu);

    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {9u});
    g_order += "!"; // must not return
}

void root_thread(CpuContext* ctx) { // what PSPSDK's crt0 does
    start(ctx, kMain, 0x20u);
    ctx->r[2] = 0;
}

void guest_thread_tests() {
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    g_nids = &nids;
    anypsp::GuestMemory mem;
    mem.write_block(kNameAddr, "t", 2);
    anypsp::DispatchTable table;
    table.register_function(kRoot, &root_thread);
    table.register_function(kMain, &main_thread);
    table.register_function(kHigh, &high_thread);
    table.register_function(kLow, &low_thread);
    table.register_function(kExits, &exiting_thread);
    table.register_function(kCallback, &on_callback);
    table.register_function(kSleeper, &callback_thread);
    table.register_function(kAlarm, &on_alarm);
    table.register_function(kLocker, &locker_thread);
    table.register_function(kGreedy, &greedy_thread);
    table.register_function(kStorage, &storage_thread);
    table.register_function(kDeep, &deep_thread);
    table.register_function(kEvent, &on_event);
    table.register_function(kSleep, &on_sleep);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.nids = &nids;
    ctx.dispatch_table = &table;
    ctx.r[29] = 0x09FFFF00u;
    const auto root = std::filesystem::temp_directory_path() / "anypsp_thread_tests";
    std::filesystem::create_directories(root / "flash1");
    const std::string previous = anypsp::prx::get_vfs_root();
    anypsp::prx::set_vfs_root(root.string());
    EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08A00000u}), 9);
    anypsp::prx::set_vfs_root(previous);
    std::filesystem::remove_all(root);
    EXPECT_EQ(g_order.find('!'), std::string::npos);
    EXPECT_TRUE(!anypsp::prx::guest_runtime_active());
}

/// A small PRX without section headers. It either offers TestLib::testDouble or calls it.
std::vector<uint8_t> make_module(const char* name, bool offers) {
    constexpr uint32_t kImage = 0x100, kImageSize = 0x120;
    constexpr uint32_t kStop = 0x60, kDouble = 0x70, kStub = 0x80, kInfo = 0x90, kEntries = 0xC4, kImports = 0xE4,
                       kLibrary = 0xF8, kRootTable = 0x100, kLibraryTable = 0x110, kImportNids = 0x118;
    std::vector<uint32_t> image(kImageSize / 4u, 0u), relocations;
    const auto word = [&](uint32_t at) -> uint32_t& { return image[at / 4u]; };
    const auto pointer = [&](uint32_t at, uint32_t target) {
        word(at) = target;
        relocations.insert(relocations.end(), {at, 2u}); // R_MIPS_32
    };
    // int module_start(size, {uint32_t* result, uint32_t value}) { *result = testDouble(value); return 0; }
    const uint32_t code[] = {0x27BDFFF0u, 0xAFBF0000u, 0xAFB00004u, 0x8CA40004u, 0x8CB00000u,
                             0x0C000000u | (kStub >> 2), 0u, 0xAE020000u, 0x8FBF0000u, 0x8FB00004u,
                             0x00001021u, 0x03E00008u, 0x27BD0010u};
    std::copy(std::begin(code), std::end(code), image.begin());
    relocations.insert(relocations.end(), {0x14u, 4u}); // R_MIPS_26
    word(kStop) = 0x03E00008u, word(kStop + 4u) = 0x00001021u; // return 0
    word(kDouble) = 0x03E00008u, word(kDouble + 4u) = 0x00841021u; // return a * 2
    word(kStub) = 0x03E00008u;
    word(kInfo) = 0x01010000u;
    std::memcpy(&word(kInfo + 4u), name, std::strlen(name));
    pointer(kInfo + 32u, 0x120u);
    pointer(kInfo + 36u, kEntries);
    pointer(kInfo + 40u, kEntries + (offers ? 32u : 16u));
    pointer(kInfo + 44u, kImports);
    pointer(kInfo + 48u, kImports + (offers ? 0u : 20u));
    word(kEntries + 8u) = 0x00020004u; // two functions
    pointer(kEntries + 12u, kRootTable);
    pointer(kEntries + 16u, kLibrary);
    word(kEntries + 24u) = 0x00010004u;
    pointer(kEntries + 28u, kLibraryTable);
    pointer(kImports, kLibrary);
    word(kImports + 8u) = 0x00010005u;
    pointer(kImports + 12u, kImportNids);
    pointer(kImports + 16u, kStub);
    std::memcpy(&word(kLibrary), "TestLib", 8);
    word(kRootTable) = anypsp::nid::compute_nid("module_start");
    word(kRootTable + 4u) = anypsp::nid::compute_nid("module_stop");
    pointer(kRootTable + 8u, offers ? kStop : 0u);
    pointer(kRootTable + 12u, kStop);
    word(kLibraryTable) = word(kImportNids) = anypsp::nid::compute_nid("testDouble");
    pointer(kLibraryTable + 4u, kDouble);

    const uint32_t relocation_size = static_cast<uint32_t>(relocations.size() * 4u);
    std::vector<uint8_t> file(kImage + kImageSize + relocation_size, 0);
    const uint32_t header[] = {0x464C457Fu, 0x00010101u, 0u, 0u, 0x0008FFA0u, 1u, 0xFFFFFFFFu, 52u, 0u, 0x10000000u,
                               0x00200034u, 2u, 0u,
                               // The loaded segment. Its physical address tells where the module info is.
                               1u, kImage, 0u, kImage + kInfo, kImageSize, kImageSize, 5u, 16u,
                               0x700000A0u, kImage + kImageSize, 0u, 0u, relocation_size, 0u, 0u, 16u};
    std::memcpy(file.data(), header, sizeof header);
    std::memcpy(file.data() + kImage, image.data(), kImageSize);
    std::memcpy(file.data() + kImage + kImageSize, relocations.data(), relocation_size);
    return file;
}

uint32_t g_module_address = 0;

/// Stands for the native code of user.prx: its module_stop.
void register_module_code(anypsp::DispatchTable& table) {
    const std::vector<uint8_t> code = {0x08, 0x00, 0xE0, 0x03, 0x21, 0x10, 0x00, 0x00};
    table.register_code(g_module_address + 0x60u, 8u, anypsp::code_checksum(code), &low_thread);
}

void module_main(CpuContext* ctx) {
    auto& mem = *ctx->mem;
    const auto manager = [&](const char* name, std::vector<uint32_t> args) {
        return call(ctx, "ModuleMgrForUser", name, std::move(args));
    };
    constexpr uint32_t path = kScratch, args = kScratch + 0x100u, result = kScratch + 0x110u, info = kScratch + 0x200u;
    const auto load = [&](const std::string& file) {
        mem.write_block(path, file.c_str(), file.size() + 1u);
        return manager("sceKernelLoadModule", {path, 0u, 0u});
    };
    mem.write_u32(args, result);
    mem.write_u32(args + 4u, 21u);
    EXPECT_EQ(load("ms0:/missing.prx"), 0x80010002u);
    EXPECT_EQ(load("ms0:/broken.prx"), 0x80020148u);

    // Nothing offers the library yet: its functions return an error and the program goes on.
    const uint32_t early = load("ms0:/user.prx");
    EXPECT_EQ(manager("sceKernelStartModule", {early, 8u, args, 0u, 0u}), early);
    EXPECT_EQ(mem.read_u32(result), 0x8002013Au);
    EXPECT_EQ(manager("sceKernelUnloadModule", {early}), 0x80020138u);
    EXPECT_EQ(manager("sceKernelStopModule", {early, 0u, 0u, 0u, 0u}), 0u);
    EXPECT_EQ(manager("sceKernelUnloadModule", {early}), early);

    const uint32_t library = load("ms0:/library.prx");
    EXPECT_EQ(manager("sceKernelStopModule", {library, 0u, 0u, 0u, 0u}), 0x80020134u);
    EXPECT_EQ(manager("sceKernelStartModule", {library, 0u, 0u, 0u, 0u}), library);
    const uint32_t user = load("ms0:/user.prx");
    // A module may change the code of the program when it starts. That is noticed afterwards.
    constexpr uint32_t program_code = kScratch + 0x800u;
    static bool changed = false;
    mem.write_u32(program_code, 0x03E00008u);
    ctx->dispatch_table->register_code(program_code, 4u, anypsp::code_checksum({mem.host_ptr(program_code, 4), 4}), &low_thread, &changed);
    mem.write_u32(program_code, 0u);
    EXPECT_TRUE(!changed);
    EXPECT_EQ(manager("sceKernelStartModule", {user, 8u, args, 0u, 0u}), user);
    EXPECT_TRUE(changed);
    EXPECT_EQ(mem.read_u32(result), 42u);

    mem.write_u32(info, 0x60u);
    EXPECT_EQ(manager("sceKernelQueryModuleInfo", {user, info}), 0u);
    EXPECT_EQ(mem.read_cstr(info + 68u), std::string("user"));
    const uint32_t text = mem.read_u32(info + 48u);
    EXPECT_EQ(mem.read_u32(text + 0x14u), 0x0C000000u | ((text + 0x80u) >> 2 & 0x03FFFFFFu));
    EXPECT_EQ(manager("sceKernelGetModuleIdByAddress", {text + 0x10u}), user);
    const auto kernel_manager = [&](const char* library, uint32_t nid, uint32_t argument) {
        ctx->r[4] = argument;
        g_nids->lookup(library, nid)->handler(ctx);
        return ctx->r[2];
    };
    ctx->mem->write_block(kScratch + 0x300u, "user\0nobody", 12);
    EXPECT_EQ(kernel_manager("ModuleMgrForKernel", 0x04B7BD22u, kScratch + 0x300u), user); // sceKernelSearchModuleByName
    EXPECT_EQ(kernel_manager("ModuleMgrForKernel", 0x04B7BD22u, kScratch + 0x305u), 0x8002012Eu);
    EXPECT_EQ(kernel_manager("ModuleMgrForKernel", 0x04B7BD22u, 0x80000000u), 0x800200D3u);
    EXPECT_EQ(kernel_manager("ModuleMgrForKernel", 0x54D9E02Eu, text + 0x10u), user); // sceKernelSearchModuleByAddress
    EXPECT_EQ(kernel_manager("ModuleMgrForKernel", 0x54D9E02Eu, 0x09F00000u), 0x8002012Eu);
    EXPECT_EQ(manager("sceKernelGetModuleGPByAddress", {text + 0x10u, kScratch}), 0u);
    EXPECT_EQ(kernel_manager("LoadCoreForKernel", 0xA6D40F56u, text + 0x10u), ctx->mem->read_u32(kScratch));
    EXPECT_EQ(kernel_manager("LoadCoreForKernel", 0xA6D40F56u, 0x09F00000u), 0u);

    // The kernel's own description of a module, with the layout of uOFW (loadcore.h).
    const auto kernel = [&](const char* library, uint32_t nid, std::array<uint32_t, 4> arguments) {
        std::copy(arguments.begin(), arguments.end(), ctx->r.begin() + 4);
        g_nids->lookup(library, nid)->handler(ctx);
        return ctx->r[2];
    };
    const char* const load_core = "LoadCoreForKernel";
    const uint32_t described = kernel(load_core, 0xF6B1BF0Fu, {kScratch + 0x300u}); // sceKernelFindModuleByName
    EXPECT_TRUE(described != 0u);
    EXPECT_EQ(kernel(load_core, 0xF6B1BF0Fu, {kScratch + 0x305u}), 0u);
    EXPECT_EQ(kernel(load_core, 0xBC99C625u, {text + 0x10u}), described); // ...ByAddress
    EXPECT_EQ(kernel(load_core, 0xBC99C625u, {0x09F00000u}), 0u);
    EXPECT_EQ(kernel(load_core, 0x40972E6Eu, {user}), described); // ...ByUID
    EXPECT_EQ(kernel(load_core, 0x40972E6Eu, {1u}), 0u);
    EXPECT_EQ(mem.read_cstr(described + 0x08u), std::string("user"));
    EXPECT_EQ(mem.read_u32(described + 0x24u), 0x105u); // started, for programs
    EXPECT_EQ(mem.read_u32(described + 0x2Cu), user);
    EXPECT_EQ(mem.read_u32(described + 0x6Cu), text);
    EXPECT_EQ(mem.read_u32(described + 0x70u), mem.read_u32(info + 52u));
    EXPECT_EQ(mem.read_u32(described + 0x80u), text);
    EXPECT_EQ(mem.read_u32(described), 0u); // the last one of the list
    const uint32_t before = kernel(load_core, 0x40972E6Eu, {library});
    EXPECT_EQ(mem.read_u32(before), described);

    // Lists of modules: this program, the library and its user.
    constexpr uint32_t ids = kScratch + 0x400u, count = kScratch + 0x440u;
    EXPECT_EQ(kernel(load_core, 0x82CE54EDu, {}), 3u); // sceKernelModuleCount
    EXPECT_EQ(kernel(load_core, 0x37E6F41Bu, {ids, 8u, count, 1u}), 0u); // sceKernelGetModuleIdListForKernel
    EXPECT_EQ(mem.read_u32(count), 2u);
    EXPECT_EQ(mem.read_u32(ids + 4u), library);
    EXPECT_EQ(kernel(load_core, 0x37E6F41Bu, {ids, 8u, 0u, 1u}), 0x800200D3u);
    const uint32_t list = kernel(load_core, 0x3FE631F0u, {count}); // sceKernelGetModuleListWithAlloc
    EXPECT_EQ(mem.read_u32(count), 3u);
    const uint32_t list_address = call(ctx, "SysMemForKernel", "sceKernelGetBlockHeadAddr", {list});
    EXPECT_TRUE(list_address != 0u);
    EXPECT_EQ(mem.read_u32(list_address + 8u), user);
    EXPECT_EQ(call(ctx, "SysMemForKernel", "sceKernelFreePartitionMemory", {list}), 0u);

    EXPECT_EQ(kernel("ModuleMgrForUser", 0xCDE1C1FEu, {}), 1u); // sceKernelCheckTextSegment
    // Functions that the kernel calls for others: sceKernelSetBootCallbackLevel and the keys of protected programs.
    constexpr uint32_t callback = kScratch + 0x900u;
    ctx->dispatch_table->register_function(callback, [](CpuContext* c) { c->r[2] = c->r[4] + 6u; });
    EXPECT_EQ(kernel(load_core, 0xF976EF41u, {callback, 0u, count}), 0u);
    EXPECT_EQ(mem.read_u32(count), 7u);
    const char* const kernel_modules = "ModuleMgrForKernel";
    constexpr uint32_t kSetKeyFunction = 0xA40EC254u, kGetKey = 0xC3DDABEFu;
    EXPECT_EQ(kernel(kernel_modules, kGetKey, {5u, ids, count}), 0x80020001u);
    EXPECT_EQ(kernel(kernel_modules, kSetKeyFunction, {callback}), 0u);
    EXPECT_EQ(kernel(kernel_modules, kGetKey, {5u, 0u, count}), 0x800200D3u);
    EXPECT_EQ(kernel(kernel_modules, kGetKey, {5u, ids, count}), 0u);
    EXPECT_EQ(kernel(kernel_modules, kGetKey, {0x80000000u, ids, count}), 0x80000006u);
    EXPECT_EQ(manager("sceKernelStopModule", {user, 0u, 0u, 0u, 0u}), 0u);
    EXPECT_EQ(manager("sceKernelUnloadModule", {user}), user);
    EXPECT_EQ(mem.read_u32(text), 0x0000004Du); // a break instruction
    EXPECT_TRUE(ctx->dispatch_table->lookup(text + 0x80u) == nullptr);
    EXPECT_EQ(manager("sceKernelGetModuleIdByAddress", {text + 0x10u}), 0x8002012Eu);
    EXPECT_EQ(manager("sceKernelStartModule", {user, 0u, 0u, 0u, 0u}), 0x8002012Eu);

    // Native code is used only when the module gets the address that the code was made for.
    g_module_address = text;
    const uint64_t checksum = anypsp::code_checksum(make_module("user", false));
    anypsp::prx::add_recompiled_module(checksum, text + 0x100u, [](anypsp::DispatchTable&) { EXPECT_TRUE(false); });
    anypsp::prx::add_recompiled_module(checksum, text, &register_module_code);
    const auto kept = std::filesystem::temp_directory_path() / "anypsp_module_tests" / "kept";
    anypsp::prx::keep_modules(kept.string());
    const uint32_t again = load("ms0:/user.prx");
    anypsp::prx::keep_modules("");
    EXPECT_EQ(manager("sceKernelGetModuleIdByAddress", {text + 0x10u}), again);
    EXPECT_TRUE(ctx->dispatch_table->lookup(text + 0x60u) == &low_thread);
    EXPECT_EQ(manager("sceKernelUnloadModule", {again}), again);
    EXPECT_TRUE(ctx->dispatch_table->lookup(text + 0x60u) == nullptr);
    ctx->dispatch_table->check_code(mem); // does not bring it back
    EXPECT_TRUE(ctx->dispatch_table->lookup(text + 0x60u) == nullptr);
    char name[40];
    std::snprintf(name, sizeof(name), "%08X_%016llX.prx", text, static_cast<unsigned long long>(checksum));
    EXPECT_TRUE(std::filesystem::exists(kept / name));

    // An encrypted module only gets an id, which can be started, stopped and unloaded.
    const uint32_t encrypted = load("ms0:/encrypted.prx");
    EXPECT_EQ(manager("sceKernelStartModule", {encrypted, 0u, 0u, 0u, 0u}), encrypted);
    EXPECT_EQ(manager("sceKernelStopModule", {encrypted, 0u, 0u, 0u, 0u}), 0u);
    EXPECT_EQ(manager("sceKernelUnloadModule", {encrypted}), encrypted);
    const uint32_t wrapped = load("ms0:/wrapped.prx");
    EXPECT_EQ(manager("sceKernelStartModule", {wrapped, 0u, 0u, 0u, 0u}), wrapped);

    // What a game has installed for one PSP only: without encryption it loads, otherwise games have to see an error.
    const auto installed = [&](const std::string& file, uint32_t key) {
        mem.write_block(path, file.c_str(), file.size() + 1u);
        std::copy_n(std::array{path, key, 0u, 0u}.begin(), 4, ctx->r.begin() + 4);
        g_nids->lookup("ModuleMgrForUser", 0xFEF27DC1u)->handler(ctx); // its name is not the one its number is made of
        return ctx->r[2];
    };
    EXPECT_EQ(installed("ms0:/user.prx", 0u), 0x800200D3u);
    EXPECT_EQ(installed("ms0:/missing.prx", args), 0x80010002u);
    EXPECT_EQ(installed("ms0:/encrypted.prx", args), 0x80020148u);
    EXPECT_EQ(installed("ms0:/wrapped.prx", args), 0x80020148u);
    EXPECT_EQ(installed("ms0:/protected.prx", args), 0x80510204u);
    EXPECT_EQ(installed("ms0:/nothing.prx", args), 0x80020130u);
    const uint32_t update = installed("ms0:/user.prx", args);
    mem.write_u32(info, 0x60u);
    EXPECT_EQ(manager("sceKernelQueryModuleInfo", {update, info}), 0u);
    EXPECT_EQ(mem.read_cstr(info + 68u), std::string("user"));
    EXPECT_TRUE(mem.read_u32(info + 48u) != 0u);

    // From memory, and with the kind of program in front (uOFW, modulemgr_kernel.h). Each is a real module, no stand-in.
    const std::vector<uint8_t> image = make_module("user", false);
    constexpr uint32_t buffer = kScratch + 0x1000u;
    mem.write_block(buffer, image.data(), image.size());
    const uint32_t bytes = static_cast<uint32_t>(image.size());
    mem.write_block(path, "ms0:/user.prx", 14);
    const auto real = [&](uint32_t id) {
        mem.write_u32(info, 0x60u);
        EXPECT_EQ(manager("sceKernelQueryModuleInfo", {id, info}), 0u);
        EXPECT_EQ(mem.read_cstr(info + 68u), std::string("user"));
        EXPECT_TRUE(mem.read_u32(info + 48u) != 0u);
        EXPECT_EQ(manager("sceKernelUnloadModule", {id}), id);
    };
    for (const uint32_t nid : {0x1196472Eu, 0x24EC0641u}) { // sceKernelLoadModuleBufferMs and ...App
        real(kernel("ModuleMgrForUser", nid, {bytes, buffer, 0u, 0u}));
        EXPECT_EQ(kernel("ModuleMgrForUser", nid, {bytes, 0u, 0u, 0u}), 0x800200D3u);
    }
    real(kernel(kernel_modules, 0xBA889C07u, {buffer, bytes, 0u, 0u})); // sceKernelLoadModuleBuffer
    real(kernel(kernel_modules, 0xC6DE0B9Cu, {bytes, buffer, 0u, 0u})); // sceKernelLoadModuleBufferVSH
    real(kernel(kernel_modules, 0x7BD53193u, {0x141u, path, 0u, 0u}));  // sceKernelLoadModuleForLoadExecVSHMs2

    // Starting a protected program is starting a program: it checks the address.
    EXPECT_EQ(kernel("LoadExecForUser", 0xAA5FC85Bu, {0u}), 0x800200D3u); // sceKernelLoadExecNpDrm
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {5u});
}

void module_tests() {
    const auto root = std::filesystem::temp_directory_path() / "anypsp_module_tests";
    std::filesystem::create_directories(root / "ms0");
    const auto save = [&](const char* name, const std::vector<uint8_t>& data) {
        std::ofstream(root / "ms0" / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    };
    save("library.prx", make_module("library", true));
    save("user.prx", make_module("user", false));
    save("broken.prx", std::vector<uint8_t>(64, 0));
    std::vector<uint8_t> encrypted(0x200, 0); // only the marker of an encrypted file
    std::memcpy(encrypted.data(), "~PSP", 4);
    save("encrypted.prx", encrypted);
    save("protected.prx", {0, 'P', 'G', 'D', 0, 0, 0, 0});
    save("nothing.prx", {});
    encrypted.insert(encrypted.begin(), 0x40, 0); // the same with another header around it
    std::memcpy(encrypted.data(), "~SCE\x40", 5);
    save("wrapped.prx", encrypted);

    const std::string previous = anypsp::prx::get_vfs_root();
    anypsp::prx::set_vfs_root(root.string());
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    g_nids = &nids;
    anypsp::GuestMemory mem;
    anypsp::DispatchTable table;
    table.register_function(kRoot, &module_main);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.nids = &nids;
    ctx.dispatch_table = &table;
    ctx.r[29] = 0x09FFFF00u;
    EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08A00000u}), 5);
    anypsp::prx::set_vfs_root(previous);
    std::filesystem::remove_all(root);
}

constexpr uint32_t kTaskCode = 0x08A10000u, kTaskStack = 0x08A40000u;
constexpr uint32_t kRootReturns = 0x08A20108u, kTaskReturns = 0x08A10108u; // where their setjmp returns
std::string g_task_log;

/// Like a recompiled function with a setjmp: switches to the other stack `times` times.
void switch_stacks(CpuContext* ctx, char name, uint32_t returns, uint32_t times, void (*go)(CpuContext*, bool first)) {
    const anypsp::LongjmpFrame frame(ctx, {returns});
    const int local = name; // on the native stack
    for (volatile uint32_t round = 0;;) {
        try {
            g_task_log += static_cast<char>(local);
            if (round == times) return;
            go(ctx, round == 0u);
        } catch (const anypsp::GuestLongjmp& jump) {
            if (!frame.catches(jump)) throw;
            round = round + 1u;
        }
    }
}

void task_main(CpuContext* ctx) {
    switch_stacks(ctx, 'b', kTaskReturns, 2u, [](CpuContext* c, bool) {
        c->r[29] = 0x09FFFE00u;
        anypsp::guest_longjmp(c, kRootReturns);
    });
    // Ends the program from the stack of the task.
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {7u});
}

void stacks_main(CpuContext* ctx) {
    constexpr uint32_t kJal = 0x0C000000u;
    ctx->mem->write_u32(kRootReturns - 8u, kJal);
    ctx->mem->write_u32(kTaskReturns - 8u, kJal);
    switch_stacks(ctx, 'a', kRootReturns, 9u, [](CpuContext* c, bool first) {
        c->r[29] = first ? kTaskStack : kTaskStack - 0x40u;
        anypsp::guest_longjmp(c, first ? kTaskCode : kTaskReturns);
    });
}

/// A program that switches between tasks of its own inside of one thread.
void own_stack_tests() {
    anypsp::GuestMemory mem;
    anypsp::DispatchTable table;
    table.register_function(kRoot, &stacks_main);
    table.register_function(kTaskCode, &task_main);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.nids = g_nids;
    ctx.dispatch_table = &table;
    ctx.r[29] = 0x09FFFF00u;
    g_task_log.clear();
    EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08B00000u}), 7);
    EXPECT_EQ(g_task_log, std::string("ababab"));
}

uint32_t g_sdk_version = 0, g_list = 0;

/// Lets the list continue, as a handler does that added more drawing to it.
void on_ge_signal(CpuContext* ctx) {
    EXPECT_EQ(call(ctx, "sceGe_user", "sceGeListUpdateStallAddr", {g_list, 0u}), 0u);
}

void signal_main(CpuContext* ctx) {
    const auto ge = [&](const char* name, std::vector<uint32_t> args) {
        return call(ctx, "sceGe_user", name, std::move(args));
    };
    call(ctx, "SysMemUserForUser", "sceKernelSetCompiledSdkVersion", {g_sdk_version});
    const uint32_t callbacks[4] = {kCallback, 0u, 0u, 0u};
    ctx->mem->write_block(kScratch, callbacks, sizeof(callbacks));
    const uint32_t list[] = {0u, 0x0E010001u, 0x0C000000u, 0u, 0x0F000000u, 0x0C000000u}; // SUSPEND signal
    constexpr uint32_t start_address = kScratch + 0x100u;
    ctx->mem->write_block(start_address, list, sizeof(list));
    const uint32_t id = ge("sceGeSetCallback", {kScratch});
    g_list = ge("sceGeListEnQueue", {start_address, start_address, id, 0u});
    EXPECT_EQ(ge("sceGeListUpdateStallAddr", {g_list, start_address + 12u}), 0u);
    const uint32_t finished = ge("sceGeDrawSync", {1u}) == 0u ? 1u : 0u;
    if (finished == 0u) EXPECT_EQ(ge("sceGeListUpdateStallAddr", {g_list, 0u}), 0u);
    EXPECT_EQ(ge("sceGeDrawSync", {0u}), 0u);
    call(ctx, "SysMemUserForUser", "sceKernelSetCompiledSdkVersion", {0u});
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {finished});
}

/// Whether a stall address set by a signal handler reaches the GE depends on the SDK version.
void ge_signal_tests() {
    for (const auto& [version, arrives] : {std::pair{0u, 1}, {0x01000010u, 0}, {0x06060010u, 1}}) {
        g_sdk_version = version;
        anypsp::GuestMemory mem;
        anypsp::DispatchTable table;
        table.register_function(kRoot, &signal_main);
        table.register_function(kCallback, &on_ge_signal);
        CpuContext ctx;
        ctx.mem = &mem;
        ctx.nids = g_nids;
        ctx.dispatch_table = &table;
        ctx.r[29] = 0x09FFFF00u;
        EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08A00000u}), arrives);
    }
}

uint64_t g_finished_at = 0;
void on_ge_finish(CpuContext*) { g_finished_at = anypsp::host_now_us(); }

/// Drawing takes the time of a PSP: the program sees the GE at work and learns of the end later.
void busy_ge_main(CpuContext* ctx) {
    const auto ge = [&](const char* name, std::vector<uint32_t> args) {
        return call(ctx, "sceGe_user", name, std::move(args));
    };
    anypsp::host_clock_only_waits();
    const uint32_t callbacks[4] = {0u, 0u, kCallback, 0u};
    ctx->mem->write_block(kScratch, callbacks, sizeof(callbacks));
    const uint32_t id = ge("sceGeSetCallback", {kScratch});
    // 50000 vertices of 6 bytes take 1.5 ms at 333 MHz and 2.3 ms at 222 MHz.
    constexpr uint32_t start_address = kScratch + 0x100u;
    const uint32_t list[] = {0x12000000u | (2u << 7), 0x10080000u, 0x01A00000u, 0x0400C350u, 0x0F000000u, 0x0C000000u};
    ctx->mem->write_block(start_address, list, sizeof(list));
    for (const bool stalled : {false, true}) {
        g_finished_at = 0;
        const uint64_t begin = anypsp::host_now_us();
        const uint32_t end = stalled ? start_address + sizeof(list) : 0u; // as libgu does, after the END
        const uint32_t number = ge("sceGeListEnQueue", {start_address, end, id, 0u});
        EXPECT_EQ(ge("sceGeListSync", {number, 1u}), 2u);
        EXPECT_EQ(ge("sceGeDrawSync", {1u}), 2u);
        EXPECT_EQ(g_finished_at, uint64_t{0});
        kernel(ctx, "sceKernelDelayThread", {1000u});
        EXPECT_EQ(ge("sceGeDrawSync", {1u}), 2u);
        // A second list waits for the first.
        const uint32_t second = ge("sceGeListEnQueue", {start_address + 16u, 0u, 0xFFFFFFFFu, 0u});
        EXPECT_EQ(ge("sceGeListSync", {second, 1u}), 1u);
        EXPECT_EQ(ge("sceGeListSync", {number, 0u}), 0u);
        EXPECT_TRUE(g_finished_at - begin >= 2250u && g_finished_at - begin <= 2400u);
        EXPECT_EQ(ge("sceGeDrawSync", {0u}), 0u);
        EXPECT_EQ(ge("sceGeDrawSync", {1u}), 0u);
    }
    anypsp::host_clock_resume();
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {3u});
}

void busy_ge_tests() {
    anypsp::GuestMemory mem;
    anypsp::DispatchTable table;
    table.register_function(kRoot, &busy_ge_main);
    table.register_function(kCallback, &on_ge_finish);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.nids = g_nids;
    ctx.dispatch_table = &table;
    ctx.r[29] = 0x09FFFF00u;
    EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08A00000u}), 3);
}

bool g_drawn = false;
std::set<uint32_t> g_seen;
/// Has little time between its turns, like threads that play sound. Looks how far the GE is.
void sound_thread(CpuContext* ctx) {
    while (!g_drawn) {
        kernel(ctx, "sceKernelDelayThread", {200u});
        g_seen.insert(call(ctx, "sceGe_user", "sceGeGetCmd", {0xCFu}));
    }
    ctx->r[2] = 0;
}

/// A list that takes this computer long does not hold up more important threads.
void long_list_main(CpuContext* ctx) {
    g_drawn = false;
    start(ctx, kHigh, 0x10u);
    constexpr uint32_t start_address = 0x08A00000u, count = 1u << 20;
    std::vector<uint32_t> list(count);
    for (uint32_t i = 0; i < count; ++i) list[i] = 0xCF000000u | i; // colors of the fog
    list[count - 2] = 0x0F000000u;
    list[count - 1] = 0x0C000000u;
    ctx->mem->write_block(start_address, list.data(), count * 4u);
    g_seen.clear();
    call(ctx, "sceGe_user", "sceGeListEnQueue", {start_address, 0u, 0xFFFFFFFFu, 0u});
    EXPECT_EQ(call(ctx, "sceGe_user", "sceGeDrawSync", {0u}), 0u);
    g_drawn = true;
    EXPECT_TRUE(g_seen.size() >= 4u); // not only before and after
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {4u});
}

void long_list_tests() {
    anypsp::GuestMemory mem;
    anypsp::DispatchTable table;
    table.register_function(kRoot, &long_list_main);
    table.register_function(kHigh, &sound_thread);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.nids = g_nids;
    ctx.dispatch_table = &table;
    ctx.r[29] = 0x09FFFF00u;
    EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08F00000u}), 4);
}

/// The thread that runs module_start gets the stack and priority that the program declares.
void small_start_stack_main(CpuContext* ctx) {
    EXPECT_EQ(call(ctx, "SysMemUserForUser", "sceKernelTotalFreeMemSize", {}), 0x0A000000u - 0x08A00000u - 0x1000u);
    EXPECT_EQ(call(ctx, "ThreadManForUser", "sceKernelGetThreadCurrentPriority", {}), 0x18u);
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {4u});
}

void start_thread_tests() {
    anypsp::GuestMemory mem;
    anypsp::DispatchTable table;
    table.register_function(kRoot, &small_start_stack_main);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.nids = g_nids;
    ctx.dispatch_table = &table;
    anypsp::prx::write_start_arguments(&ctx, "ms0:/EBOOT.PBP");
    EXPECT_EQ(anypsp::prx::run_guest_main(
                  &ctx, kRoot, {.image_end = 0x08A00000u, .start_priority = 0x18u, .start_stack = 0xF80u}), 4);

    anypsp::loader::LoadedElf elf;
    EXPECT_EQ(elf.start_thread().stack_size, 0x40000u);
    const uint32_t words[] = {3u, 0x18u, 0x1000u, 0x80000000u};
    anypsp::loader::Segment segment;
    segment.vaddr = 0x08804000u;
    segment.filesz = segment.memsz = sizeof(words);
    segment.data.resize(sizeof(words));
    std::memcpy(segment.data.data(), words, sizeof(words));
    elf.segments.push_back(segment);
    auto& entry = elf.exports.emplace_back();
    entry.library = "root";
    entry.nid = anypsp::nid::compute_nid("module_start_thread_parameter");
    entry.target_addr = 0x08804000u;
    EXPECT_EQ(elf.start_thread().stack_size, 0x1000u);
    EXPECT_EQ(elf.start_thread().priority, 0x18u);
}

constexpr uint32_t kExitCallback = kRoot + 0x800u;
uint32_t g_exit_calls = 0;

void exit_callback(CpuContext* ctx) {
    ++g_exit_calls;
    call(ctx, "LoadExecForUser", "sceKernelExitGame", {});
}

void home_button_main(CpuContext* ctx) {
    ctx->mem->write_block(kNameAddr, "exit", 5);
    const uint32_t id = call(ctx, "ThreadManForUser", "sceKernelCreateCallback", {kNameAddr, kExitCallback, 0u});
    EXPECT_EQ(call(ctx, "LoadExecForUser", "sceKernelRegisterExitCallback", {id}), 0u);
    call(ctx, "sceImpose", "sceImposeSetHomePopup", {1u});
    call(ctx, "sceImpose", "sceImposeSetLanguageMode", {1u, 1u}); // English, X confirms
    for (int i = 0; i < 1200; ++i) call(ctx, "sceDisplay", "sceDisplayWaitVblankStartCB", {});
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {1u}); // nothing happened for 20 seconds
}

/// HOME asks whether to quit, with "No" selected. "Yes" calls the exit callback.
void home_button_tests() {
    anypsp::GuestMemory mem;
    anypsp::DispatchTable table;
    table.register_function(kRoot, &home_button_main);
    table.register_function(kExitCallback, &exit_callback);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.nids = g_nids;
    ctx.dispatch_table = &table;
    anypsp::prx::write_start_arguments(&ctx, "ms0:/EBOOT.PBP");
    std::atomic<bool> done{false};
    std::thread user([&] {
        using namespace anypsp::prx;
        while (!done) {
            for (const uint32_t button : {PSP_CTRL_HOME, PSP_CTRL_CROSS, PSP_CTRL_HOME, PSP_CTRL_UP, PSP_CTRL_CROSS}) {
                for (const uint32_t held : {button, 0u}) {
                    set_ctrl_state(held);
                    std::this_thread::sleep_for(std::chrono::milliseconds(80));
                }
            }
        }
        set_ctrl_state(0);
    });
    EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08A00000u}), 0);
    done = true;
    user.join();
    EXPECT_EQ(g_exit_calls, 1u);
    EXPECT_TRUE(!anypsp::prx::dialog_shown());
}

/// Homebrew with MEMSIZE in its PARAM.SFO gets 52 MB, everything else 24 MB.
void memory_size_main(CpuContext* ctx) {
    const auto sysmem = [&](const char* name, std::vector<uint32_t> args) {
        return call(ctx, "SysMemUserForUser", name, std::move(args));
    };
    constexpr uint32_t kMegabyte = 0x100000u;
    const bool large = ctx->mem->main_memory_size() == anypsp::LARGE_RAM_SIZE;
    const uint32_t end = large ? 0x0BC00000u : 0x0A000000u;
    EXPECT_TRUE(ctx->r[29] > end - 0x200u && ctx->r[29] < end);
    EXPECT_EQ(sysmem("sceKernelTotalFreeMemSize", {}), end - 0x08A00000u - 0x40000u);
    const uint32_t block = sysmem("sceKernelAllocPartitionMemory", {2u, kNameAddr, 0u, 40u * kMegabyte, 0u});
    EXPECT_EQ(block < 0x80000000u, large);
    if (large) {
        const uint32_t last = sysmem("sceKernelGetBlockHeadAddr", {block}) + 40u * kMegabyte - 4u;
        ctx->mem->write_u32(last, 0x12345678u);
        EXPECT_EQ(ctx->mem->read_u32(last | 0x40000000u), 0x12345678u);
    }
    call(ctx, "LoadExecForUser", "sceKernelExitGameWithStatus", {3u});
}

void memory_size_tests() {
    for (const bool large : {false, true}) {
        anypsp::GuestMemory mem;
        if (large) mem.use_large_memory();
        anypsp::DispatchTable table;
        table.register_function(kRoot, &memory_size_main);
        CpuContext ctx;
        ctx.mem = &mem;
        ctx.nids = g_nids;
        ctx.dispatch_table = &table;
        anypsp::prx::write_start_arguments(&ctx, "ms0:/EBOOT.PBP");
        EXPECT_EQ(mem.read_cstr(ctx.r[5]), "ms0:/EBOOT.PBP");
        EXPECT_EQ(anypsp::prx::run_guest_main(&ctx, kRoot, {.image_end = 0x08A00000u}), 3);
    }
}

void sysclib_tests() {
    anypsp::GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    const auto lib = [&](const char* name, std::vector<uint32_t> args) {
        return call(&ctx, "SysclibForKernel", name, std::move(args));
    };
    constexpr uint32_t a = 0x08920000u, b = 0x08920100u, out = 0x08920200u;
    mem.write_block(a, "hello world", 12);
    mem.write_block(b, "world", 6);
    EXPECT_EQ(lib("strlen", {a}), 11u);
    EXPECT_EQ(lib("strnlen", {a, 4u}), 4u);
    EXPECT_EQ(lib("strstr", {a, b}), a + 6u);
    EXPECT_EQ(lib("strchr", {a, 'o'}), a + 4u);
    EXPECT_EQ(lib("strrchr", {a, 'o'}), a + 7u);
    EXPECT_TRUE(static_cast<int32_t>(lib("strcmp", {a, b})) < 0);
    EXPECT_EQ(lib("strncmp", {a + 6u, b, 5u}), 0u);
    EXPECT_EQ(lib("memmove", {a + 2u, a, 5u}), a + 2u); // overlapping
    EXPECT_EQ(mem.read_cstr(a), std::string("hehelloorld"));
    mem.write_block(out, "xxxxxxxx", 8);
    EXPECT_EQ(lib("strncpy", {out, b, 7u}), out);
    EXPECT_EQ(mem.read_u8(out + 6u), 0u);
    EXPECT_EQ(mem.read_u8(out + 7u), static_cast<uint8_t>('x'));
    EXPECT_EQ(lib("strcat", {out, b}), out);
    EXPECT_EQ(mem.read_cstr(out), std::string("worldworld"));
    EXPECT_EQ(lib("toupper", {'q'}), static_cast<uint32_t>('Q'));

    mem.write_block(a, "one,,two", 9);
    mem.write_block(b, ",", 2);
    EXPECT_EQ(lib("strtok", {a, b}), a);
    EXPECT_EQ(lib("strtok", {0u, b}), a + 5u);
    EXPECT_EQ(lib("strtok", {0u, b}), 0u);
    mem.write_block(a, "-42z", 5);
    EXPECT_EQ(lib("strtol", {a, out, 10u}), static_cast<uint32_t>(-42));
    EXPECT_EQ(mem.read_u32(out), a + 3u);

    // Variadic arguments continue from the registers onto the stack at sp+0, and
    // 64-bit values start at an even argument.
    const char format[] = "%d|%05d|%-4s|%x|%#X|%c|%llu|%u";
    mem.write_block(a, format, sizeof(format));
    mem.write_block(b, "ab", 3);
    ctx.r[29] = 0x08930000u;
    mem.write_u32(ctx.r[29] + 0u, 'Z');
    mem.write_u32(ctx.r[29] + 4u, 0xdeadu);     // skipped for alignment
    mem.write_u32(ctx.r[29] + 8u, 1u);
    mem.write_u32(ctx.r[29] + 12u, 1u);         // 0x1'00000001
    mem.write_u32(ctx.r[29] + 16u, 4000000000u);
    const std::string expected = "-7|00042|ab  |beef|0XCAFE|Z|4294967297|4000000000";
    EXPECT_EQ(lib("sprintf", {out, a, static_cast<uint32_t>(-7), 42u, b, 0xbeefu, 0xcafeu, 'Z'}) > 0u, true);
    // sprintf has two fixed arguments, so six variadic ones fit in registers.
    mem.write_u32(ctx.r[29] + 0u, 1u);
    mem.write_u32(ctx.r[29] + 4u, 1u);
    mem.write_u32(ctx.r[29] + 8u, 4000000000u);
    EXPECT_EQ(lib("sprintf", {out, a, static_cast<uint32_t>(-7), 42u, b, 0xbeefu, 0xcafeu, 'Z'}),
              static_cast<uint32_t>(expected.size()));
    EXPECT_EQ(mem.read_cstr(out), expected);
    EXPECT_EQ(lib("snprintf", {out, 4u, b}), 2u);
    EXPECT_EQ(mem.read_cstr(out), std::string("ab"));
}

void kernel_alias_and_heap_tests() {
    anypsp::GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    for (const char* name : {"sceKernelCreateThread", "sceKernelStartThread", "sceKernelWaitSema",
                             "sceKernelSignalSema", "sceKernelWaitEventFlag", "sceKernelGetThreadId"}) {
        const auto* user = g_nids->lookup("ThreadManForUser", anypsp::nid::compute_nid(name));
        const auto* kern = g_nids->lookup("ThreadManForKernel", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(user && kern && user->handler == kern->handler);
    }
    const auto heap = [&](const char* name, std::vector<uint32_t> args) {
        return call(&ctx, "SysMemForKernel", name, std::move(args));
    };
    mem.write_block(kNameAddr, "t", 2);
    EXPECT_EQ(heap("sceKernelCreateHeap", {7u, 0x1000u, 1u, kNameAddr}), 0x800200d6u);
    EXPECT_EQ(heap("sceKernelCreateHeap", {1u, 0u, 1u, kNameAddr}), 0x800200dcu);
    EXPECT_EQ(heap("sceKernelCreateHeap", {1u, 0x1000u, 1u, 0u}), 0x80020001u);
    const uint32_t unused = heap("sceKernelPartitionTotalFreeMemSize", {1u});
    const uint32_t id = heap("sceKernelCreateHeap", {1u, 0x1000u, 1u, kNameAddr});
    EXPECT_TRUE(id < 0x80000000u);
    EXPECT_EQ(heap("sceKernelHeapTotalFreeSize", {id}), 0x1000u);
    const uint32_t p = heap("sceKernelAllocHeapMemory", {id, 100u});
    const uint32_t q = heap("sceKernelAllocHeapMemory", {id, 100u});
    EXPECT_TRUE(p != 0u && q >= p + 100u);
    EXPECT_EQ(heap("sceKernelHeapTotalFreeSize", {id}), 0x1000u - 224u);
    EXPECT_EQ(heap("sceKernelAllocHeapMemory", {id, 0xffffff00u}), 0u);
    const uint32_t big = heap("sceKernelAllocHeapMemory", {id, 0x2000u}); // the heap grows
    EXPECT_TRUE(big != 0u);
    EXPECT_EQ(heap("sceKernelFreeHeapMemory", {id, big}), 0u);
    EXPECT_EQ(heap("sceKernelFreeHeapMemory", {id, p}), 0u);
    EXPECT_TRUE(heap("sceKernelFreeHeapMemory", {id, p}) >= 0x80000000u); // double free
    EXPECT_EQ(heap("sceKernelAllocHeapMemory", {id, 64u}), p);            // the gap is reused
    EXPECT_EQ(heap("sceKernelDeleteHeap", {id}), 0u);
    EXPECT_EQ(heap("sceKernelPartitionTotalFreeMemSize", {1u}), unused);
    EXPECT_TRUE(heap("sceKernelDeleteHeap", {id}) >= 0x80000000u);
}

void sas_vag_tests() {
    anypsp::GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    constexpr uint32_t core = 0x08940000u, vag = 0x08941000u, out = 0x08942000u;
    const auto sas = [&](const char* name, std::vector<uint32_t> args) {
        args.insert(args.begin(), core);
        return call(&ctx, "sceSasCore", name, std::move(args));
    };
    EXPECT_EQ(sas("__sceSasGetGrain", {}), 0x80420100u); // not initialized
    EXPECT_EQ(sas("__sceSasInit", {64u, 32u, 0u, 44100u}), 0u);
    // One block (filter 0, shift 0) of constant nibble 1 = 0x1000, then the end marker.
    std::vector<uint8_t> blocks(32, 0x11);
    blocks[0] = 0; blocks[1] = 0;
    blocks[16] = 0; blocks[17] = 7;
    mem.write_block(vag, blocks.data(), blocks.size());
    EXPECT_EQ(sas("__sceSasSetVoice", {3u, vag, 30u, 0u}), 0x80420014u);
    EXPECT_EQ(sas("__sceSasSetVoice", {3u, vag, 32u, 0u}), 0u);
    EXPECT_EQ(sas("__sceSasSetVolume", {3u, 0x1000u, 0u, 0u, 0u}), 0u);
    EXPECT_EQ(sas("__sceSasSetADSR", {3u, 1u, 0x7FFFFFFFu, 0u, 0u, 0u}), 0u); // instant attack
    EXPECT_EQ(sas("__sceSasSetKeyOn", {3u}), 0u);
    EXPECT_EQ(sas("__sceSasCore", {out}), 0u);
    EXPECT_EQ(static_cast<int16_t>(mem.read_u16(out + 45u * 4u)), 0x1000);
    EXPECT_EQ(mem.read_u16(out + 45u * 4u + 2u), 0u);  // right volume is 0
    // The voice starts 32 samples late, and has 28 samples after a first silent one.
    EXPECT_EQ(mem.read_u16(out + 20u * 4u), 0u);
    EXPECT_EQ(mem.read_u16(out + 62u * 4u), 0u);
    EXPECT_EQ(sas("__sceSasGetEndFlag", {}), 0xFFFFFFFFu);
}

/// The C++ code that the recompiler writes for `words` at `base`.
std::string recompiled_source(uint32_t base, const std::vector<uint32_t>& words) {
    anypsp::loader::LoadedElf elf;
    anypsp::loader::Segment segment;
    segment.type = 1;
    segment.vaddr = base;
    segment.filesz = segment.memsz = static_cast<uint32_t>(words.size() * 4u);
    segment.flags = 5;
    segment.data.resize(segment.memsz);
    std::memcpy(segment.data.data(), words.data(), segment.data.size());
    elf.segments.push_back(segment);
    elf.entry_point = base;
    const auto dir = std::filesystem::temp_directory_path() /
                     ("anypsp-emit-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    anypsp::recompiler::emit_cpp_project(elf, anypsp::recompiler::analyze_cfg(elf), {dir.string(), false, "test"});
    std::ifstream in(dir / "recomp_funcs.cpp");
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    return source;
}

/// A branch in the delay slot of another one, with results from cpu/delayslot/branch of pspautotests. Each place
/// that runs sets its bits in $t0: 1 and 2 behind the two, 4 at the first one's target, 16 at the second one's.
void branch_in_delay_slot_tests() {
    constexpr uint32_t base = 0x08958000u, kFirst = base + 32u, kSecond = base + 48u;
    const auto jump = [](uint32_t op, uint32_t target) { return op << 26 | (target >> 2 & 0x3FFFFFFu); };
    // In the first place a branch to kFirst has 7 words to go, in the second one to kSecond 10.
    const uint32_t j1 = jump(2, kFirst), jal1 = jump(3, kFirst), jr1 = 0x03000008u, jalr1 = 0x0300F809u;
    const uint32_t beq1 = 0x10000007u, bne1 = 0x14000007u, bnel1 = 0x54000007u, bgezal1 = 0x04110007u, bltzall1 = 0x04120007u;
    const uint32_t j2 = jump(2, kSecond), jal2 = jump(3, kSecond), jalr2 = 0x01E0F809u;
    const uint32_t beq2 = 0x1000000Au, bne2 = 0x1400000Au, bnel2 = 0x5400000Au, bgezal2 = 0x0411000Au, bltzal2 = 0x0410000Au;
    struct Case {
        uint32_t first, second, ran, link; // the link from `base`, 0: none
    };
    const Case cases[] = {
        {j1, j2, 16, 0},         {j1, jal2, 16, 32},      {j1, bne2, 4, 0},        {j1, bltzal2, 4, 32},
        {jal1, beq2, 16, 8},     {jal1, jal2, 16, 32},    {jr1, jalr2, 16, 32},    {jalr1, bnel2, 4, 8},
        {beq1, j2, 4, 0},        {beq1, jal2, 4, 12},     {beq1, beq2, 16, 0},     {beq1, bgezal2, 16, 12},
        {bgezal1, j2, 4, 8},     {bgezal1, beq2, 16, 8},  {bne1, j2, 17, 0},       {bne1, jal2, 17, 12},
        {bne1, bne2, 3, 0},      {bne1, bnel2, 2, 0},     {bnel1, j2, 17, 0},      {bnel1, jal2, 17, 0},
        {bnel1, beq2, 3, 0},     {bltzall1, jalr2, 17, 8}, {bltzall1, bgezal2, 3, 8},
    };
    anypsp::GuestMemory mem;
    const auto place = [&](uint32_t at, uint32_t bits, uint32_t more) {
        mem.write_u32(at, 0x35080000u | bits); // ori $t0, $t0, bits
        mem.write_u32(at + 4u, more);
        mem.write_u32(at + 8u, 0x03200008u); // jr $t9
        mem.write_u32(at + 12u, 0u);
    };
    constexpr uint32_t kEnd = 0x0895F000u;
    anypsp::DispatchTable table;
    table.register_function(kEnd, [](CpuContext* ctx) { ctx->halted = true; });
    for (const auto& test : cases) {
        CpuContext ctx;
        ctx.mem = &mem;
        ctx.dispatch_table = &table;
        mem.write_u32(base, test.first);
        mem.write_u32(base + 4u, test.second);
        place(base + 8u, 1, 0x35080002u);
        place(kFirst, 4, 0u);
        place(kSecond, 16, 0u);
        ctx.r[15] = kSecond; // $t7
        ctx.r[24] = kFirst;  // $t8
        ctx.r[25] = kEnd;    // $t9
        ctx.r[29] = 0x08951000u;
        anypsp::run_interpreter(&ctx, base, 100);
        EXPECT_EQ(ctx.r[8], test.ran);
        EXPECT_EQ(ctx.r[31], test.link == 0u ? 0u : base + test.link);
    }

    // A function that uses bgezal as a plain jump, twice, and then returns: with and without a frame of its own.
    for (const uint32_t frame : {0u, 32u}) {
        const uint32_t code[] = {
            0x04110003u, 0u, 0x35080001u, 0u, // bgezal $zero, +3 words; what is left out sets a bit
            0x04110003u, 0u, 0x35080001u, 0u,
            0x01E0F825u, 0x03E00008u, 0x27BD0000u | frame, // or $ra, $t7, $zero; jr $ra; addiu $sp, $sp, frame
        };
        mem.write_block(base, code, sizeof(code));
        CpuContext ctx;
        ctx.mem = &mem;
        ctx.dispatch_table = &table;
        ctx.r[15] = kEnd; // where the caller goes on, by itself
        ctx.r[29] = 0x08951000u;
        anypsp::run_interpreter(&ctx, base, 100);
        EXPECT_TRUE(!ctx.halted);
        EXPECT_EQ(ctx.r[8], 0u);
        EXPECT_EQ(ctx.r[29], 0x08951000u + frame);
    }
    // The same when the function ends with a jump to recompiled code.
    constexpr uint32_t kTail = 0x0895E000u;
    table.register_function(kTail, [](CpuContext* ctx) { ctx->r[8] |= 2u; });
    const uint32_t tail[] = {0x04110003u, 0u, 0x35080001u, 0u, 0x01E0F825u, jump(2, kTail), 0u};
    mem.write_block(base, tail, sizeof(tail));
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.dispatch_table = &table;
    ctx.r[15] = kEnd;
    ctx.r[29] = 0x08951000u;
    anypsp::dispatch(&ctx, base);
    EXPECT_EQ(ctx.r[8], 2u);
    // And with a call whose code returns for this function.
    constexpr uint32_t kReturns = 0x0895E100u;
    table.register_function(kReturns, [](CpuContext* ctx) {
        ctx->r[8] |= 4u;
        ctx->r[29] += 32u;
        ctx->r[31] = kEnd;
    });
    const uint32_t leaves[] = {jump(3, kReturns), 0u, 0x35080001u, 0x03E00008u, 0u};
    mem.write_block(base, leaves, sizeof(leaves));
    ctx.r[8] = 0u;
    ctx.r[31] = kEnd;
    anypsp::dispatch(&ctx, base);
    EXPECT_EQ(ctx.r[8], 4u);

    // A real call with data behind it, which the called code reads and skips.
    const uint32_t skips[] = {
        0x03E0C825u, 0x04110005u, 0u, 0x12345678u, // or $t9, $ra, $zero; bgezal $zero, sub; nop; the data
        0x35080008u, 0x03200008u, 0u,              // ori $t0, $t0, 8; jr $t9; nop
        0x8FEA0000u, 0x27FF0004u, 0x03E00008u, 0u, // sub: lw $t2, 0($ra); addiu $ra, $ra, 4; jr $ra; nop
    };
    mem.write_block(base, skips, sizeof(skips));
    ctx.r[8] = ctx.r[10] = 0u;
    ctx.r[31] = kEnd;
    ctx.r[29] = 0x08951000u;
    anypsp::dispatch(&ctx, base);
    EXPECT_EQ(ctx.r[10], 0x12345678u);
    EXPECT_EQ(ctx.r[8], 8u);
    EXPECT_TRUE(!ctx.halted);

    // Recompiled code leaves the two branches to the interpreter.
    const std::string source = recompiled_source(base, {beq1, j2, 0u, 0x03E00008u, 0u, 0u, 0u, 0u, 0x03E00008u, 0u, 0u, 0u, 0x03E00008u, 0u});
    EXPECT_TRUE(source.find("anypsp::run_interpreter(ctx, 0x08958000u); return;") != std::string::npos);
}

/// misc/dcache of pspautotests, and functions that nobody knows (modules/unresolved).
void cache_range_and_unknown_import_tests() {
    anypsp::GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.pc = 0x08900000u; // called from the program
    const auto util = [&](const char* name, uint32_t address, uint32_t size) { return call(&ctx, "UtilsForUser", name, {address, size}); };
    for (const char* name : {"sceKernelDcacheWritebackRange", "sceKernelDcacheWritebackInvalidateRange"}) {
        EXPECT_EQ(util(name, 0x08900004u, 4u), 0u);
        EXPECT_EQ(util(name, 0x08900004u, 0x7FFFFFFFu), 0u);
        EXPECT_EQ(util(name, 0x08900004u, 0xFFFFFFFCu), 0x80000104u);
    }
    const char* const invalidate = "sceKernelDcacheInvalidateRange";
    EXPECT_EQ(util(invalidate, 0x08900040u, 64u), 0u);
    EXPECT_EQ(util(invalidate, 0x08900004u, 0u), 0u);
    EXPECT_EQ(util(invalidate, 0x08900040u, 96u), 0x8002044Cu);
    EXPECT_EQ(util(invalidate, 0x08900020u, 64u), 0x8002044Cu);
    EXPECT_EQ(util(invalidate, 0x7FFFFFFFu, 64u), 0x800200D3u);
    EXPECT_EQ(util(invalidate, 0x08900040u, 0u - 64u), 0x800200D3u);
    // The same for one of the caches (uOFW, sysmem/start.S and utils.c).
    for (const char* name : {"sceKernelL1DcacheWritebackRange", "sceKernelL1DcacheWritebackInvalidateRange"}) {
        EXPECT_EQ(util(name, 0x08900004u, 4u), 0u);
        EXPECT_EQ(util(name, 0x08900004u, 0xFFFFFFFCu), 0x80000104u);
    }
    for (const char* name : {"sceKernelL1DcacheInvalidateRange", "sceKernelL1DcachePurgeRange", "sceKernelDcachePurgeRange"}) {
        EXPECT_EQ(util(name, 0x08900040u, 64u), 0u);
        EXPECT_EQ(util(name, 0x08900020u, 64u), 0x8002044Cu);
        EXPECT_EQ(util(name, 0x88900040u, 64u), 0x800200D3u);
    }
    EXPECT_EQ(util("sceKernelL2cacheWritebackRange", 0x08900004u, 0xFFFFFFFCu), 0u);
    EXPECT_EQ(util("sceKernelIcacheInvalidateRange", 0x08900004u, 3u), 0u);
    EXPECT_EQ(util("sceKernelIcacheInvalidateRange", 0x88900000u, 64u), 0x800200D3u);
    ctx.r[4] = 0x08900004u, ctx.r[5] = 64u;
    g_nids->lookup("UtilsForKernel", 0xF192F2ECu)->handler(&ctx); // sceKernelL2cacheInvalidateRange
    EXPECT_EQ(ctx.r[2], 0x8002044Cu);

    ctx.nids = g_nids;
    anypsp::call_guest_import(&ctx, "sceRtc", 0xDEADBEEFu);
    EXPECT_EQ(ctx.r[2], 0x8002013Au);
    // One that a PSP has and AnyPSP does not is still reported.
    anypsp::nid::NidRegistry nids;
    nids.register_handler("sceExample", 0x12345678u, "sceExampleCall", nullptr, false);
    ctx.nids = &nids;
    bool reported = false;
    try {
        anypsp::call_guest_import(&ctx, "sceExample", 0x12345678u);
    } catch (const std::exception&) {
        reported = true;
    }
    EXPECT_TRUE(reported);
}

void control_flow_tests() {
    // Falling back to the interpreter in the middle of a function: $ra is still
    // the inner call's value and the real one is on the stack. The interpreter
    // must stop at `jr $ra` instead of running the caller's code.
    anypsp::GuestMemory mem;
    CpuContext ctx;
    ctx.mem = &mem;
    constexpr uint32_t code = 0x08950000u, caller = 0x08950100u;
    mem.write_u32(code + 0u, 0x8FBF0000u);    // lw $ra, 0($sp)
    mem.write_u32(code + 4u, 0x03E00008u);    // jr $ra
    mem.write_u32(code + 8u, 0x24020005u);    // addiu $v0, $zero, 5
    mem.write_u32(caller + 0u, 0x24100063u);  // addiu $s0, $zero, 99 (must not run)
    mem.write_u32(caller + 4u, 0x03E00008u);
    ctx.r[29] = 0x08951000u;
    mem.write_u32(ctx.r[29], caller);
    ctx.r[31] = code;
    anypsp::run_interpreter(&ctx, code, 100);
    EXPECT_EQ(ctx.r[2], 5u);
    EXPECT_EQ(ctx.r[16], 0u);

    EXPECT_EQ(std::bit_cast<int32_t>(anypsp::fpu_int_bits(1.0e20f)), INT32_MAX);
    EXPECT_EQ(std::bit_cast<int32_t>(anypsp::fpu_int_bits(-1.0e20f)), INT32_MIN);
    ctx.fcr31 = 3u; // round toward minus infinity
    EXPECT_EQ(std::bit_cast<int32_t>(anypsp::fpu_cvt_w(&ctx, -1.5f)), -2);

    // Recompile a float comparison with a branch, and a bounds-checked switch.
    const uint32_t base = 0x08960000u;
    const std::vector<uint32_t> words = {
        0x4600083Cu,                 // 00 c.lt.s $f1, $f0
        0x45000003u,                 // 04 bc1f  0x14
        0x00000000u,                 // 08 nop
        0x24020001u,                 // 0C addiu $v0, $zero, 1
        0x24030002u,                 // 10 addiu $v1, $zero, 2
        0x2C820002u,                 // 14 sltiu $v0, $a0, 2
        0x10400009u,                 // 18 beq   $v0, $zero, 0x40
        0x00042080u,                 // 1C sll   $a0, $a0, 2
        0x3C020896u,                 // 20 lui   $v0, 0x0896
        0x24420060u,                 // 24 addiu $v0, $v0, 0x60
        0x00441021u,                 // 28 addu  $v0, $v0, $a0
        0x8C420000u,                 // 2C lw    $v0, 0($v0)
        0x00400008u,                 // 30 jr    $v0
        0x00000000u,                 // 34 nop
        0x24050011u,                 // 38 case 0
        0x24050022u,                 // 3C case 1
        0x03E00008u,                 // 40 jr    $ra
        0x00000000u,                 // 44 nop
        0, 0, 0, 0, 0, 0,
        base + 0x38u, base + 0x3Cu,  // 60 jump table
    };
    const std::string source = recompiled_source(base, words);
    EXPECT_TRUE(source.find("_taken = (false)") == std::string::npos);
    EXPECT_TRUE(source.find("_taken = ((ctx->fcr31 & anypsp::FPU_CONDITION_BIT) == 0u)") != std::string::npos);
    EXPECT_TRUE(source.find("case 0x08960038u: goto L_08960038;") != std::string::npos);
    EXPECT_TRUE(source.find("case 0x0896003Cu: goto L_0896003C;") != std::string::npos);
}

void replaced_code_tests() {
    // The recompiled form of `jr $ra; addiu $v0, $zero, 1`, which the program then overwrites.
    constexpr uint32_t code = 0x08970000u;
    static bool replaced = false;
    static const auto native = [](CpuContext* ctx) {
        if (replaced) return anypsp::run_replaced_code(ctx, code);
        ctx->r[2] = 1;
        ctx->r[3] = 1; // only the recompiled code does this
    };
    anypsp::GuestMemory mem;
    anypsp::DispatchTable table;
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.dispatch_table = &table;
    mem.write_u32(code, 0x03E00008u);
    mem.write_u32(code + 4u, 0x24020001u);
    table.register_code(code, 8, anypsp::code_checksum({mem.host_ptr(code, 8), 8}), native, &replaced);
    const auto run = [&](bool direct) {
        ctx.r[2] = ctx.r[3] = 0;
        ctx.r[31] = 0x08980000u;
        if (direct) native(&ctx);
        else anypsp::dispatch(&ctx, code);
        return ctx.r[2] * 10u + ctx.r[3];
    };
    table.check_code(mem);
    EXPECT_EQ(run(false), 11u);
    mem.write_u32(code + 4u, 0x24020002u); // addiu $v0, $zero, 2
    table.check_code(mem, code + 8u, 64); // somewhere else
    EXPECT_EQ(run(false), 11u);
    table.check_code(mem, (code + 4u) | 0x40000000u, 4);
    EXPECT_EQ(run(false), 20u);
    EXPECT_EQ(run(true), 20u);
    mem.write_u32(code + 4u, 0x24020001u);
    table.check_code(mem);
    EXPECT_EQ(run(true), 11u);
    EXPECT_TRUE(!replaced);

    // Programs that change their own code tell only the CPU: `cache 0x08, 4($a0); jr $ra; nop`.
    constexpr uint32_t flush = code + 0x200u;
    mem.write_u32(flush, 0xBC880004u);
    mem.write_u32(flush + 4u, 0x03E00008u);
    mem.write_u32(flush + 8u, 0u);
    const auto forget = [&](uint32_t address) {
        ctx.r[4] = address;
        ctx.r[31] = 0x08980000u;
        anypsp::dispatch(&ctx, flush);
    };
    mem.write_u32(code + 4u, 0x24020002u);
    forget(code + 64u); // the next line
    EXPECT_EQ(run(true), 11u);
    forget(code);
    EXPECT_EQ(run(true), 20u);
    EXPECT_EQ(run(false), 20u);
    mem.write_u32(code + 4u, 0x24020001u);
    forget(code | 0x40000000u);
    EXPECT_EQ(run(true), 11u);
    EXPECT_EQ(run(false), 11u);

    // A range elsewhere: a small one leaves this code in the cache, one of the size of the cache does not.
    const auto forget_range = [&](uint32_t size) {
        ctx.r[4] = code + 0x10000u;
        ctx.r[5] = size;
        anypsp::prx::sceKernelIcacheInvalidateRange(&ctx);
    };
    mem.write_u32(code + 4u, 0x24020002u);
    forget_range(0x3FC0u);
    EXPECT_EQ(run(true), 11u);
    forget_range(0x4000u);
    EXPECT_EQ(run(true), 20u);
    mem.write_u32(code + 4u, 0x24020001u);
    forget_range(0x4000u);
    EXPECT_EQ(run(true), 11u);

    // While other code is there, it is saved, and then runs as native code as well.
    const auto folder = std::filesystem::temp_directory_path() / "anypsp_recorded_code";
    anypsp::RecordedCode recorded;
    {
        anypsp::CodeRecorder recorder(folder.string(), mem, table);
        mem.write_u32(code + 4u, 0x24020002u);
        table.check_code(mem);
        EXPECT_EQ(run(true), 20u);
        EXPECT_EQ(recorder.recorded().size(), 1u);
        recorded = recorder.recorded().at(0);
    }
    EXPECT_TRUE(recorded.entries == std::set<uint32_t>{code});
    EXPECT_EQ(recorded.pages.at(code).code.count(), 2u);
    const auto file = std::filesystem::directory_iterator(folder)->path();
    EXPECT_TRUE(file.filename().string().starts_with("08970000_"));
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::filesystem::remove_all(folder);
    EXPECT_TRUE(anypsp::RecordedCode::from_file(bytes).to_file() == recorded.to_file());
    bool refused = false;
    try {
        (void)anypsp::RecordedCode::from_file({bytes.data(), bytes.size() - 1u});
    } catch (const std::runtime_error&) {
        refused = true;
    }
    EXPECT_TRUE(refused);
    auto other = recorded;
    EXPECT_TRUE(other.merge(recorded));
    other.pages.at(code).bytes[4] = 3;
    EXPECT_TRUE(!other.merge(recorded));

    static bool other_replaced = false;
    table.register_code(code, 8, anypsp::code_checksum({mem.host_ptr(code, 8), 8}), [](CpuContext* ctx) {
        ctx->r[2] = 2;
        ctx->r[3] = 2;
    }, &other_replaced, false);
    EXPECT_TRUE(other_replaced);
    table.check_code(mem);
    EXPECT_TRUE(!other_replaced && replaced);
    EXPECT_EQ(run(true), 22u);
    mem.write_u32(code + 4u, 0x24020001u);
    table.check_code(mem);
    EXPECT_TRUE(other_replaced && !replaced);
    EXPECT_EQ(run(false), 11u);
    mem.write_u32(code + 4u, 0x24020003u); // neither of them
    table.check_code(mem);
    EXPECT_EQ(run(true), 30u);
}

/// setjmp in one function, longjmp two calls further down.
/// A function that keeps its return address in another register than $ra, and returns with that. A setjmp in the
/// firmware does so. Its caller must go on once, whoever runs the two.
void return_by_other_register_tests() {
    constexpr uint32_t base = 0x08990000u, stub = base + 0x100u;
    const auto outer = [](uint32_t helper) {
        return std::vector<uint32_t>{
            0x27BDFFF0u, 0xAFBF000Cu,                   // addiu $sp, $sp, -16; sw $ra, 12($sp)
            0x0C000000u | (helper >> 2u), 0x00000000u,  // jal helper; nop
            0x26100001u,                                // addiu $s0, $s0, 1
            0x8FBF000Cu, 0x03E00008u, 0x27BD0010u,      // lw $ra; jr $ra; addiu $sp, $sp, 16
        };
    };
    const uint32_t helper[] = {0x03E01825u, 0x0E264018u, 0x00000000u, 0x00600008u, 0x00000000u, 0, 0, 0,
                               0x03E00008u, 0x00000000u}; // 40: or $v1, $ra, $zero; jal 60; nop; jr $v1; nop. 60: jr $ra; nop
    anypsp::GuestMemory mem;
    mem.write_block(base + 0x40u, helper, sizeof(helper));
    enum class Helper { Interpreted, InOtherModule, Recompiled };
    for (const Helper kind : {Helper::Interpreted, Helper::InOtherModule, Helper::Recompiled}) {
        for (const bool outer_recompiled : {false, true}) {
            anypsp::DispatchTable table;
            CpuContext ctx;
            ctx.mem = &mem;
            ctx.dispatch_table = &table;
            const auto code = outer(kind == Helper::InOtherModule ? stub : base + 0x40u);
            mem.write_block(base, code.data(), code.size() * 4u);
            table.register_function(stub, [](CpuContext* c) { anypsp::dispatch(c, base + 0x40u); });
            const auto recompiled = [](CpuContext* c) {
                c->r[3] = c->r[31];
                c->r[31] = base + 0x4Cu;
                anypsp::jump(c, c->r[3]);
            };
            if (kind == Helper::Recompiled) table.register_function(base + 0x40u, recompiled);
            ctx.r[29] = 0x08997000u;
            ctx.r[31] = 0x08999000u;
            if (!outer_recompiled) {
                anypsp::dispatch(&ctx, base);
            } else { // as the recompiler writes it
                ctx.r[31] = base + 0x10u;
                if (kind == Helper::Recompiled) anypsp::call(&ctx, recompiled);
                else anypsp::dispatch(&ctx, kind == Helper::InOtherModule ? stub : base + 0x40u);
                ++ctx.r[16];
            }
            EXPECT_EQ(ctx.r[16], 1u);
            EXPECT_EQ(ctx.r[29], 0x08997000u);
            EXPECT_EQ(ctx.jump_target, 0u);
        }
    }
}

void longjmp_tests() {
    constexpr uint32_t base = 0x08990000u, buffer = 0x08998000u;
    const std::vector<uint32_t> words = {
        // 00: outer
        0x27BDFFF0u, 0xAFBF000Cu,              // addiu $sp, $sp, -16; sw $ra, 12($sp)
        0x3C040899u, 0x0E264020u, 0x34848000u, // lui $a0; jal setjmp; ori $a0, $a0, 0x8000
        0x14400004u, 0x00000000u,              // 14 bne $v0, $zero, 0x28; nop
        0x0E264010u, 0x00000000u,              // 1C jal middle; nop
        0x24020063u,                           // 24 addiu $v0, $zero, 99 (must not run)
        0x8FBF000Cu, 0x03E00008u, 0x27BD0010u, // 28 lw $ra; jr $ra; addiu $sp, $sp, 16
        0, 0, 0,
        // 40: middle
        0x27BDFFF0u, 0xAFBF000Cu,              // its frame is never left properly
        0x3C040899u, 0x34848000u,
        0x0E264030u, 0x24050007u,              // jal longjmp; addiu $a1, $zero, 7
        0x24100001u,                           // addiu $s0, $zero, 1 (must not run)
        0x8FBF000Cu, 0x03E00008u, 0x27BD0010u,
        0, 0, 0, 0, 0, 0,
        // 80: setjmp
        0xAC900000u, 0xAC9D0020u, 0xAC9F002Cu, 0x03E00008u, 0x00001021u,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        // C0: longjmp
        0x8C900000u, 0x8C9D0020u, 0x8C9F002Cu, 0x03E00008u, 0x00A01021u,
    };
    anypsp::GuestMemory mem;
    mem.write_block(base, words.data(), words.size() * 4u);
    static const auto jump = [](CpuContext* ctx) { // what the recompiler makes of longjmp
        ctx->r[29] = ctx->mem->read_u32(ctx->r[4] + 0x20u);
        ctx->r[2] = ctx->r[5];
        anypsp::guest_longjmp(ctx, ctx->mem->read_u32(ctx->r[4] + 0x2Cu));
    };
    for (const bool compiled : {false, true}) {
        anypsp::DispatchTable table;
        CpuContext ctx;
        ctx.mem = &mem;
        ctx.dispatch_table = &table;
        if (compiled) table.register_function(base + 0xC0u, jump);
        ctx.r[29] = 0x08997000u;
        ctx.r[31] = 0x08999000u;
        anypsp::run_interpreter(&ctx, base, 100);
        EXPECT_EQ(ctx.r[2], 7u);
        EXPECT_EQ(ctx.r[16], 0u);
        EXPECT_EQ(ctx.r[29], 0x08997000u);
        EXPECT_EQ(mem.read_u32(buffer + 0x2Cu), base + 0x14u);
    }
    EXPECT_TRUE(anypsp::is_longjmp_target({base + 0x14u, 100u}, 116u, std::array{base + 0x14u}));
    EXPECT_TRUE(!anypsp::is_longjmp_target({base + 0x14u, 100u}, 100u, std::array{base + 0x14u})); // a later call of it

    anypsp::loader::LoadedElf elf;
    anypsp::loader::Segment segment;
    segment.type = 1;
    segment.vaddr = base;
    segment.filesz = segment.memsz = static_cast<uint32_t>(words.size() * 4u);
    segment.flags = 5;
    segment.data.resize(segment.memsz);
    std::memcpy(segment.data.data(), words.data(), segment.data.size());
    elf.segments.push_back(segment);
    elf.entry_point = base;
    const auto dir = std::filesystem::temp_directory_path() /
                     ("anypsp-jump-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    anypsp::recompiler::emit_cpp_project(elf, anypsp::recompiler::analyze_cfg(elf), {dir.string(), false, "test"});
    std::ifstream in(dir / "recomp_funcs.cpp");
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    EXPECT_TRUE(source.find("case 0x08990014u: goto L_08990014;") != std::string::npos);
    EXPECT_TRUE(source.find("anypsp::LongjmpFrame frame(ctx, {0x08990014u})") != std::string::npos);
    EXPECT_TRUE(source.find("anypsp::guest_longjmp(ctx, _tgt);") != std::string::npos);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/// A function without a jump at its end runs on into the next one.
void function_end_tests() {
    constexpr uint32_t base = 0x08804000u;
    const std::vector<uint32_t> words = {
        0x0E201006u, 0x00000000u, // 00 jal 0x18; nop
        0x0E201007u, 0x00000000u, // 08 jal 0x1C; nop
        0x03E00008u, 0x00000000u, // 10 jr $ra; nop
        0x24020001u,              // 18 addiu $v0, $zero, 1
        0x03E00008u, 0x24030002u, // 1C jr $ra; addiu $v1, $zero, 2
    };
    anypsp::loader::LoadedElf elf;
    anypsp::loader::Segment segment;
    segment.type = 1;
    segment.vaddr = base;
    segment.flags = 5;
    segment.filesz = segment.memsz = static_cast<uint32_t>(words.size() * 4u);
    const auto* bytes = reinterpret_cast<const uint8_t*>(words.data());
    segment.data.assign(bytes, bytes + segment.filesz);
    elf.segments.push_back(segment);
    elf.entry_point = base;
    const auto dir = std::filesystem::temp_directory_path() /
                     ("anypsp-end-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    anypsp::recompiler::emit_cpp_project(elf, anypsp::recompiler::analyze_cfg(elf), {dir.string(), false, "test"});
    std::ifstream in(dir / "recomp_funcs.cpp");
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const size_t start = source.find("// Function at 0x08804018u"), end = source.find("// Function at 0x0880401Cu");
    EXPECT_TRUE(start != std::string::npos && end != std::string::npos && start < end);
    EXPECT_TRUE(source.substr(start, end - start).find("func_0880401C(ctx);") != std::string::npos);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/// A program as large as a game's must not end up in one source file.
/// Functions that only data, separate halves of an address, or a jump over another function lead to.
void function_search_tests() {
    constexpr uint32_t base = 0x08804000u;
    const std::vector<uint32_t> words = {
        // 00: starts with half of the address 0x08804058, then branches over the next function
        0x3C020880u, 0x00000000u, 0x24424058u, // lui $v0, 0x0880; nop; addiu $v0, $v0, 0x4058
        0x0E20100Au, 0x00000000u,              // 0C jal 0x28; nop
        0x1000000Au, 0x00000000u,              // 14 b 0x40; nop
        0x00000000u, 0x00000000u, 0x00000000u,
        0x24020001u, 0x24020002u,              // 28: a function; 2C is reached by a jump from 48
        0x03E00008u, 0x00000000u, 0x00000000u, 0x00000000u,
        0x24020003u, 0x00000000u,              // 40: the rest of the first function
        0x0A20100Bu, 0x00000000u,              // 48 j 0x2C; nop
        0x03E00008u, 0x00000000u,              // 50: nothing leads here
        0x03E00008u, 0x24020004u,              // 58: only its address in two halves
        0x03E00008u, 0x24020005u,              // 60: only the pointer in the data
        0x00000001u, 0x03E00008u, 0x00000000u, // 68: starts with something that is not an instruction
    };
    const std::vector<uint32_t> data = {base + 0x60u, 12345u, base + 0x40u};
    anypsp::loader::LoadedElf elf;
    for (const auto* content : {&words, &data}) {
        anypsp::loader::Segment segment;
        segment.type = 1;
        segment.vaddr = content == &words ? base : base + 0x1000u;
        segment.flags = content == &words ? 5u : 6u;
        segment.filesz = segment.memsz = static_cast<uint32_t>(content->size() * 4u);
        const auto* bytes = reinterpret_cast<const uint8_t*>(content->data());
        segment.data.assign(bytes, bytes + segment.filesz);
        elf.segments.push_back(std::move(segment));
    }
    elf.entry_point = base;
    auto cfg = anypsp::recompiler::analyze_cfg(elf);
    for (const uint32_t start : {0x00u, 0x28u, 0x40u, 0x50u, 0x58u, 0x60u}) EXPECT_EQ(cfg.functions.count(base + start), 1u);
    EXPECT_EQ(cfg.functions.count(base + 0x68u), 0u);
    EXPECT_EQ(cfg.functions.at(base + 0x28u).entries.count(base + 0x2Cu), 1u);
    const uint32_t seen = base + 0x68u;
    cfg = anypsp::recompiler::analyze_cfg(elf, {&seen, 1});
    EXPECT_EQ(cfg.functions.count(seen), 1u);
}

void large_program_tests() {
    constexpr uint32_t base = 0x08804000u, functions = 6000;
    std::vector<uint32_t> words;
    for (uint32_t i = 0; i < functions; ++i) {
        words.push_back(0x27BDFFF0u); // addiu $sp, $sp, -16
        words.push_back(0x10000001u); // b to the instruction after the next
        words.push_back(0u);
        words.push_back(0x24020000u | i);
        words.push_back(0x03E00008u); // jr $ra
        words.push_back(0x27BD0010u);
    }
    anypsp::loader::LoadedElf elf;
    anypsp::loader::Segment segment;
    segment.type = 1;
    segment.vaddr = base;
    segment.filesz = segment.memsz = static_cast<uint32_t>(words.size() * 4u);
    segment.flags = 5;
    segment.data.resize(segment.memsz);
    std::memcpy(segment.data.data(), words.data(), segment.data.size());
    elf.segments.push_back(segment);
    elf.entry_point = base;
    const auto dir = std::filesystem::temp_directory_path() /
                     ("anypsp-large-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "recomp_funcs_2.cpp") << "left over";
    std::ofstream(dir / "recomp_funcs_3.cpp") << "left over";
    std::ofstream(dir / "recomp_funcs_4.cpp") << "left over";
    const auto summary = anypsp::recompiler::emit_cpp_project(elf, anypsp::recompiler::analyze_cfg(elf),
                                                              {dir.string(), false, "test"});
    EXPECT_EQ(summary.functions_emitted, size_t{functions});
    size_t defined = 0, files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        const auto name = entry.path().filename().string();
        if (name.rfind("recomp_funcs", 0) != 0 || entry.path().extension() != ".cpp") continue;
        ++files;
        EXPECT_TRUE(entry.file_size() < 1'100'000u);
        std::ifstream in(entry.path());
        for (std::string line; std::getline(in, line);) {
            defined += line.rfind("void func_", 0) == 0 ? 1u : 0u;
            EXPECT_TRUE(line.find("ctx->r[0] == ctx->r[0]") == std::string::npos);
        }
    }
    EXPECT_TRUE(files > 1u);
    std::ifstream project(dir / "CMakeLists.txt");
    size_t listed = 0;
    for (std::string line; std::getline(project, line);) listed += line.find("recomp_funcs") != std::string::npos ? 1u : 0u;
    project.close();
    EXPECT_EQ(files, listed); // and nothing is left over from before
    EXPECT_EQ(defined, size_t{functions});
    std::ifstream in(dir / "main.cpp");
    const std::string main_cpp((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    EXPECT_TRUE(main_cpp.find("0x1000000127BDFFF0u, 0x2402000000000000u") != std::string::npos);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void ge_target_tests() {
    anypsp::GuestMemory mem;
    const auto read = [&](uint32_t a) { return mem.read_u32(a); };
    anypsp::gpu::SoftwareGeBackend ge;
    ge.set_memory_reader(read);
    ge.set_host_memory([&](uint32_t a, size_t n) -> uint8_t* {
        try { return mem.host_ptr(a, n); } catch (const anypsp::MemoryAccessError&) { return nullptr; }
    });
    struct Vertex { uint32_t color; int16_t x, y; uint16_t z, pad; };
    const Vertex verts[4] = {{0, 0, 0, 0, 0}, {0x00112233u, 8, 8, 100, 0},
                             {0, 0, 0, 0, 0}, {0xFF0000FFu, 4, 4, 50, 0}};
    constexpr uint32_t vertices = 0x08970000u, list = 0x08971000u, color = 0x04088000u, depth = 0x04110000u;
    mem.write_block(vertices, verts, sizeof(verts));
    const std::vector<uint32_t> words = {
        0x9C088000u, 0x9D040200u, 0xD2000003u, // color buffer 0x04088000, 512 wide, 8888
        0x9E110000u, 0x9F040200u,              // depth buffer
        0xD4000000u, 0xD5000000u | (271u << 10) | 479u,
        0x1280011Cu, 0x10080000u, 0x01970000u, // through | color 8888 | s16 position
        0xD3000501u, 0x04060002u, 0xD3000000u, // clear color and depth
        0x23000001u, 0xDE000007u, 0x04060002u, // depth >=: 50 < 100 fails (vertices advance)
        0xDE000004u, 0x04060002u,              // vertices are now past the end
        0x0F000000u, 0x0C000000u,
    };
    mem.write_block(list, words.data(), words.size() * 4u);
    anypsp::gpu::GeParserState state;
    state.next_pc = list | 0x40000000u; // uncached mirror, stall through the cached one
    anypsp::gpu::resume_ge_display_list(state, list + 13u * 4u, read, ge);
    EXPECT_TRUE(!state.finished);
    EXPECT_EQ(mem.read_u32(color), 0x00112233u);
    EXPECT_EQ(mem.read_u32(color + (7u * 512u + 7u) * 4u), 0x00112233u);
    EXPECT_EQ(mem.read_u32(color + 8u * 4u), 0u);
    // The mirror at 0x04600000 shows the depth buffer in plain rows.
    EXPECT_EQ(mem.read_u16(depth + 0x00600000u), 100u);
    EXPECT_EQ(state.vaddr, vertices + 24u);
    anypsp::gpu::resume_ge_display_list(state, list + 16u * 4u, read, ge);
    EXPECT_EQ(mem.read_u32(color), 0x00112233u); // hidden behind the cleared depth
    state.vaddr = vertices + 24u;
    anypsp::gpu::resume_ge_display_list(state, 0, read, ge);
    EXPECT_TRUE(state.finished);
    EXPECT_EQ(mem.read_u32(color) & 0xFFFFFFu, 0x0000FFu); // depth <: visible
    EXPECT_EQ(mem.read_u16(depth + 0x00600000u), 50u);
}

} // namespace

void run_guest_runtime_tests() {
    guest_thread_tests();
    module_tests();
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    g_nids = &nids;
    ge_signal_tests();
    busy_ge_tests();
    long_list_tests();
    own_stack_tests();
    memory_size_tests();
    home_button_tests();
    start_thread_tests();
    sysclib_tests();
    kernel_alias_and_heap_tests();
    sas_vag_tests();
    control_flow_tests();
    branch_in_delay_slot_tests();
    cache_range_and_unknown_import_tests();
    replaced_code_tests();
    return_by_other_register_tests();
    longjmp_tests();
    function_end_tests();
    function_search_tests();
    large_program_tests();
    ge_target_tests();
    g_nids = nullptr;
}
