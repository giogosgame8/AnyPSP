#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

// sceNetAdhocctl: finding, making and leaving groups, and game mode. sceNetAdhocDiscover finds a
// console that looks for the same name.

namespace anypsp::prx::adhoc {
namespace {

constexpr uint32_t kBadAddress = 0x80410702u, kTooSmall = 0x80410704u, kNoEntry = 0x80410716u, kNoGroup = 0x80410682u,
                   kStoppedBadly = 0x80410601u, kConnected = 0x80410b02u, kBadArgument = 0x80410b04u,
                   kNobodyCame = 0x80410b05u, kBadHandler = 0x80410b06u, kInitializedAlready = 0x80410b07u,
                   kNotInitialized = 0x80410b08u, kDisconnected = 0x80410b09u, kBusy = 0x80410b10u,
                   kNotInGameMode = 0x80410b0cu, kNotGameGroup = 0x80410b0bu, kTooManyHandlers = 0x80410b12u,
                   kStackTooSmall = 0x80410b13u, kBadPriority = 0x80020193u;
constexpr uint32_t kDiscoverBusy = 0x80411301u, kDiscoverCannotSuspend = 0x80411303u;

constexpr uint32_t kEventError = 0, kEventConnect = 1, kEventDisconnect = 2, kEventScan = 3, kEventGame = 4, kEventFound = 6;
constexpr uint32_t kStateNone = 0, kStateConnected = 1, kStateScan = 2, kStateGame = 3, kStateDiscover = 4;

// How long a PSP takes, in microseconds.
constexpr uint64_t kCreateTime = 1'100'000, kJoinTime = 600'000, kConnectTime = 1'000'000, kConnectAloneTime = 3'800'000,
                   kScanTime = 990'000, kDisconnectTime = 105'000, kScanStateDelay = 500;
constexpr uint64_t kGameVisible = 2'000'000, kGameShortest = 4'350'000, kGameLastStep = 1'340'000, kGameExitTime = 650'000;
constexpr uint64_t kDiscoverDelay = 1'000'000, kDiscoverShortest = 3'500'000, kDiscoverCreate = 2'000'000,
                   kDiscoverWait = 10'000'000;

enum class Request { None, Create, Connect, Join, Scan, Disconnect, CreateGame, JoinGame };

struct Pending {
    Request what = Request::None;
    uint64_t since = 0;
    Group group{};
    bool looked = false; // of Scan: it has seen the groups
    // Game mode
    std::vector<Mac> members;
    Mac master{};
    uint32_t enough = 0;     // members with which it starts when the time is up
    uint32_t timeout_us = 0; // 0: none
    bool visible = false;
    uint64_t starts_at = 0;
    uint64_t told_at = 0;
};

struct Handler {
    uint32_t id = 0, function = 0, argument = 0, gp = 0;
};

/// An event for the handlers there were when it came up. Other requests can follow at once.
struct Notice {
    uint32_t event = 0, error = 0;
    std::vector<Handler> handlers;
};

enum class Search { None, Starting, Looking, Scanning, Joining, Creating, Waiting, Stopping, Stopped, Done };

struct Discover {
    Search step = Search::None;
    uint64_t since = 0;
    uint32_t parameter = 0;
    GroupName name{};
    Group found{};
    void go(Search next) {
        step = next;
        since = host_now_us();
    }
};

struct Control {
    bool initialized = false;
    bool stopped_badly = false;
    uint32_t thread = 0; // number of the thread that is in charge
    std::array<uint8_t, 13> id{};
    std::vector<Handler> handlers;
    Pending pending;
    std::vector<Group> scanned;
    std::vector<Mac> members; // in game mode
    bool radio_used = false;
    std::vector<Notice> notices;
    Discover discover;
};
Control g_control;

uint32_t arg(const CpuContext* ctx, uint32_t index) { return ctx->r[4 + index]; }

void report(CpuContext* ctx, uint32_t event, uint32_t error, const std::vector<Handler>& handlers) {
    for (const Handler& handler : handlers) {
        ctx->r[28] = handler.gp;
        call_guest_function(ctx, handler.function, {event, error, handler.argument});
    }
}

void report(CpuContext* ctx, uint32_t event, uint32_t error = 0) {
    const auto handlers = g_control.handlers; // they can add and remove some
    report(ctx, event, error, handlers);
}

void leave() {
    leave_group();
    g_control.members.clear();
}

uint64_t elapsed() { return host_now_us() - g_control.pending.since; }

/// Ends the request before its handlers run, which may make the next one.
void finish(CpuContext* ctx, uint32_t event, uint32_t error = 0) {
    g_control.pending = {};
    changed();
    report(ctx, event, error);
}

const Group* find_group(const std::vector<Group>& groups, const GroupName& name, GroupMode mode) {
    const auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.name == name && g.mode == mode; });
    return it != groups.end() ? &*it : nullptr;
}

void run_create_game(CpuContext* ctx) {
    Pending& p = g_control.pending;
    const uint64_t now = host_now_us();
    if (!p.visible && elapsed() >= kGameVisible) {
        p.visible = true;
        enter_group(p.group);
    }
    if (p.starts_at == 0 && p.visible) {
        std::vector<Mac> here;
        for (const Mac& member : p.members)
            if (member == local_mac() || is_peer(member)) here.push_back(member);
        const bool late = p.timeout_us != 0 && elapsed() >= p.timeout_us;
        if (here.size() == p.members.size() || (late && here.size() >= p.enough)) {
            p.members = here;
            p.starts_at = std::max(p.since + kGameShortest, now + kGameLastStep);
        }
    }
    if (p.starts_at != 0) {
        if (now < p.starts_at) {
            if (now >= p.told_at + 100'000) { // more than once because a message can be lost
                p.told_at = now;
                for (const Mac& member : p.members)
                    if (member != local_mac()) send_game_ready(member, p.members, p.starts_at - now);
            }
            return;
        }
        g_control.members = p.members;
        finish(ctx, kEventGame);
    } else if (p.timeout_us != 0 && elapsed() >= p.timeout_us) {
        const bool visible = p.visible;
        leave();
        finish(ctx, kEventError, visible && p.timeout_us > kGameVisible ? kTimeout : kNobodyCame);
    }
}

void run_join_game(CpuContext* ctx) {
    Pending& p = g_control.pending;
    if (!p.visible) {
        const auto groups = groups_around();
        if (const Group* found = find_group(groups, p.group.name, GroupMode::Game)) {
            p.visible = true;
            p.group = *found;
            enter_group(p.group);
        }
    }
    if (p.starts_at != 0) {
        if (host_now_us() < p.starts_at) return;
        g_control.members = p.members;
        finish(ctx, kEventGame);
    } else if (p.timeout_us != 0 && elapsed() >= p.timeout_us) {
        const uint32_t error = p.timeout_us > kGameVisible ? kTimeout : kNobodyCame;
        leave();
        finish(ctx, kEventError, error);
    }
}

void run_request(CpuContext* ctx) {
    Pending& p = g_control.pending;
    switch (p.what) {
    case Request::None: return;
    case Request::Create:
        if (elapsed() < kCreateTime) return;
        enter_group(p.group);
        finish(ctx, kEventConnect);
        return;
    case Request::Join:
        if (elapsed() < kJoinTime) return;
        enter_group(p.group);
        finish(ctx, kEventConnect);
        return;
    case Request::Connect: {
        const auto groups = groups_around();
        const Group* found = find_group(groups, p.group.name, GroupMode::Normal);
        if (elapsed() < (found ? kConnectTime : kConnectAloneTime)) return;
        enter_group(found ? *found : p.group);
        finish(ctx, kEventConnect);
        return;
    }
    case Request::Scan:
        // It goes from channel to channel, a third of the time each. Our groups are on the last one, so it finds one that
        // appears after 0.6 s (net/adhoc/pair/gamemodescan) and misses one that appears late.
        if (!p.looked && elapsed() >= kScanTime * 5u / 6u) {
            p.looked = true;
            g_control.scanned = groups_around();
        }
        if (elapsed() < kScanTime) return;
        finish(ctx, kEventScan);
        return;
    case Request::Disconnect:
        if (elapsed() < (g_control.members.empty() ? kDisconnectTime : kGameExitTime)) return;
        leave();
        finish(ctx, kEventDisconnect);
        return;
    case Request::CreateGame: run_create_game(ctx); return;
    case Request::JoinGame: run_join_game(ctx); return;
    }
}

void run_discover(CpuContext* ctx) {
    Discover& d = g_control.discover;
    const uint64_t time = host_now_us() - d.since;
    const auto done = [&](uint32_t result) {
        announce_discovery(std::nullopt);
        ctx->mem->write_u32(d.parameter + 16u, result);
        d.go(Search::Done);
    };
    switch (d.step) {
    case Search::None:
    case Search::Done: return;
    case Search::Starting:
        if (time < kDiscoverDelay) return;
        g_control.radio_used = true;
        announce_discovery(d.name);
        ask_around();
        d.go(Search::Looking);
        return;
    case Search::Looking: {
        const auto groups = groups_around();
        if (const Group* found = find_group(groups, d.name, GroupMode::Normal); found && time >= kDiscoverShortest) {
            d.found = *found;
            d.go(Search::Scanning);
            report(ctx, kEventFound);
            return;
        }
        // Of two that look for each other the first one makes the group.
        const auto others = others_discovering(d.name);
        if (time >= kDiscoverCreate && !others.empty() && local_mac() < *std::min_element(others.begin(), others.end())) {
            d.found = new_group(d.name, GroupMode::Normal);
            d.go(Search::Creating);
        }
        return;
    }
    case Search::Scanning:
        if (time < kScanTime) return;
        g_control.scanned = groups_around();
        d.go(Search::Joining);
        report(ctx, kEventScan);
        return;
    case Search::Joining:
    case Search::Creating:
        if (time < (d.step == Search::Joining ? kJoinTime : kCreateTime)) return;
        enter_group(d.found);
        d.go(Search::Waiting);
        report(ctx, kEventConnect);
        return;
    case Search::Waiting:
        if (!peers().empty() || time >= kDiscoverWait) done(0);
        return;
    case Search::Stopping:
        if (time < 50'000) return;
        leave();
        d.go(Search::Stopped);
        report(ctx, kEventDisconnect);
        return;
    case Search::Stopped:
        if (time >= 60'000) done(1);
        return;
    }
}

/// The library's own thread. It calls the handlers and keeps the messages flowing.
void control_thread(CpuContext* ctx) {
    const uint32_t number = ctx->r[4];
    while (g_control.initialized && g_control.thread == number) {
        changes_seen(ctx);
        pump(ctx);
        for (const Notice& notice : std::exchange(g_control.notices, {}))
            report(ctx, notice.event, notice.error, notice.handlers);
        if (!g_control.initialized || g_control.thread != number) break;
        run_request(ctx);
        if (!g_control.initialized || g_control.thread != number) break;
        run_discover(ctx);
        const bool busy = g_control.pending.what != Request::None ||
                          (g_control.discover.step != Search::None && g_control.discover.step != Search::Done);
        wait_for_change(ctx, busy ? 1'000u : 1'000'000u);
    }
    exit_kernel_thread(ctx);
}

/// Whether a request can be made now; otherwise $v0 is set.
bool ready(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return false; }
    const Search step = g_control.discover.step;
    if (g_control.pending.what != Request::None || (step != Search::None && step != Search::Done)) {
        ctx->r[2] = kBusy;
        return false;
    }
    return true;
}

Pending& start_request(CpuContext* ctx, Request what) {
    g_control.pending = {};
    g_control.pending.what = what;
    g_control.pending.since = host_now_us();
    g_control.radio_used = true;
    ctx->r[2] = 0;
    return g_control.pending;
}

/// The request succeeds here, and the handlers get the rest.
void notify(CpuContext* ctx, uint32_t event, uint32_t error = 0) {
    g_control.notices.push_back({event, error, g_control.handlers});
    g_control.radio_used = true;
    wake(ctx);
    ctx->r[2] = 0;
}

/// Requests that need to be outside a group fail later, through the handlers.
bool fails_in_group(CpuContext* ctx) {
    if (inet::access_in_use()) { // recorded for sceNetAdhocctlCreate
        notify(ctx, kEventError, inet::kRadioInUse);
        return true;
    }
    if (!group()) return false;
    notify(ctx, kEventError, kConnected);
    return true;
}

std::optional<GroupName> read_name(CpuContext* ctx, uint32_t address) {
    GroupName name{};
    for (uint32_t i = 0; address != 0 && i < name.size(); ++i) {
        const uint8_t c = ctx->mem->read_u8(address + i);
        if (c == 0) break;
        const bool allowed = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!allowed) return std::nullopt;
        name[i] = c;
    }
    return name;
}

void sceNetAdhocctlTerm(CpuContext* ctx) {
    if (g_control.initialized) {
        leave();
        announce_discovery(std::nullopt);
    }
    const uint32_t thread = g_control.thread;
    g_control = {};
    g_control.thread = thread;
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocctlInit(CpuContext* ctx) {
    const uint32_t stack = arg(ctx, 0), priority = arg(ctx, 1), id = arg(ctx, 2);
    if (g_control.initialized) {
        sceNetAdhocctlTerm(ctx);
        g_control.stopped_badly = true;
        ctx->r[2] = kInitializedAlready;
        return;
    }
    if (g_control.stopped_badly) { ctx->r[2] = kStoppedBadly; return; }
    if (stack < 0xc00u) { ctx->r[2] = kStackTooSmall; return; }
    if (id == 0 || ctx->mem->read_u32(id) > 2u) { ctx->r[2] = kBadArgument; return; }
    if (priority < 8u || priority > 119u) { ctx->r[2] = kBadPriority; return; }
    ctx->mem->read_block(id, g_control.id.data(), g_control.id.size());
    g_control.initialized = true;
    ++g_control.thread;
    if (guest_runtime_active())
        start_kernel_thread(ctx, "SceNetAdhocctl", &control_thread, g_control.thread, static_cast<int32_t>(priority),
                            std::min(stack, 0x10000u));
    ctx->r[2] = 0;
}

void sceNetAdhocctlAddHandler(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0) { ctx->r[2] = kBadArgument; return; }
    auto& handlers = g_control.handlers;
    for (uint32_t id = 0; id < 4u; ++id) {
        if (std::any_of(handlers.begin(), handlers.end(), [&](const Handler& h) { return h.id == id; })) continue;
        handlers.push_back({id, arg(ctx, 0), arg(ctx, 1), ctx->r[28]});
        ctx->r[2] = id;
        return;
    }
    ctx->r[2] = kTooManyHandlers;
}

void sceNetAdhocctlDelHandler(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    const uint32_t id = arg(ctx, 0);
    ctx->r[2] = std::erase_if(g_control.handlers, [&](const Handler& h) { return h.id == id; }) != 0 ? 0u : kBadHandler;
}

void sceNetAdhocctlCreate(CpuContext* ctx) {
    if (!ready(ctx)) return;
    const auto name = read_name(ctx, arg(ctx, 0));
    if (!name) { ctx->r[2] = kBadArgument; return; }
    if (fails_in_group(ctx)) return;
    start_request(ctx, Request::Create).group = new_group(*name, GroupMode::Normal);
}

void sceNetAdhocctlConnect(CpuContext* ctx) {
    if (!ready(ctx)) return;
    const auto name = read_name(ctx, arg(ctx, 0));
    if (!name) { ctx->r[2] = kBadArgument; return; }
    if (fails_in_group(ctx)) return;
    ask_around();
    start_request(ctx, Request::Connect).group = new_group(*name, GroupMode::Normal);
}

void sceNetAdhocctlJoin(CpuContext* ctx) {
    if (!ready(ctx)) return;
    const uint32_t info = arg(ctx, 0);
    if (info == 0) { ctx->r[2] = kBadArgument; return; }
    if (fails_in_group(ctx)) return;
    Group group;
    group.channel = ctx->mem->read_u32(info + 4u);
    ctx->mem->read_block(info + 8u, group.name.data(), group.name.size());
    group.id = read_mac(*ctx->mem, info + 16u);
    start_request(ctx, Request::Join).group = group;
}

void sceNetAdhocctlScan(CpuContext* ctx) {
    if (!ready(ctx)) return;
    g_control.scanned.clear();
    if (fails_in_group(ctx)) return;
    ask_around();
    start_request(ctx, Request::Scan);
}

void sceNetAdhocctlDisconnect(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (!group()) { notify(ctx, kEventDisconnect); return; }
    start_request(ctx, Request::Disconnect);
    if (g_control.members.empty()) announce_leaving();
}

uint32_t current_state() {
    if (!g_control.members.empty()) return kStateGame;
    const Pending& p = g_control.pending;
    if (p.what == Request::CreateGame || p.what == Request::JoinGame) return kStateNone;
    if (p.what == Request::Scan && elapsed() >= kScanStateDelay) return kStateScan;
    if (group()) return kStateConnected;
    if (g_control.discover.step == Search::Looking || g_control.discover.step == Search::Stopping) return kStateDiscover;
    return g_control.discover.step == Search::Scanning ? kStateScan : kStateNone;
}

void sceNetAdhocctlGetState(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0) { ctx->r[2] = kBadArgument; return; }
    ctx->mem->write_u32(arg(ctx, 0), current_state());
    ctx->r[2] = 0;
}

void sceNetAdhocctlGetAdhocId(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0) { ctx->r[2] = kBadArgument; return; }
    ctx->mem->write_block(arg(ctx, 0), g_control.id.data(), g_control.id.size());
    ctx->r[2] = 0;
}

void write_nickname(GuestMemory& mem, uint32_t address, const std::string& name) {
    std::array<char, 128> text{};
    std::copy_n(name.begin(), std::min(name.size(), text.size() - 1), text.begin());
    mem.write_block(address, text.data(), text.size());
}

void sceNetAdhocctlGetParameter(CpuContext* ctx) {
    const uint32_t to = arg(ctx, 0);
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (to == 0) { ctx->r[2] = kBadArgument; return; }
    if (!group()) { ctx->r[2] = kDisconnected; return; }
    ctx->mem->write_u32(to, group()->channel);
    ctx->mem->write_block(to + 4u, group()->name.data(), 8);
    write_nickname(*ctx->mem, to + 12u, system_nickname());
    write_mac(*ctx->mem, to + 140u, group()->id);
    ctx->r[2] = 0;
}

constexpr uint32_t kPeerSize = 152, kScanSize = 28;

void write_peer(GuestMemory& mem, uint32_t at, uint32_t next, const Peer& peer) {
    mem.write_u32(at, next);
    write_nickname(mem, at + 4u, peer.nickname);
    write_mac(mem, at + 132u, peer.mac);
    mem.write_u32(at + 144u, static_cast<uint32_t>(peer.heard_at));
    mem.write_u32(at + 148u, static_cast<uint32_t>(peer.heard_at >> 32u));
}

/// How many entries to write, after setting the size to what they take.
uint32_t entries_to_write(CpuContext* ctx, uint32_t size, uint32_t list, uint32_t entry, size_t count) {
    auto entries = static_cast<uint32_t>(count);
    if (list != 0) {
        const auto room = static_cast<int32_t>(ctx->mem->read_u32(size));
        entries = std::min(entries, room > 0 ? static_cast<uint32_t>(room) / entry : 0u);
    }
    ctx->mem->write_u32(size, entries * entry);
    return list != 0 ? entries : 0u;
}

void write_peers(CpuContext* ctx, uint32_t size, uint32_t list, const std::vector<Peer>& found) {
    const uint32_t count = entries_to_write(ctx, size, list, kPeerSize, found.size());
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = list + i * kPeerSize;
        write_peer(*ctx->mem, at, i + 1 < count ? at + kPeerSize : 0u, found[i]);
    }
    ctx->r[2] = 0;
}

void sceNetAdhocctlGetPeerList(CpuContext* ctx) {
    const uint32_t size = arg(ctx, 0), list = arg(ctx, 1);
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (size == 0) { ctx->r[2] = kBadArgument; return; }
    pump(ctx);
    if (!connected()) {
        ctx->mem->write_u32(size, 0);
        ctx->r[2] = kNoGroup;
        return;
    }
    if (list != 0 && static_cast<int32_t>(ctx->mem->read_u32(size)) < 0) { ctx->r[2] = kBadArgument; return; }
    write_peers(ctx, size, list, peers());
}

void sceNetAdhocctlGetPeerInfo(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0 || arg(ctx, 2) == 0) { ctx->r[2] = kBadArgument; return; }
    if (arg(ctx, 1) < kPeerSize) { ctx->r[2] = kTooSmall; return; }
    pump(ctx);
    const Mac mac = read_mac(*ctx->mem, arg(ctx, 0));
    for (const Peer& peer : peers()) {
        if (peer.mac != mac) continue;
        write_peer(*ctx->mem, arg(ctx, 2), 0, peer);
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = kNoEntry;
}

void sceNetAdhocctlGetNameByAddr(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0 || arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    pump(ctx);
    const Mac mac = read_mac(*ctx->mem, arg(ctx, 0));
    for (const Peer& peer : peers()) {
        if (peer.mac != mac) continue;
        write_nickname(*ctx->mem, arg(ctx, 1), peer.nickname);
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = kNoEntry;
}

void sceNetAdhocctlGetAddrByName(CpuContext* ctx) {
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0 || arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    pump(ctx);
    const std::string name = ctx->mem->read_cstr(arg(ctx, 0), 127);
    auto found = peers();
    std::erase_if(found, [&](const Peer& peer) { return peer.nickname != name; });
    write_peers(ctx, arg(ctx, 1), arg(ctx, 2), found);
}

void sceNetAdhocctlGetScanInfo(CpuContext* ctx) {
    const uint32_t size = arg(ctx, 0), list = arg(ctx, 1);
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (size == 0) { ctx->r[2] = kBadArgument; return; }
    const auto& found = g_control.scanned;
    const uint32_t count = entries_to_write(ctx, size, list, kScanSize, found.size());
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = list + i * kScanSize;
        ctx->mem->write_u32(at, i + 1 < count ? at + kScanSize : 0u);
        ctx->mem->write_u32(at + 4u, found[i].channel);
        ctx->mem->write_block(at + 8u, found[i].name.data(), 8);
        write_mac(*ctx->mem, at + 16u, found[i].id);
        ctx->mem->write_u16(at + 22u, 0);
        ctx->mem->write_u32(at + 24u, static_cast<uint32_t>(found[i].mode));
    }
    ctx->r[2] = 0;
}

// ---- Game mode

void create_game(CpuContext* ctx, uint32_t type, uint32_t enough, uint32_t count, uint32_t members, uint32_t timeout) {
    if (!ready(ctx)) return;
    const uint32_t name_address = arg(ctx, 0);
    const auto name = read_name(ctx, name_address);
    const uint32_t most = type == 1u ? 4u : 16u;
    if (name_address == 0 || !name || members == 0 || type < 1u || type > 3u || count < 2u || count > most || enough < 2u ||
        enough > count) {
        ctx->r[2] = kBadArgument;
        return;
    }
    if (fails_in_group(ctx)) return;
    std::vector<Mac> list(count);
    for (uint32_t i = 0; i < count; ++i) list[i] = read_mac(*ctx->mem, members + i * 6u);
    if (list[0] != local_mac()) {
        notify(ctx, kEventError, kBadAddress);
        return;
    }
    Pending& p = start_request(ctx, Request::CreateGame);
    p.group = new_group(*name, GroupMode::Game);
    p.members = std::move(list);
    p.enough = enough;
    p.timeout_us = timeout;
}

void sceNetAdhocctlCreateEnterGameMode(CpuContext* ctx) {
    create_game(ctx, arg(ctx, 1), arg(ctx, 2), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4));
}
void sceNetAdhocctlCreateEnterGameModeMin(CpuContext* ctx) {
    create_game(ctx, arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4), arg(ctx, 5));
}

void sceNetAdhocctlJoinEnterGameMode(CpuContext* ctx) {
    if (!ready(ctx)) return;
    const auto name = read_name(ctx, arg(ctx, 0));
    if (arg(ctx, 0) == 0 || !name || arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    if (fails_in_group(ctx)) return;
    const Mac master = read_mac(*ctx->mem, arg(ctx, 1));
    const uint32_t timeout = arg(ctx, 2);
    ask_around();
    Pending& p = start_request(ctx, Request::JoinGame);
    p.group.name = *name;
    p.master = master;
    p.timeout_us = timeout;
}

void sceNetAdhocctlExitGameMode(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (!g_control.members.empty()) start_request(ctx, Request::Disconnect);
    else ctx->r[2] = group() ? kNotGameGroup : 0u;
}

void sceNetAdhocctlGetGameModeInfo(CpuContext* ctx) {
    const uint32_t to = arg(ctx, 0);
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (g_control.members.empty()) { ctx->r[2] = kNotInGameMode; return; }
    if (to == 0) { ctx->r[2] = kBadArgument; return; }
    ctx->mem->write_u32(to, static_cast<uint32_t>(g_control.members.size()));
    for (uint32_t i = 0; i < g_control.members.size(); ++i) write_mac(*ctx->mem, to + 4u + i * 6u, g_control.members[i]);
    ctx->r[2] = 0;
}

// ---- sceNetAdhocDiscover

void sceNetAdhocDiscoverInitStart(CpuContext* ctx) {
    Discover& d = g_control.discover;
    if (!g_control.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (d.step != Search::None) { ctx->r[2] = kDiscoverBusy; return; }
    if (arg(ctx, 0) == 0) { ctx->r[2] = kBadArgument; return; }
    d.parameter = arg(ctx, 0);
    ctx->mem->read_block(d.parameter + 4u, d.name.data(), d.name.size());
    d.go(Search::Starting);
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocDiscoverStop(CpuContext* ctx) {
    Discover& d = g_control.discover;
    if (d.step != Search::None && d.step != Search::Stopping && d.step != Search::Stopped && d.step != Search::Done)
        d.go(Search::Stopping);
    ctx->r[2] = 0;
}

void sceNetAdhocDiscoverTerm(CpuContext* ctx) {
    if (g_control.discover.step != Search::None) announce_discovery(std::nullopt);
    g_control.discover = {};
    ctx->r[2] = 0;
}

void sceNetAdhocDiscoverUpdate(CpuContext* ctx) { ctx->r[2] = 0; }
void sceNetAdhocDiscoverRequestSuspend(CpuContext* ctx) { ctx->r[2] = kDiscoverCannotSuspend; }
void sceNetAdhocDiscoverGetStatus(CpuContext* ctx) {
    const Search step = g_control.discover.step;
    ctx->r[2] = step == Search::None ? 0u : step == Search::Done ? 2u : 1u;
}

} // namespace

bool connected() { return group().has_value() && current_state() != kStateNone; }
const std::vector<Mac>& game_members() { return g_control.members; }
bool radio_used() { return g_control.radio_used; }
void use_radio() { g_control.radio_used = true; }
bool in_group() { return group().has_value(); }

uint32_t start_connecting(CpuContext* ctx, uint32_t name_address) {
    const uint32_t before = std::exchange(ctx->r[4], name_address);
    sceNetAdhocctlConnect(ctx);
    ctx->r[4] = before;
    return ctx->r[2];
}

void receive_game_ready(const Mac& from, const std::vector<Mac>& members, uint64_t start_in_us) {
    Pending& p = g_control.pending;
    if (p.what != Request::JoinGame || !p.visible || from != p.master) return;
    if (std::find(members.begin(), members.end(), local_mac()) == members.end()) return;
    p.members = members;
    p.starts_at = host_now_us() + std::min<uint64_t>(start_in_us, 10'000'000u);
}

void register_control(nid::NidRegistry& reg) {
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlInit", &sceNetAdhocctlInit, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlTerm", &sceNetAdhocctlTerm, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlAddHandler", &sceNetAdhocctlAddHandler, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlDelHandler", &sceNetAdhocctlDelHandler, true);
    // The same for other system modules, such as the one that looks for friends nearby (PPSSPP, sceNetAdhoc.cpp).
    reg.register_handler("sceNetAdhocctl_lib", 0xF8BABD85u, "sceNetAdhocctlAddInternalHandler", &sceNetAdhocctlAddHandler, true);
    reg.register_handler("sceNetAdhocctl_lib", 0x1C679240u, "sceNetAdhocctlDelInternalHandler", &sceNetAdhocctlDelHandler, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlCreate", &sceNetAdhocctlCreate, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlConnect", &sceNetAdhocctlConnect, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlJoin", &sceNetAdhocctlJoin, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlScan", &sceNetAdhocctlScan, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlDisconnect", &sceNetAdhocctlDisconnect, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetState", &sceNetAdhocctlGetState, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetAdhocId", &sceNetAdhocctlGetAdhocId, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetParameter", &sceNetAdhocctlGetParameter, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetPeerList", &sceNetAdhocctlGetPeerList, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetPeerInfo", &sceNetAdhocctlGetPeerInfo, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetNameByAddr", &sceNetAdhocctlGetNameByAddr, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetAddrByName", &sceNetAdhocctlGetAddrByName, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetScanInfo", &sceNetAdhocctlGetScanInfo, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlCreateEnterGameMode", &sceNetAdhocctlCreateEnterGameMode, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlCreateEnterGameModeMin", &sceNetAdhocctlCreateEnterGameModeMin, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlJoinEnterGameMode", &sceNetAdhocctlJoinEnterGameMode, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlExitGameMode", &sceNetAdhocctlExitGameMode, true);
    reg.register_by_name("sceNetAdhocctl", "sceNetAdhocctlGetGameModeInfo", &sceNetAdhocctlGetGameModeInfo, true);
    reg.register_by_name("sceNetAdhocDiscover", "sceNetAdhocDiscoverInitStart", &sceNetAdhocDiscoverInitStart, true);
    reg.register_by_name("sceNetAdhocDiscover", "sceNetAdhocDiscoverStop", &sceNetAdhocDiscoverStop, true);
    reg.register_by_name("sceNetAdhocDiscover", "sceNetAdhocDiscoverTerm", &sceNetAdhocDiscoverTerm, true);
    reg.register_by_name("sceNetAdhocDiscover", "sceNetAdhocDiscoverUpdate", &sceNetAdhocDiscoverUpdate, true);
    reg.register_by_name("sceNetAdhocDiscover", "sceNetAdhocDiscoverGetStatus", &sceNetAdhocDiscoverGetStatus, true);
    reg.register_by_name("sceNetAdhocDiscover", "sceNetAdhocDiscoverRequestSuspend", &sceNetAdhocDiscoverRequestSuspend, true);
}

} // namespace anypsp::prx::adhoc
