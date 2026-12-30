// Functions that drivers register to be called for events of the system, such as going to sleep. Documented by uOFW
// (sysevent.c, suspend.c) and PSPSDK (pspsysevent.h). AnyPSP never sleeps, so only programs send events.
#include "libs/nid/nid_registry.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <cstdint>

namespace anypsp::prx {
namespace {

constexpr uint32_t kError = 0x80020001u, kErrHandlerExists = 0x80020067u, kErrNoHandler = 0x80020068u;
constexpr uint32_t kErrOutOfRange = 0xFFFFFFFFu;

// Members of SceSysEventHandler. The program owns the memory, and the kernel links the handlers in it.
constexpr uint32_t kTypes = 8, kFunction = 12, kGlobals = 16, kBusy = 20, kNext = 24;

uint32_t g_first = 0;

struct PowerHandler {
    uint32_t function = 0, globals = 0, argument = 0;
};
std::array<PowerHandler, 32> g_suspend, g_resume;

/// A new program starts without the handlers of the last one.
void check_program() {
    static uint32_t known = 0;
    if (program_number() == known) return;
    known = program_number();
    g_first = 0;
    g_suspend.fill({});
    g_resume.fill({});
}

uint32_t call_with_globals(CpuContext* ctx, uint32_t function, uint32_t globals, const std::array<uint32_t, 12>& arguments) {
    const uint32_t own = ctx->r[28];
    ctx->r[28] = globals;
    const uint32_t result = call_guest_function(ctx, function, arguments).first;
    ctx->r[28] = own;
    return result;
}

bool is_registered(CpuContext* ctx, uint32_t handler) {
    check_program();
    uint32_t at = g_first;
    while (at != 0u && at != handler) at = ctx->mem->read_u32(at + kNext);
    return at != 0u;
}

void sceKernelIsRegisterSysEventHandler(CpuContext* ctx) { ctx->r[2] = is_registered(ctx, ctx->r[4]) ? 1u : 0u; }
void sceKernelReferSysEventHandler(CpuContext* ctx) {
    check_program();
    ctx->r[2] = g_first;
}
void sceKernelRegisterSysEventHandler(CpuContext* ctx) {
    const uint32_t handler = ctx->r[4];
    ctx->r[2] = kErrHandlerExists;
    if (is_registered(ctx, handler)) return;
    ctx->mem->write_u32(handler + kBusy, 0u);
    ctx->mem->write_u32(handler + kGlobals, ctx->r[28]);
    ctx->mem->write_u32(handler + kNext, g_first);
    g_first = handler;
    ctx->r[2] = 0u;
}
void sceKernelUnregisterSysEventHandler(CpuContext* ctx) {
    const uint32_t handler = ctx->r[4];
    check_program();
    ctx->r[2] = kError;
    if (ctx->mem->read_u32(handler + kBusy) != 0u) return;
    ctx->r[2] = kErrNoHandler;
    uint32_t before = 0;
    for (uint32_t at = g_first; at != 0u; before = at, at = ctx->mem->read_u32(at + kNext)) {
        if (at != handler) continue;
        const uint32_t next = ctx->mem->read_u32(at + kNext);
        if (before == 0u) g_first = next;
        else ctx->mem->write_u32(before + kNext, next);
        ctx->r[2] = 0u;
        return;
    }
}

/// sceKernelSysEventDispatch(types, event, name, param, result, stop at an error, the handler that stopped it)
void sceKernelSysEventDispatch(CpuContext* ctx) {
    check_program();
    const uint32_t types = ctx->r[4], event = ctx->r[5], name = ctx->r[6], param = ctx->r[7];
    const uint32_t result = ctx->r[8], stops = ctx->r[9], stopped_by = ctx->r[10];
    auto& mem = *ctx->mem;
    uint32_t answer = 0;
    for (uint32_t at = g_first; at != 0u; at = mem.read_u32(at + kNext)) {
        if ((mem.read_u32(at + kTypes) & types) == 0u) continue;
        mem.write_u32(at + kBusy, 1u);
        answer = call_with_globals(ctx, mem.read_u32(at + kFunction), mem.read_u32(at + kGlobals), {event, name, param, result});
        mem.write_u32(at + kBusy, 0u);
        if (static_cast<int32_t>(answer) < 0 && stops != 0u) {
            if (stopped_by != 0u) mem.write_u32(stopped_by, at);
            break;
        }
        answer = 0;
    }
    ctx->r[2] = answer;
}

void register_power_handler(CpuContext* ctx, std::array<PowerHandler, 32>& handlers) {
    check_program();
    const uint32_t slot = ctx->r[4];
    ctx->r[2] = slot < handlers.size() ? 0u : kErrOutOfRange;
    if (slot < handlers.size()) handlers[slot] = {ctx->r[5], ctx->r[28], ctx->r[6]};
}
void sceKernelRegisterSuspendHandler(CpuContext* ctx) { register_power_handler(ctx, g_suspend); }
void sceKernelRegisterResumeHandler(CpuContext* ctx) { register_power_handler(ctx, g_resume); }

void call_power_handler(CpuContext* ctx, const PowerHandler& handler, uint32_t event) {
    if (handler.function != 0u) call_with_globals(ctx, handler.function, handler.globals, {event, handler.argument});
}
void sceKernelDispatchSuspendHandlers(CpuContext* ctx) {
    check_program();
    const uint32_t event = ctx->r[4];
    for (size_t i = 0; i < g_suspend.size(); ++i) call_power_handler(ctx, g_suspend[i], event);
    ctx->r[2] = 0u;
}
/// What went to sleep last wakes up first.
void sceKernelDispatchResumeHandlers(CpuContext* ctx) {
    check_program();
    const uint32_t event = ctx->r[4];
    for (size_t i = g_resume.size(); i-- > 0;) call_power_handler(ctx, g_resume[i], event);
    ctx->r[2] = 0u;
}

} // namespace

void register_sce_sys_event(nid::NidRegistry& reg) {
    reg.register_by_name("sceSysEventForKernel", "sceKernelRegisterSysEventHandler", &sceKernelRegisterSysEventHandler, true);
    reg.register_by_name("sceSysEventForKernel", "sceKernelUnregisterSysEventHandler", &sceKernelUnregisterSysEventHandler, true);
    reg.register_handler("sceSysEventForKernel", 0x36331294u, "sceKernelSysEventDispatch", &sceKernelSysEventDispatch, true);
    reg.register_handler("sceSysEventForKernel", 0x68D55505u, "sceKernelReferSysEventHandler", &sceKernelReferSysEventHandler, true);
    reg.register_handler("sceSysEventForKernel", 0xAEB300AEu, "sceKernelIsRegisterSysEventHandler", &sceKernelIsRegisterSysEventHandler, true);
    reg.register_handler("sceSuspendForKernel", 0x91A77137u, "sceKernelRegisterSuspendHandler", &sceKernelRegisterSuspendHandler, true);
    reg.register_handler("sceSuspendForKernel", 0xB43D1A8Cu, "sceKernelRegisterResumeHandler", &sceKernelRegisterResumeHandler, true);
    reg.register_handler("sceSuspendForKernel", 0x8F58B1ECu, "sceKernelDispatchSuspendHandlers", &sceKernelDispatchSuspendHandlers, true);
    reg.register_handler("sceSuspendForKernel", 0x0AB0C6F3u, "sceKernelDispatchResumeHandlers", &sceKernelDispatchResumeHandlers, true);
}

} // namespace anypsp::prx
