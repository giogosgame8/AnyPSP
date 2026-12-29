#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <deque>
#include <memory>

// sceNetAdhocMatching: finds partners in a group. A host tells what it offers in its hellos,
// clients ask to join, and the host accepts them; in the third mode two equals pair up. The
// recordings were made with two consoles, so what they do not show is what several clients of one
// host do with each other.

namespace anypsp::prx::adhoc {
namespace {

constexpr uint32_t kBadMode = 0x80410801u, kBadCount = 0x80410803u, kBufferTooSmall = 0x80410804u, kBadOptLength = 0x80410805u,
                   kBadArgument = 0x80410806u, kBadId = 0x80410807u, kNoMoreIds = 0x80410808u,
                   kRunning = 0x8041080au, kNotRunning = 0x8041080bu, kUnknownTarget = 0x8041080cu, kNotAsked = 0x8041080du,
                   kFull = 0x8041080eu, kInProgress = 0x8041080fu, kEstablishedAlready = 0x80410810u,
                   kInitializedAlready = 0x80410812u, kNotInitialized = 0x80410813u, kPortInUse = 0x80410814u,
                   kStackTooSmall = 0x80410815u, kBadDataLength = 0x80410816u, kNotEstablished = 0x80410817u,
                   kDataBusy = 0x80410818u;

constexpr uint32_t kEventHello = 1, kEventRequest = 2, kEventLeave = 3, kEventDeny = 4, kEventCancel = 5, kEventAccept = 6,
                   kEventEstablished = 7, kEventTimeout = 8, kEventBye = 10, kEventData = 11, kEventDataAck = 12,
                   kEventDataTimeout = 13;

constexpr uint32_t kLastId = 15;
constexpr uint32_t kOptTail = 16; // GetHelloOpt returns this much more than was set
constexpr uint32_t kMemberSize = 12;
constexpr uint32_t kSmallestStack = 0xc00;
// A program that is there but busy, for example because its window is being moved, is not gone.
constexpr uint64_t kPresent = 2'000'000;

enum class Mode : uint32_t { Host = 1, Client = 2, Equal = 3 };
/// Asked: it has asked us. Accepted: we have said yes, but it has not confirmed that yet.
enum class State { Known, Requested, Asked, Accepted, Established };
enum class Kind : uint8_t { Hello, Request, Accept, Confirm, Cancel, Bye, Data, DataAck, Alive };

using Bytes = std::vector<uint8_t>;

struct Target {
    Mac mac{};
    State state = State::Known;
    uint32_t session = 0; // number that the one who asked has chosen
    uint64_t heard_at = 0, sent_at = 0;
    Bytes opt; // of our request or answer, which is sent until there is one to it

    bool sending = false;
    uint32_t data_number = 0, last_data = 0;
    Bytes data;
    uint64_t data_since = 0, data_sent_at = 0;
};

struct Event {
    uint32_t what = 0;
    Mac from{};
    Bytes opt;
};

struct Matching {
    uint32_t id = 0;
    Mode mode = Mode::Host;
    uint32_t most = 0; // members, this console included
    uint16_t port = 0;
    uint64_t hello_interval = 0, alive_interval = 0, repeat_interval = 0;
    uint32_t tries = 0;
    uint32_t handler = 0, gp = 0;
    bool running = false;
    uint32_t run = 0; // counts the starts
    Bytes hello;
    uint64_t next_hello = 0;
    std::vector<Target> targets;
    std::vector<Mac> list; // the members as the host has told a client
    std::deque<Event> events;
};

struct Library {
    bool initialized = false;
    uint32_t pool = 0;
    uint32_t last_id = 0;
    uint32_t sessions = 0;
    std::vector<std::unique_ptr<Matching>> all;
};
Library g_matching;

uint32_t arg(const CpuContext* ctx, uint32_t index) {
    return index < 8u ? ctx->r[4 + index] : ctx->mem->read_u32(ctx->r[29] + (index - 8u) * 4u);
}

Matching* find(uint32_t id) {
    for (const auto& m : g_matching.all)
        if (m->id == id) return m.get();
    return nullptr;
}

/// The running one that $a0 names; otherwise $v0 is set.
Matching* find_running(CpuContext* ctx) {
    Matching* m = g_matching.initialized ? find(arg(ctx, 0)) : nullptr;
    ctx->r[2] = !g_matching.initialized ? kNotInitialized : !m ? kBadId : m->running ? 0u : kNotRunning;
    return m && m->running ? m : nullptr;
}

Target* find_target(Matching& m, const Mac& mac) {
    for (Target& t : m.targets)
        if (t.mac == mac) return &t;
    return nullptr;
}

Target& known_target(Matching& m, const Mac& mac) {
    if (Target* t = find_target(m, mac)) return *t;
    m.targets.emplace_back().mac = mac;
    return m.targets.back();
}

uint32_t members(const Matching& m, bool with_accepted) {
    return 1u + static_cast<uint32_t>(std::count_if(m.targets.begin(), m.targets.end(), [&](const Target& t) {
               return t.state == State::Established || (with_accepted && t.state == State::Accepted);
           }));
}

/// The host first, then its clients as they came. The console itself is the first until its host
/// has sent the list.
std::vector<Mac> member_list(const Matching& m) {
    if (!m.list.empty()) return m.list;
    std::vector<Mac> list{local_mac()};
    for (const Target& t : m.targets)
        if (t.state == State::Established) list.push_back(t.mac);
    return list;
}

void add_event(Matching& m, uint32_t what, const Mac& from, std::span<const uint8_t> opt = {}) {
    // Nobody needs an old hello after a new one.
    if (what == kEventHello)
        std::erase_if(m.events, [&](const Event& e) { return e.what == kEventHello && e.from == from; });
    m.events.push_back({what, from, {opt.begin(), opt.end()}});
    changed();
}

Writer message(const Matching& m, Kind kind, uint32_t session) {
    return Writer().number(m.port).number(static_cast<uint8_t>(kind)).number(static_cast<uint8_t>(m.mode)).number(session);
}
void send_to(const Matching& m, const Target& t, Kind kind, std::span<const uint8_t> opt = {}) {
    send(Channel::Matching, t.mac, message(m, kind, t.session).bytes(opt));
}
void send_data(const Matching& m, Target& t) {
    t.data_sent_at = host_now_us();
    send(Channel::Matching, t.mac, message(m, Kind::Data, t.session).number(t.data_number).bytes(t.data));
}
void send_alive(const Matching& m, Target& t) {
    t.sent_at = host_now_us();
    Writer w = message(m, Kind::Alive, t.session);
    if (m.mode == Mode::Host)
        for (const Mac& mac : member_list(m)) w.bytes(mac);
    send(Channel::Matching, t.mac, w);
}

void set_state(Matching& m, Target& t, State state) {
    t.state = state;
    t.sent_at = t.heard_at = host_now_us();
    t.opt.clear();
    t.sending = false;
    if (state == State::Established) t.data_number = t.last_data = 0;
    if (m.mode == Mode::Client && state != State::Established) m.list.clear();
    changed();
}

/// How long a console may be silent.
uint64_t patience(const Matching& m) {
    const uint64_t interval = m.alive_interval != 0 ? m.alive_interval : m.repeat_interval;
    return interval * std::max(m.tries, 1u);
}

bool present(const Mac& mac) {
    const auto all = peers();
    const uint64_t now = host_now_us();
    return std::any_of(all.begin(), all.end(), [&](const Peer& p) { return p.mac == mac && now < p.heard_at + kPresent; });
}

// ---- Messages

void receive_request(Matching& m, const Mac& from, uint32_t session, std::span<const uint8_t> opt) {
    Target* t = &known_target(m, from);
    if (t->session == session) {
        t->heard_at = host_now_us();
        // The same request again: only the answer to it may have been lost.
        if (t->state == State::Known) send_to(m, *t, Kind::Cancel);
        return;
    }
    if (t->state == State::Established) add_event(m, kEventLeave, from); // it no longer knows of the old session
    set_state(m, *t, State::Known);
    t->session = session;
    if (members(m, true) >= m.most) {
        send_to(m, *t, Kind::Cancel);
        return;
    }
    // In the mode for equals both may ask at the same time. Then the later request counts. The
    // recordings do not show this case.
    set_state(m, *t, State::Asked);
    add_event(m, kEventRequest, from, opt);
}

void receive_cancel(Matching& m, Target& t, std::span<const uint8_t> opt) {
    const State state = t.state;
    if (state == State::Known) return;
    set_state(m, t, State::Known);
    add_event(m, state == State::Requested ? kEventDeny : state == State::Established ? kEventLeave : kEventCancel, t.mac, opt);
}

void receive_known(Matching& m, Target& t, Kind kind, Reader& rest) {
    t.heard_at = host_now_us();
    switch (kind) {
    case Kind::Accept:
        if (t.state == State::Requested) {
            set_state(m, t, State::Established);
            add_event(m, kEventAccept, t.mac, rest.rest());
            add_event(m, kEventEstablished, t.mac);
        }
        send_to(m, t, t.state == State::Established ? Kind::Confirm : Kind::Cancel);
        break;
    case Kind::Confirm:
        if (t.state != State::Accepted) break;
        set_state(m, t, State::Established);
        add_event(m, kEventEstablished, t.mac);
        break;
    case Kind::Cancel: receive_cancel(m, t, rest.rest()); break;
    case Kind::Data: {
        const auto number = rest.number<uint32_t>();
        // What is still under way when the partner has just confirmed comes again.
        if (!rest.ok() || t.state != State::Established) break;
        if (number != t.last_data) {
            t.last_data = number;
            add_event(m, kEventData, t.mac, rest.rest());
        }
        send(Channel::Matching, t.mac, message(m, Kind::DataAck, t.session).number(number));
        break;
    }
    case Kind::DataAck:
        if (!t.sending || rest.number<uint32_t>() != t.data_number) break;
        t.sending = false;
        add_event(m, kEventDataAck, t.mac);
        break;
    case Kind::Alive: {
        if (t.state == State::Known) send_to(m, t, Kind::Cancel);
        if (t.state != State::Established || m.mode != Mode::Client) break;
        std::vector<Mac> list;
        for (auto bytes = rest.rest(); bytes.size() >= 6u; bytes = bytes.subspan(6)) {
            Mac mac{};
            std::copy_n(bytes.begin(), mac.size(), mac.begin());
            list.push_back(mac);
        }
        // Only once we are on it.
        if (std::find(list.begin(), list.end(), local_mac()) != list.end()) m.list = std::move(list);
        break;
    }
    default: break;
    }
}

void receive_hello(Matching& m, const Mac& from, Mode mode, std::span<const uint8_t> opt) {
    if (mode != (m.mode == Mode::Client ? Mode::Host : Mode::Equal) || m.mode == Mode::Host) return;
    // While a console asks or has a partner it hears no hellos.
    if (std::any_of(m.targets.begin(), m.targets.end(),
                    [](const Target& t) { return t.state != State::Known && t.state != State::Asked; }))
        return;
    known_target(m, from).heard_at = host_now_us();
    add_event(m, kEventHello, from, opt);
}

// ---- Time

void run_target(Matching& m, Target& t, uint64_t now) {
    if (t.state == State::Known) return;
    if (now > t.heard_at + patience(m) && !present(t.mac)) {
        send_to(m, t, Kind::Cancel);
        set_state(m, t, State::Known);
        add_event(m, kEventTimeout, t.mac);
        return;
    }
    if (t.state == State::Established) {
        if (m.alive_interval != 0 && now >= t.sent_at + m.alive_interval) send_alive(m, t);
        if (!t.sending || now < t.data_sent_at + m.repeat_interval) return;
        if (now >= t.data_since + m.repeat_interval * m.tries && !present(t.mac)) {
            t.sending = false;
            add_event(m, kEventDataTimeout, t.mac);
        } else {
            send_data(m, t);
        }
    } else if (t.state != State::Asked && now >= t.sent_at + m.repeat_interval) {
        t.sent_at = now;
        send_to(m, t, t.state == State::Requested ? Kind::Request : Kind::Accept, t.opt);
    }
}

// ---- The thread that calls the handler

void call_handler(CpuContext* ctx, const Matching& m, const Event& event) {
    if (m.handler == 0) return;
    constexpr uint32_t kOptOffset = 16;
    const auto size = static_cast<uint32_t>(event.opt.size());
    const uint32_t memory = sysmem::allocate(1, sysmem::Placement::High, kOptOffset + std::max(size, 4u));
    if (memory == 0) return;
    write_mac(*ctx->mem, memory, event.from);
    if (size != 0) ctx->mem->write_block(memory + kOptOffset, event.opt.data(), size);
    ctx->r[28] = m.gp;
    call_guest_function(ctx, m.handler, {m.id, event.what, memory, size, size != 0 ? memory + kOptOffset : 0u});
    sysmem::release(memory);
}

void matching_thread(CpuContext* ctx) {
    const uint32_t id = ctx->r[4] & 0xffu, run = ctx->r[4] >> 8u;
    // Handlers may stop and delete it.
    const auto current = [&] {
        Matching* m = find(id);
        return m && m->running && (m->run & 0xffffffu) == run ? m : nullptr;
    };
    while (current()) {
        changes_seen(ctx);
        pump(ctx);
        while (Matching* m = current()) {
            if (m->events.empty()) break;
            const Event event = std::move(m->events.front());
            m->events.pop_front();
            call_handler(ctx, *m, event);
        }
        if (!current()) break;
        wait_for_change(ctx, 10'000u);
    }
    exit_kernel_thread(ctx);
}

// ---- Functions

void stop(Matching& m) {
    if (!m.running) return;
    for (const Target& t : m.targets) send_to(m, t, Kind::Bye);
    m.running = false;
    m.targets.clear();
    m.list.clear();
    m.events.clear();
    changed();
}

void sceNetAdhocMatchingInit(CpuContext* ctx) {
    if (g_matching.initialized) { ctx->r[2] = kInitializedAlready; return; }
    g_matching.initialized = true;
    g_matching.pool = arg(ctx, 0) - std::min(arg(ctx, 0), 0x20u);
    ctx->r[2] = 0;
}

void sceNetAdhocMatchingTerm(CpuContext* ctx) {
    for (const auto& m : g_matching.all) stop(*m);
    g_matching.all.clear();
    g_matching.initialized = false;
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocMatchingCreate(CpuContext* ctx) {
    const uint32_t mode = arg(ctx, 0), most = arg(ctx, 1), hello = arg(ctx, 4), alive = arg(ctx, 5), repeat = arg(ctx, 7);
    const auto port = static_cast<uint16_t>(arg(ctx, 2));
    const auto tries = static_cast<int32_t>(arg(ctx, 6));
    if (!g_matching.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (mode < 1u || mode > 3u) { ctx->r[2] = kBadMode; return; }
    if (most < 2u || most > 16u) { ctx->r[2] = kBadCount; return; }
    if (static_cast<int32_t>(arg(ctx, 3)) < static_cast<int32_t>(4u + most * 6u)) { ctx->r[2] = kBufferTooSmall; return; }
    if (repeat == 0 || tries < 0 || (mode != static_cast<uint32_t>(Mode::Client) && (hello == 0 || alive == 0))) {
        ctx->r[2] = kBadArgument;
        return;
    }
    auto& all = g_matching.all;
    if (std::any_of(all.begin(), all.end(), [&](const auto& m) { return m->port == port; })) { ctx->r[2] = kPortInUse; return; }
    if (all.size() >= kLastId) { ctx->r[2] = kNoMoreIds; return; }
    do {
        g_matching.last_id = g_matching.last_id % kLastId + 1u;
    } while (find(g_matching.last_id));
    auto made = std::make_unique<Matching>();
    made->id = g_matching.last_id;
    made->mode = static_cast<Mode>(mode);
    made->most = most;
    made->port = port;
    made->hello_interval = hello;
    made->alive_interval = alive;
    made->repeat_interval = repeat;
    made->tries = static_cast<uint32_t>(tries);
    made->handler = arg(ctx, 8);
    made->gp = ctx->r[28];
    ctx->r[2] = made->id;
    all.push_back(std::move(made));
}

/// Reads data that a program sends along, or returns nothing when it makes no sense.
std::optional<Bytes> read_opt(CpuContext* ctx, uint32_t length, uint32_t address) {
    if (static_cast<int32_t>(length) < 0 || length > 0xffffu || (length != 0 && address == 0)) return std::nullopt;
    Bytes opt(length);
    if (length != 0) ctx->mem->read_block(address, opt.data(), length);
    return opt;
}

void start(CpuContext* ctx, uint32_t priority, uint32_t stack, uint32_t length, uint32_t opt) {
    static uint32_t runs = 0;
    Matching* m = g_matching.initialized ? find(arg(ctx, 0)) : nullptr;
    if (!m) { ctx->r[2] = g_matching.initialized ? kBadId : kNotInitialized; return; }
    if (m->running) { ctx->r[2] = kRunning; return; }
    Bytes hello;
    if (m->mode != Mode::Client) {
        auto read = read_opt(ctx, length, opt);
        if (!read) { ctx->r[2] = kBadOptLength; return; }
        hello = std::move(*read);
    }
    m->hello = std::move(hello);
    m->running = true;
    m->run = ++runs & 0xffffffu;
    m->next_hello = host_now_us();
    if (guest_runtime_active())
        start_kernel_thread(ctx, "SceNetAdhocMatching", &matching_thread, m->id | m->run << 8u, static_cast<int32_t>(priority),
                            std::min(stack, 0x10000u));
    ctx->r[2] = 0;
}

// Both threads of the real library are one here: that of the events. The stack of the other one is not checked, because
// Ridge Racer 2 passes 0 for it. The recordings only have stacks that are both too small or both large enough.
void sceNetAdhocMatchingStart(CpuContext* ctx) {
    if (arg(ctx, 2) < kSmallestStack) { ctx->r[2] = kStackTooSmall; return; }
    start(ctx, arg(ctx, 1), arg(ctx, 2), arg(ctx, 5), arg(ctx, 6));
}

/// Also takes the memory partitions for the stacks.
void sceNetAdhocMatchingStart2(CpuContext* ctx) {
    constexpr uint32_t kPartitions = 8;
    if (arg(ctx, 2) < kSmallestStack) { ctx->r[2] = kStackTooSmall; return; }
    if (arg(ctx, 3) > kPartitions || arg(ctx, 6) > kPartitions) { ctx->r[2] = kBadId; return; }
    start(ctx, arg(ctx, 1), arg(ctx, 2), arg(ctx, 7), arg(ctx, 8));
}

void sceNetAdhocMatchingStop(CpuContext* ctx) {
    if (!g_matching.initialized) { ctx->r[2] = kNotInitialized; return; }
    Matching* m = find(arg(ctx, 0));
    if (!m) { ctx->r[2] = kBadId; return; }
    stop(*m);
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocMatchingDelete(CpuContext* ctx) {
    if (!g_matching.initialized) { ctx->r[2] = kNotInitialized; return; }
    const uint32_t id = arg(ctx, 0);
    const Matching* m = find(id);
    if (!m) { ctx->r[2] = kBadId; return; }
    if (m->running) { ctx->r[2] = kRunning; return; }
    std::erase_if(g_matching.all, [&](const auto& o) { return o->id == id; });
    ctx->r[2] = 0;
}

/// Asks a console to be a partner, or accepts one that has asked.
void sceNetAdhocMatchingSelectTarget(CpuContext* ctx) {
    Matching* m = find_running(ctx);
    if (!m) return;
    if (arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    auto opt = read_opt(ctx, arg(ctx, 2), arg(ctx, 3));
    if (!opt) { ctx->r[2] = kBadOptLength; return; }
    pump(ctx);
    Target* t = find_target(*m, read_mac(*ctx->mem, arg(ctx, 1)));
    if (!t) { ctx->r[2] = kUnknownTarget; return; }
    switch (t->state) {
    case State::Established: ctx->r[2] = kEstablishedAlready; return;
    case State::Requested:
    case State::Accepted: ctx->r[2] = kInProgress; return;
    case State::Asked:
        if (members(*m, true) >= m->most) { ctx->r[2] = kFull; return; }
        set_state(*m, *t, State::Accepted);
        t->opt = std::move(*opt);
        send_to(*m, *t, Kind::Accept, t->opt);
        break;
    case State::Known:
        if (m->mode == Mode::Host) { ctx->r[2] = kNotAsked; return; }
        for (const Target& other : m->targets) {
            if (other.state == State::Established) { ctx->r[2] = kFull; return; }
            if (other.state == State::Requested) { ctx->r[2] = kInProgress; return; }
        }
        set_state(*m, *t, State::Requested);
        // Never 0, and different from those of the last sessions with the same console.
        t->session = (static_cast<uint32_t>(host_now_us()) << 8u) | (++g_matching.sessions % 255u + 1u);
        t->opt = std::move(*opt);
        send_to(*m, *t, Kind::Request, t->opt);
        break;
    }
    wake(ctx);
    ctx->r[2] = 0;
}

void cancel_target(CpuContext* ctx, uint32_t length, uint32_t address) {
    Matching* m = find_running(ctx);
    if (!m) return;
    if (arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    const auto opt = read_opt(ctx, length, address);
    if (!opt) { ctx->r[2] = kBadOptLength; return; }
    pump(ctx);
    Target* t = find_target(*m, read_mac(*ctx->mem, arg(ctx, 1)));
    if (!t) { ctx->r[2] = kUnknownTarget; return; }
    if (t->state == State::Known) { ctx->r[2] = kNotAsked; return; }
    send_to(*m, *t, Kind::Cancel, *opt);
    set_state(*m, *t, State::Known);
    wake(ctx);
    ctx->r[2] = 0;
}
void sceNetAdhocMatchingCancelTarget(CpuContext* ctx) { cancel_target(ctx, 0, 0); }
void sceNetAdhocMatchingCancelTargetWithOpt(CpuContext* ctx) { cancel_target(ctx, arg(ctx, 2), arg(ctx, 3)); }

void sceNetAdhocMatchingSendData(CpuContext* ctx) {
    Matching* m = find_running(ctx);
    if (!m) return;
    if (arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    Target* t = find_target(*m, read_mac(*ctx->mem, arg(ctx, 1)));
    if (!t) { ctx->r[2] = kUnknownTarget; return; }
    auto data = read_opt(ctx, arg(ctx, 2), arg(ctx, 3));
    if (!data || data->empty()) { ctx->r[2] = kBadDataLength; return; }
    if (t->state != State::Established) { ctx->r[2] = kNotEstablished; return; }
    if (t->sending) { ctx->r[2] = kDataBusy; return; }
    t->sending = true;
    t->data = std::move(*data);
    ++t->data_number;
    t->data_since = host_now_us();
    send_data(*m, *t);
    ctx->r[2] = 0;
}

/// What was sent can arrive all the same.
void sceNetAdhocMatchingAbortSendData(CpuContext* ctx) {
    Matching* m = find_running(ctx);
    if (!m) return;
    if (arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    Target* t = find_target(*m, read_mac(*ctx->mem, arg(ctx, 1)));
    if (!t) { ctx->r[2] = kUnknownTarget; return; }
    t->sending = false;
    ctx->r[2] = 0;
}

void sceNetAdhocMatchingSetHelloOpt(CpuContext* ctx) {
    Matching* m = find_running(ctx);
    if (!m) return;
    if (m->mode == Mode::Client) { ctx->r[2] = kBadMode; return; }
    auto opt = read_opt(ctx, arg(ctx, 1), arg(ctx, 2));
    if (!opt) { ctx->r[2] = kBadOptLength; return; }
    m->hello = std::move(*opt);
    ctx->r[2] = 0;
}

/// A PSP returns 16 bytes more than there are, which start with a 1.
void sceNetAdhocMatchingGetHelloOpt(CpuContext* ctx) {
    const Matching* m = find_running(ctx);
    if (!m) return;
    const uint32_t length = arg(ctx, 1), to = arg(ctx, 2);
    if (m->mode == Mode::Client) { ctx->r[2] = kBadMode; return; }
    if (length == 0) { ctx->r[2] = kBadArgument; return; }
    Bytes opt = m->hello;
    if (!opt.empty()) {
        opt.push_back(1);
        opt.resize(m->hello.size() + kOptTail);
    }
    auto size = static_cast<uint32_t>(opt.size());
    if (to != 0) {
        size = std::min(size, static_cast<uint32_t>(std::max(static_cast<int32_t>(ctx->mem->read_u32(length)), 0)));
        if (size != 0) ctx->mem->write_block(to, opt.data(), size);
    }
    ctx->mem->write_u32(length, size);
    ctx->r[2] = 0;
}

void sceNetAdhocMatchingGetMembers(CpuContext* ctx) {
    const Matching* m = find_running(ctx);
    if (!m) return;
    const uint32_t size = arg(ctx, 1), to = arg(ctx, 2);
    if (size == 0) { ctx->r[2] = kBadArgument; return; }
    const auto list = member_list(*m);
    auto count = static_cast<uint32_t>(list.size());
    if (to != 0) count = std::min(count, ctx->mem->read_u32(size) / kMemberSize);
    for (uint32_t i = 0; to != 0 && i < count; ++i) {
        const uint32_t at = to + i * kMemberSize;
        ctx->mem->write_u32(at, i + 1 < count ? at + kMemberSize : 0u);
        write_mac(*ctx->mem, at + 4u, list[i]);
        ctx->mem->write_u16(at + 10u, 0);
    }
    ctx->mem->write_u32(size, count * kMemberSize);
    ctx->r[2] = 0;
}

// The memory that Init reserves is not used here, so all of it is always free.
void sceNetAdhocMatchingGetPoolMaxAlloc(CpuContext* ctx) { ctx->r[2] = g_matching.initialized ? 0u : kNotInitialized; }
void sceNetAdhocMatchingGetPoolStat(CpuContext* ctx) {
    const uint32_t to = arg(ctx, 0);
    if (!g_matching.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (to == 0) { ctx->r[2] = kBadArgument; return; }
    ctx->mem->write_u32(to, g_matching.pool);
    ctx->mem->write_u32(to + 4u, 0);
    ctx->mem->write_u32(to + 8u, g_matching.pool);
    ctx->r[2] = 0;
}

} // namespace

void receive_matching(const Mac& from, Reader message) {
    const auto port = message.number<uint16_t>();
    const auto kind = static_cast<Kind>(message.number<uint8_t>());
    const auto mode = static_cast<Mode>(message.number<uint8_t>());
    const auto session = message.number<uint32_t>();
    if (!message.ok()) return;
    for (const auto& matching : g_matching.all) {
        Matching& m = *matching;
        if (!m.running || m.port != port) continue;
        Target* t = find_target(m, from);
        if (kind == Kind::Hello) {
            receive_hello(m, from, mode, message.rest());
        } else if (kind == Kind::Request) {
            if (mode == (m.mode == Mode::Host ? Mode::Client : Mode::Equal) && m.mode != Mode::Client)
                receive_request(m, from, session, message.rest());
        } else if (kind == Kind::Bye) {
            if (!t) return;
            std::erase_if(m.targets, [&](const Target& o) { return o.mac == from; });
            if (m.mode == Mode::Client) m.list.clear();
            add_event(m, kEventBye, from);
        } else if (t && t->session == session) {
            receive_known(m, *t, kind, message);
        } else if (kind == Kind::Alive || kind == Kind::Accept) { // of a session that is over
            Target unknown;
            unknown.mac = from;
            unknown.session = session;
            send_to(m, unknown, Kind::Cancel);
        }
        return;
    }
}

void run_matching_timers() {
    const uint64_t now = host_now_us();
    for (const auto& matching : g_matching.all) {
        Matching& m = *matching;
        if (!m.running) continue;
        for (Target& t : m.targets) run_target(m, t, now);
        // A console that has gone without a word is forgotten.
        std::erase_if(m.targets, [&](const Target& t) {
            return t.state == State::Known && now > t.heard_at + patience(m) + kPresent && !is_peer(t.mac);
        });
        if (m.mode == Mode::Client || now < m.next_hello) continue;
        m.next_hello = now + m.hello_interval;
        const bool asking = std::any_of(m.targets.begin(), m.targets.end(), [](const Target& t) { return t.state == State::Requested; });
        if (members(m, true) < m.most && !asking)
            send(Channel::Matching, kBroadcast, message(m, Kind::Hello, 0).bytes(m.hello));
    }
}

void register_matching(nid::NidRegistry& reg) {
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingInit", &sceNetAdhocMatchingInit, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingTerm", &sceNetAdhocMatchingTerm, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingCreate", &sceNetAdhocMatchingCreate, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingStart", &sceNetAdhocMatchingStart, true);
    reg.register_handler("sceNetAdhocMatching", 0xE8454C65u, "sceNetAdhocMatchingStart2", &sceNetAdhocMatchingStart2, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingStop", &sceNetAdhocMatchingStop, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingDelete", &sceNetAdhocMatchingDelete, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingSelectTarget", &sceNetAdhocMatchingSelectTarget, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingCancelTarget", &sceNetAdhocMatchingCancelTarget, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingCancelTargetWithOpt", &sceNetAdhocMatchingCancelTargetWithOpt, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingSendData", &sceNetAdhocMatchingSendData, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingAbortSendData", &sceNetAdhocMatchingAbortSendData, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingSetHelloOpt", &sceNetAdhocMatchingSetHelloOpt, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingGetHelloOpt", &sceNetAdhocMatchingGetHelloOpt, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingGetMembers", &sceNetAdhocMatchingGetMembers, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingGetPoolMaxAlloc", &sceNetAdhocMatchingGetPoolMaxAlloc, true);
    reg.register_by_name("sceNetAdhocMatching", "sceNetAdhocMatchingGetPoolStat", &sceNetAdhocMatchingGetPoolStat, true);
}

} // namespace anypsp::prx::adhoc
