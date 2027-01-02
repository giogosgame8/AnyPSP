#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_internet.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <string>
#include <utility>
#include <vector>

// sceNetApctl: looking for access points and connecting to one. There is one, which stands for the
// connection of the computer, and only when the user allows it (runtime/host_internet.hpp).
// Behavior follows the recordings of pspautotests' net/inet and net/adhoc tests; what they do not
// show is said where it is decided.

namespace anypsp::prx::inet {
namespace {

constexpr uint32_t kInitializedAlready = 0x80410a01u, kBadCode = 0x80410a02u, kBadArgument = 0x80410a03u,
                   kNotDisconnected = 0x80410a04u, kNotConnected = 0x80410a05u, kSwitchedOff = 0x80410a06u,
                   kNoSuchId = 0x80410a09u, kNotInitialized = 0x80410a0du, kTooManyHandlers = 0x80410a0fu,
                   kBusy = 0x80410a80u, kBadId = 0x80410a82u, kNameTooLong = 0x80410a85u;
constexpr uint32_t kNoProfile = 0x80110601u, kBadProfile = 0x80110602u; // of sceUtility
constexpr uint32_t kNotForPrograms = 0x8002013au;

enum State : uint32_t { kDisconnected = 0, kScanning = 1, kJoining = 2, kGettingIp = 3, kConnected = 4 };
enum Event : uint32_t {
    kConnectRequest = 0, kScanRequest = 1, kScanComplete = 2, kEstablished = 3, kGotIp = 4, kDisconnectRequest = 5, kError = 6,
    kNameScanComplete = 11,
};

// How long a PSP takes, in microseconds. Getting the address depends on the access point.
constexpr uint64_t kScanTime = 1'500'000, kJoinTime = 2'600'000, kAddressTime = 400'000, kDisconnectTime = 1'100'000,
                   kGiveUpTime = 1'000'000, kConnectCallTime = 11'000;

constexpr uint32_t kHandlers = 2;   // that a program can add
constexpr uint32_t kEntries = 20;   // ids from here on are wrong, not just unused
constexpr uint32_t kLongestName = 32;
constexpr char kFlagName[] = "SceNetApctl";

struct AccessPoint {
    std::array<uint8_t, 6> id{0x02, 0, 0, 0, 0, 0x01}; // from the range that anybody can use
    std::string name = "AnyPSP";
    uint8_t channel = 1, strength = 100;
    uint32_t security = 0;
};

/// Whose handler it is: the program's, or one of the two kinds for the PSP's own menu and dialogs. All get the same events;
/// how many of the latter fit, and who is told first, is not documented.
enum class Kind { Program, Internal, Internal03 };
struct Handler {
    Kind kind = Kind::Program;
    uint32_t id = 0, function = 0, argument = 0, gp = 0;
};

enum class Job { Scan, NameScan, Connect, Disconnect };

struct Work {
    Job job = Job::Scan;
    std::string name; // to look for, empty for all
    bool started = false;
    uint64_t since = 0;
};

struct Control {
    bool initialized = false;
    uint32_t thread = 0; // number of the thread that is in charge
    uint32_t state = kDisconnected;
    std::vector<Handler> handlers;
    std::deque<Work> work;
    std::vector<AccessPoint> found, found_by_name;
    AccessPoint point;
    HostConnection connection;
};
Control g_control;
uint32_t g_flag = 0;

uint32_t arg(const CpuContext* ctx, uint32_t index) { return ctx->r[4 + index]; }

uint32_t flag() {
    if (g_flag == 0 || !kernel_flag_exists(g_flag, kFlagName)) g_flag = create_kernel_flag(kFlagName, 0);
    return g_flag;
}
void wake(CpuContext* ctx) {
    if (guest_runtime_active()) change_kernel_flag(ctx, flag(), 1u);
}

std::vector<AccessPoint> access_points(const std::string& name) {
    std::vector<AccessPoint> result;
    if (adhoc::switched_on() && internet_allowed() && host_connection()) result.emplace_back();
    std::erase_if(result, [&](const AccessPoint& p) { return !name.empty() && p.name != name; });
    return result;
}

/// Changes the state and calls the handlers.
void go(CpuContext* ctx, uint32_t state, Event event, uint32_t error = 0) {
    const uint32_t before = std::exchange(g_control.state, state);
    const auto handlers = g_control.handlers; // they can add and remove some
    for (const Handler& handler : handlers) {
        ctx->r[28] = handler.gp;
        call_guest_function(ctx, handler.function, {before, state, event, error, handler.argument});
    }
}

void drop_connection(CpuContext* ctx) { set_own_address(ctx, 0); }

/// The first piece of work is over. What is left of it is up to the handlers' event.
void work_done(CpuContext* ctx, uint32_t state, Event event, uint32_t error = 0) {
    g_control.work.pop_front();
    go(ctx, state, event, error);
}

void run_connect(CpuContext* ctx, Work& work, uint64_t time) {
    if (g_control.state == kJoining) {
        if (adhoc::in_group()) {
            // It ends in "disconnected". Which error the handlers get has not been recorded.
            if (time >= kGiveUpTime) work_done(ctx, kDisconnected, kError, kRadioInUse);
            return;
        }
        if (time < kJoinTime) return;
        const auto connection = host_connection();
        if (!connection) { work_done(ctx, kDisconnected, kError, kNotConnected); return; }
        g_control.connection = *connection;
        g_control.point = {};
        work.since = host_now_us();
        go(ctx, kGettingIp, kEstablished);
    } else if (time >= kAddressTime) {
        set_own_address(ctx, g_control.connection.ip);
        work_done(ctx, kConnected, kGotIp);
    }
}

void run_work(CpuContext* ctx) {
    if (g_control.work.empty()) return;
    Work& work = g_control.work.front();
    if (!work.started) {
        work.started = true;
        work.since = host_now_us();
        if (work.job == Job::Scan) {
            g_control.found.clear();
            go(ctx, kScanning, kScanRequest);
        } else if (work.job == Job::NameScan) {
            g_control.found_by_name.clear();
        } else if (work.job == Job::Connect) {
            adhoc::use_radio();
            go(ctx, kJoining, kConnectRequest);
        }
        return;
    }
    const uint64_t time = host_now_us() - work.since;
    switch (work.job) {
    case Job::Scan:
        if (time < kScanTime) return;
        g_control.found = access_points({});
        work_done(ctx, kDisconnected, kScanComplete);
        return;
    case Job::NameScan:
        if (time < kScanTime) return;
        g_control.found_by_name = access_points(work.name);
        work_done(ctx, g_control.state, kNameScanComplete);
        return;
    case Job::Connect: run_connect(ctx, work, time); return;
    case Job::Disconnect:
        if (time < kDisconnectTime) return;
        drop_connection(ctx);
        work_done(ctx, kDisconnected, kDisconnectRequest);
        return;
    }
}

/// The library's own thread. It calls the handlers.
void control_thread(CpuContext* ctx) {
    const uint32_t number = ctx->r[4];
    const auto in_charge = [&] { return g_control.initialized && g_control.thread == number; };
    while (in_charge()) {
        change_kernel_flag(ctx, flag(), 0u);
        run_work(ctx);
        if (!in_charge()) break;
        const bool waits = !g_control.work.empty();
        if (waits && !g_control.work.front().started) continue;
        wait_kernel_flag(ctx, flag(), 1u, waits ? 10'000u : 1'000'000u, false);
    }
    exit_kernel_thread(ctx);
}

/// Whether the library can be used; otherwise $v0 is set.
bool ready(CpuContext* ctx) {
    if (!g_control.initialized) ctx->r[2] = kNotInitialized;
    return g_control.initialized;
}

bool planned(Job job) {
    return std::any_of(g_control.work.begin(), g_control.work.end(), [&](const Work& w) { return w.job == job; });
}

void plan(CpuContext* ctx, Job job, std::string name = {}) {
    g_control.work.push_back({job, std::move(name), false, 0});
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetApctlInit(CpuContext* ctx) {
    if (g_control.initialized) { ctx->r[2] = kInitializedAlready; return; }
    const uint32_t thread = g_control.thread + 1u;
    g_control = {};
    g_control.initialized = true;
    g_control.thread = thread;
    if (guest_runtime_active())
        start_kernel_thread(ctx, "SceNetApctl", &control_thread, thread, static_cast<int32_t>(std::clamp(arg(ctx, 1), 8u, 119u)),
                            std::clamp(arg(ctx, 0), 0x1000u, 0x10000u));
    ctx->r[2] = 0;
}

void sceNetApctlTerm(CpuContext* ctx) {
    if (g_control.initialized) {
        const uint32_t thread = g_control.thread;
        g_control = {};
        g_control.thread = thread;
        drop_connection(ctx);
        wake(ctx);
    }
    ctx->r[2] = 0;
}

void sceNetApctlGetState(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (arg(ctx, 0) == 0) { ctx->r[2] = kBadArgument; return; }
    ctx->mem->write_u32(arg(ctx, 0), g_control.state);
    ctx->r[2] = 0;
}

/// Why no connection can be made with these settings, or 0.
uint32_t connect_error(int32_t profile) {
    if (profile < 0) return kBadProfile;
    if (!profile_exists(profile)) return kNoProfile;
    if (!adhoc::switched_on()) return kSwitchedOff;
    return g_control.state >= kJoining || planned(Job::Connect) ? uint32_t{kNotDisconnected} : 0u;
}

void sceNetApctlConnect(CpuContext* ctx) {
    if (!ready(ctx)) return;
    const auto profile = static_cast<int32_t>(arg(ctx, 0));
    ctx->r[2] = connect_error(profile);
    if (ctx->r[2] != 0) return;
    // The call itself takes this long, and the state changes only after it (pspautotests net/inet/timing).
    if (guest_runtime_active() && guest_wait_error() == 0) guest_delay_us(ctx, kConnectCallTime);
    if (ready(ctx)) ctx->r[2] = access_connect(ctx, profile);
}

void sceNetApctlDisconnect(CpuContext* ctx) {
    if (!ready(ctx)) return;
    ctx->r[2] = 0;
    if (g_control.state < kJoining && !planned(Job::Connect)) return;
    if (planned(Job::Disconnect)) return;
    std::erase_if(g_control.work, [](const Work& w) { return w.job == Job::Connect; });
    plan(ctx, Job::Disconnect);
}

template <Kind kind>
void sceNetApctlAddHandler(CpuContext* ctx) {
    if (!ready(ctx)) return;
    ctx->r[2] = kTooManyHandlers; // also for NULL
    if (arg(ctx, 0) == 0) return;
    auto& handlers = g_control.handlers;
    for (uint32_t id = 0; id < kHandlers; ++id) {
        if (std::any_of(handlers.begin(), handlers.end(), [&](const Handler& h) { return h.kind == kind && h.id == id; })) continue;
        handlers.push_back({kind, id, arg(ctx, 0), arg(ctx, 1), ctx->r[28]});
        ctx->r[2] = id;
        return;
    }
}

template <Kind kind>
void sceNetApctlDelHandler(CpuContext* ctx) {
    if (!ready(ctx)) return;
    const uint32_t id = arg(ctx, 0);
    if (id >= kHandlers) { ctx->r[2] = kBadId; return; }
    ctx->r[2] = std::erase_if(g_control.handlers, [&](const Handler& h) { return h.kind == kind && h.id == id; }) != 0 ? 0u : kNoSuchId;
}

// ---- Information

/// Writes the text and fills the rest of its field with zeros.
void write_text(CpuContext* ctx, uint32_t at, const std::string& text, size_t size) {
    std::string field = text.substr(0, size - 1u);
    field.resize(size);
    ctx->mem->write_block(at, field.data(), field.size());
}

void sceNetApctlGetInfo(CpuContext* ctx) {
    if (!ready(ctx)) return;
    // The numbers are those of the PSPSDK. The LAN recording shows 0, 2 to 6 and 8 to 11 and the
    // error; there is no proxy and nothing special for the rest.
    const uint32_t code = arg(ctx, 0), to = arg(ctx, 1);
    if (g_control.state < kGettingIp || (code >= 8u && code <= 12u && g_control.state != kConnected)) {
        ctx->r[2] = kNotConnected;
        return;
    }
    if (code > 18u) { ctx->r[2] = kBadCode; return; }
    if (to == 0) { ctx->r[2] = kBadArgument; return; }
    const AccessPoint& point = g_control.point;
    const HostConnection& c = g_control.connection;
    ctx->r[2] = 0;
    switch (code) {
    case 0: write_text(ctx, to, point.name, 64); return;
    case 1: ctx->mem->write_block(to, point.id.data(), point.id.size()); return;
    case 2: write_text(ctx, to, point.name, 32); return;
    case 3: ctx->mem->write_u32(to, static_cast<uint32_t>(point.name.size())); return;
    case 4: ctx->mem->write_u32(to, point.security); return;
    case 5: ctx->mem->write_u8(to, point.strength); return;
    case 6: ctx->mem->write_u8(to, point.channel); return;
    case 7: ctx->mem->write_u8(to, 0); return; // saves no power
    case 8: write_text(ctx, to, address_text(c.ip), 16); return;
    case 9: write_text(ctx, to, address_text(c.mask), 16); return;
    case 10: write_text(ctx, to, address_text(c.gateway), 16); return;
    case 11: write_text(ctx, to, address_text(c.first_dns), 16); return;
    case 12: write_text(ctx, to, address_text(c.second_dns), 16); return;
    case 14: write_text(ctx, to, {}, 128); return;
    case 15: ctx->mem->write_u16(to, 0); return;
    default: ctx->mem->write_u32(to, 0); return;
    }
}

// ---- Scanning

void sceNetApctlScanUser(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (planned(Job::Scan)) { ctx->r[2] = kBusy; return; }
    if (g_control.state >= kJoining || planned(Job::Connect)) { ctx->r[2] = kNotDisconnected; return; } // not recorded
    g_control.found_by_name.clear(); // at once: a scan for a name that still runs fills it again
    plan(ctx, Job::Scan);
}

void sceNetApctlScanSSID2(CpuContext* ctx) {
    if (!ready(ctx)) return;
    std::string name;
    for (uint32_t i = 0; arg(ctx, 0) != 0; ++i) {
        const uint8_t c = ctx->mem->read_u8(arg(ctx, 0) + i);
        if (c == 0) break;
        if (i == kLongestName) { ctx->r[2] = kNameTooLong; return; }
        name.push_back(static_cast<char>(c));
    }
    if (planned(Job::NameScan)) { ctx->r[2] = kBusy; return; }
    plan(ctx, Job::NameScan, std::move(name));
}

/// Writes a chain of entries: the address of the next one, 0 for the last, and the id.
void write_list(CpuContext* ctx, const std::vector<AccessPoint>& list) {
    const uint32_t size_at = arg(ctx, 0), to = arg(ctx, 1);
    if (size_at == 0) { ctx->r[2] = kBadArgument; return; }
    auto count = static_cast<uint32_t>(list.size());
    if (to != 0) {
        count = std::min(count, ctx->mem->read_u32(size_at) / 8u);
        for (uint32_t i = 0; i < count; ++i) {
            ctx->mem->write_u32(to + i * 8u, i + 1u < count ? to + i * 8u + 8u : 0u);
            ctx->mem->write_u32(to + i * 8u + 4u, i + 1u);
        }
    }
    ctx->mem->write_u32(size_at, count * 8u);
    ctx->r[2] = 0;
}

void write_entry(CpuContext* ctx, const std::vector<AccessPoint>& list) {
    const uint32_t id = arg(ctx, 0), code = arg(ctx, 1), to = arg(ctx, 2);
    if (to == 0) { ctx->r[2] = kBadArgument; return; }
    if (id >= kEntries) { ctx->r[2] = kBadId; return; }
    if (code > 5u) { ctx->r[2] = kBadCode; return; }
    const uint32_t index = id != 0 ? id - 1u : 0u; // 0 is as good as 1
    if (index >= list.size()) { ctx->r[2] = kNoSuchId; return; }
    const AccessPoint& point = list[index];
    ctx->r[2] = 0;
    switch (code) {
    case 0: ctx->mem->write_block(to, point.id.data(), point.id.size()); return;
    case 1: write_text(ctx, to, point.name, kLongestName + 1u); return;
    case 2: ctx->mem->write_u32(to, static_cast<uint32_t>(point.name.size())); return;
    case 3: ctx->mem->write_u8(to, point.channel); return;
    case 4: ctx->mem->write_u8(to, point.strength); return;
    default: ctx->mem->write_u32(to, point.security); return;
    }
}

void sceNetApctlGetBSSDescIDListUser(CpuContext* ctx) { if (ready(ctx)) write_list(ctx, g_control.found); }
void sceNetApctlGetBSSDescIDList2(CpuContext* ctx) { if (ready(ctx)) write_list(ctx, g_control.found_by_name); }
void sceNetApctlGetBSSDescEntryUser(CpuContext* ctx) { if (ready(ctx)) write_entry(ctx, g_control.found); }
void sceNetApctlGetBSSDescEntry2(CpuContext* ctx) { if (ready(ctx)) write_entry(ctx, g_control.found_by_name); }

/// These belong to a library of the kernel; a program that links them gets this error.
void kernel_only(CpuContext* ctx) { ctx->r[2] = kNotForPrograms; }

} // namespace

bool access_initialized() { return g_control.initialized; }
bool access_connected() { return g_control.state == kConnected; }
bool access_idle() { return g_control.state == kDisconnected && g_control.work.empty(); }
bool access_in_use() { return g_control.state >= kJoining; }

// 0 connects like 1, as a comment in the offline recording says; which settings it takes is not known.
bool profile_exists(int32_t profile) { return (profile == 0 || profile == 1) && internet_allowed(); }

uint32_t access_connect(CpuContext* ctx, int32_t profile) {
    const uint32_t error = connect_error(profile);
    if (error == 0) plan(ctx, Job::Connect);
    return error;
}

std::string address_text(uint32_t ip) {
    return std::to_string(ip >> 24u) + "." + std::to_string(ip >> 16u & 0xffu) + "." + std::to_string(ip >> 8u & 0xffu) + "." +
           std::to_string(ip & 0xffu);
}

void register_apctl(nid::NidRegistry& reg) {
    reg.register_by_name("sceNetApctl", "sceNetApctlInit", &sceNetApctlInit, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlTerm", &sceNetApctlTerm, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetState", &sceNetApctlGetState, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetInfo", &sceNetApctlGetInfo, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlConnect", &sceNetApctlConnect, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDisconnect", &sceNetApctlDisconnect, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddHandler", &sceNetApctlAddHandler<Kind::Program>, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelHandler", &sceNetApctlDelHandler<Kind::Program>, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddInternalHandler", &sceNetApctlAddHandler<Kind::Internal>, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelInternalHandler", &sceNetApctlDelHandler<Kind::Internal>, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlAddInternal03Handler", &sceNetApctlAddHandler<Kind::Internal03>, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlDelInternal03Handler", &sceNetApctlDelHandler<Kind::Internal03>, true);
    reg.register_by_name("sceNetApctl_lib", "sceNetApctlAddInternalHandler", &sceNetApctlAddHandler<Kind::Internal>, true);
    reg.register_by_name("sceNetApctl_lib", "sceNetApctlDelInternalHandler", &sceNetApctlDelHandler<Kind::Internal>, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlScanUser", &sceNetApctlScanUser, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescIDListUser", &sceNetApctlGetBSSDescIDListUser, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescEntryUser", &sceNetApctlGetBSSDescEntryUser, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlScanSSID2", &sceNetApctlScanSSID2, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescIDList2", &sceNetApctlGetBSSDescIDList2, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescEntry2", &sceNetApctlGetBSSDescEntry2, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlScan", &kernel_only, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescIDList", &kernel_only, true);
    reg.register_by_name("sceNetApctl", "sceNetApctlGetBSSDescEntry", &kernel_only, true);
}

} // namespace anypsp::prx::inet
