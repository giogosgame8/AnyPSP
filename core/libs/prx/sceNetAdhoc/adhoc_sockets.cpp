#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <deque>
#include <memory>

// sceNetAdhoc: PDP sockets send single messages, PTP sockets are connections.

namespace anypsp::prx::adhoc {
namespace {

constexpr uint32_t kBadId = 0x80410701u, kBadAddress = 0x80410702u, kBadPort = 0x80410703u, kBadLength = 0x80410705u,
                   kDeleted = 0x80410707u, kAlerted = 0x80410708u, kPortInUse = 0x8041070au,
                   kNotConnected = 0x8041070bu, kDisconnected = 0x8041070cu, kNotListening = 0x8040070eu,
                   kNoMoreIds = 0x8041070fu, kBadArgument = 0x80410711u, kNotInitialized = 0x80410712u,
                   kInitializedAlready = 0x80410713u, kException = 0x80410717u, kRefused = 0x80410718u,
                   kBufferTooSmall = 0x80400706u;

constexpr uint32_t kAlertSend = 0x10, kAlertReceive = 0x20, kAlertPoll = 0x40, kAlertConnect = 0x80, kAlertAccept = 0x100,
                   kAlertFlush = 0x200, kAlerts = 0x3f0;
constexpr uint32_t kEventSend = 1, kEventReceive = 2, kEventConnect = 4, kEventAccept = 8, kEventFlush = 0x10,
                   kEventBadId = 0x100, kEventAlert = 0x400, kEventClosed = 0x800;

constexpr uint32_t kLastId = 255;         // PDP and PTP together
constexpr uint32_t kMaxDatagram = 65523;
constexpr uint32_t kSegment = 1444;       // most data of a connection in one message
constexpr uint64_t kSegmentTime = 900;    // two messages of a connection arrive this far apart (us)
constexpr uint64_t kSendAgain = 100'000;  // when nobody confirmed what was sent
constexpr uint64_t kLongestGoodbye = 10'000'000;

struct Datagram {
    Mac from{};
    uint16_t port = 0;
    std::vector<uint8_t> data;
};

struct Pdp {
    uint32_t id = 0;
    uint32_t alerts = 0;
    uint16_t port = 0;
    uint32_t buffer = 0;
    std::deque<Datagram> received;

    uint32_t waiting() const {
        size_t size = 0;
        for (const Datagram& d : received) size += d.data.size();
        return static_cast<uint32_t>(size);
    }
};

enum class PtpState : uint32_t { Closed = 0, Listening = 1, Connecting = 2, Connected = 4 };

struct Ptp {
    int32_t id = -1; // -1: nobody has accepted the connection yet
    uint32_t alerts = 0;
    uint16_t port = 0, peer_port = 0;
    Mac peer{};
    uint32_t buffer = 0;
    uint64_t send_interval = 0;
    uint32_t send_count = 0;
    uint32_t backlog = 0;
    PtpState state = PtpState::Closed;
    bool refused = false;
    uint32_t connection = 0; // number that the side that opened it has chosen
    int32_t listener = 0;    // that it waits at
    bool goodbye = false;    // the program has closed it, but the peer does not know yet

    uint64_t opened_at = 0, connected_at = 0, sent_at = 0, progress_at = 0;

    // Positions count the bytes since the start of the connection.
    std::deque<uint8_t> out; // not confirmed yet
    uint32_t out_position = 0, sent_position = 0, send_limit = 0;

    struct Segment {
        uint64_t due = 0;
        uint32_t size = 0;
        bool told = false; // that it can be read
    };
    std::deque<uint8_t> in;
    std::deque<Segment> segments;
    uint32_t in_position = 0;
    uint64_t last_due = 0;
    uint64_t closes_at = 0; // the peer has closed it

    uint32_t readable() const {
        const uint64_t now = host_now_us();
        uint32_t size = 0;
        for (const Segment& s : segments)
            if (s.due <= now) size += s.size;
        return size;
    }
    uint32_t room() const { return buffer - std::min<uint32_t>(buffer, static_cast<uint32_t>(in.size())); }
    uint32_t free_to_send() const { return buffer - std::min<uint32_t>(buffer, static_cast<uint32_t>(out.size())); }
};

struct Sockets {
    bool initialized = false;
    uint32_t last_id = 0;
    std::vector<std::unique_ptr<Pdp>> pdp;
    std::vector<std::unique_ptr<Ptp>> ptp; // in the order in which they were made
    uint32_t next_connection = 1;
    uint16_t next_port = 0x1000;
};
Sockets g_sockets;

enum class PtpMessage : uint8_t { Open, Opened, Refuse, Data, Confirm, Close, Closed };

template <typename T> uint32_t arg(const CpuContext* ctx, T index) { return ctx->r[4 + index]; }

Pdp* find_pdp(uint32_t id) {
    for (const auto& s : g_sockets.pdp)
        if (s->id == id) return s.get();
    return nullptr;
}
Ptp* find_ptp(uint32_t id) {
    for (const auto& s : g_sockets.ptp)
        if (s->id > 0 && static_cast<uint32_t>(s->id) == id) return s.get();
    return nullptr;
}

/// Uses up a number, also when the socket cannot be made in the end.
uint32_t next_id() {
    for (uint32_t i = 0; i < kLastId; ++i) {
        g_sockets.last_id = g_sockets.last_id % kLastId + 1u;
        if (!find_pdp(g_sockets.last_id) && !find_ptp(g_sockets.last_id)) return g_sockets.last_id;
    }
    return 0;
}

template <typename InUse> uint16_t choose_port(InUse in_use) {
    do {
        g_sockets.next_port = g_sockets.next_port >= 0x7fff ? uint16_t{0x1000} : static_cast<uint16_t>(g_sockets.next_port + 1);
    } while (in_use(g_sockets.next_port));
    return g_sockets.next_port;
}
bool pdp_port_used(uint16_t port) {
    return std::any_of(g_sockets.pdp.begin(), g_sockets.pdp.end(), [&](const auto& s) { return s->port == port; });
}
bool ptp_port_used(uint16_t port) {
    return std::any_of(g_sockets.ptp.begin(), g_sockets.ptp.end(),
                       [&](const auto& s) { return s->port == port && s->listener == 0 && !s->goodbye; });
}

uint32_t buffer_size(uint32_t size) { return static_cast<int32_t>(size) < 0 ? 0x10000u : std::min(size, 0x100000u); }

void sceNetAdhocInit(CpuContext* ctx) {
    if (g_sockets.initialized) { ctx->r[2] = kInitializedAlready; return; }
    g_sockets.initialized = true;
    g_sockets.last_id = 0;
    ctx->r[2] = 0;
}

void say_goodbye(Ptp& s);

void sceNetAdhocTerm(CpuContext* ctx) {
    for (size_t i = 0; i < g_sockets.ptp.size(); ++i) say_goodbye(*g_sockets.ptp[i]);
    g_sockets.pdp.clear();
    g_sockets.ptp.clear();
    g_sockets.initialized = false;
    wake(ctx);
    ctx->r[2] = 0;
}

// ---- PDP

void sceNetAdhocPdpCreate(CpuContext* ctx) {
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0 || arg(ctx, 3) != 0) { ctx->r[2] = kBadArgument; return; }
    const uint32_t id = next_id();
    auto port = static_cast<uint16_t>(arg(ctx, 1));
    if (!connected() || read_mac(*ctx->mem, arg(ctx, 0)) != local_mac()) { ctx->r[2] = kBadAddress; return; }
    if (port == 0xffff) { ctx->r[2] = kBadPort; return; }
    if (port != 0 && pdp_port_used(port)) { ctx->r[2] = kPortInUse; return; }
    if (id == 0) { ctx->r[2] = kNoMoreIds; return; }
    auto socket = std::make_unique<Pdp>();
    socket->id = id;
    socket->port = port != 0 ? port : choose_port(&pdp_port_used);
    socket->buffer = buffer_size(arg(ctx, 2));
    g_sockets.pdp.push_back(std::move(socket));
    ctx->r[2] = id;
}

void sceNetAdhocPdpDelete(CpuContext* ctx) {
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 1) != 0) { ctx->r[2] = kBadArgument; return; }
    const uint32_t id = arg(ctx, 0);
    const auto removed = std::erase_if(g_sockets.pdp, [&](const auto& s) { return s->id == id; });
    if (removed == 0) { ctx->r[2] = kBadId; return; }
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocPdpSend(CpuContext* ctx) {
    const uint32_t mac = arg(ctx, 1), port = arg(ctx, 2) & 0xffffu, data = arg(ctx, 3), size = arg(ctx, 4), flag = arg(ctx, 6);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (mac == 0 || flag > 1u) { ctx->r[2] = kBadArgument; return; }
    pump(ctx);
    const Pdp* socket = find_pdp(arg(ctx, 0));
    if (!socket) { ctx->r[2] = kBadId; return; }
    const Mac to = read_mac(*ctx->mem, mac);
    if (to == kNoMac || (to != kBroadcast && (to[0] & 1u) != 0)) { ctx->r[2] = kBadAddress; return; }
    if (port == 0 || port == 0xffffu) { ctx->r[2] = kBadPort; return; }
    if (size > kMaxDatagram || (size != 0 && data == 0)) { ctx->r[2] = kBadLength; return; }
    if (socket->alerts & kAlertSend) { ctx->r[2] = kAlerted; return; }
    std::vector<uint8_t> bytes(size);
    if (size != 0) ctx->mem->read_block(data, bytes.data(), size);
    program_sends(to);
    send(Channel::Pdp, to, Writer().number(socket->port).number(static_cast<uint16_t>(port)).bytes(bytes));
    if (to == local_mac()) wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocPdpRecv(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), mac = arg(ctx, 1), port = arg(ctx, 2), data = arg(ctx, 3), length = arg(ctx, 4),
                   timeout = arg(ctx, 5), flag = arg(ctx, 6);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (data == 0 || length == 0 || flag > 1u) { ctx->r[2] = kBadArgument; return; }
    bool found = false;
    ctx->r[2] = wait_for(ctx, timeout, flag == 0, [&]() -> std::optional<uint32_t> {
        Pdp* socket = find_pdp(id);
        if (!socket) return found ? kDeleted : kBadId;
        found = true;
        if (socket->received.empty()) return socket->alerts & kAlertReceive ? std::optional(kAlerted) : std::nullopt;
        const Datagram& first = socket->received.front();
        if (mac != 0) write_mac(*ctx->mem, mac, first.from);
        if (port != 0) ctx->mem->write_u16(port, first.port);
        const auto size = static_cast<uint32_t>(first.data.size());
        const bool fits = static_cast<int32_t>(ctx->mem->read_u32(length)) >= static_cast<int32_t>(size);
        ctx->mem->write_u32(length, size);
        if (!fits) return kBufferTooSmall; // and it stays there
        if (size != 0) ctx->mem->write_block(data, first.data.data(), size);
        socket->received.pop_front();
        return 0u;
    });
}

/// Writes a list whose entries start with the address of the next one. `write` gets the index and
/// the address of an entry.
template <typename Write>
void write_list(CpuContext* ctx, uint32_t size_address, uint32_t list, uint32_t entry, size_t count, Write write) {
    if (size_address == 0) { ctx->r[2] = kBadArgument; return; }
    auto& mem = *ctx->mem;
    if (list != 0) {
        count = std::min<size_t>(count, mem.read_u32(size_address) / entry);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t at = list + static_cast<uint32_t>(i) * entry;
            mem.write_u32(at, i + 1 < count ? at + entry : 0u);
            write(i, at);
        }
    }
    mem.write_u32(size_address, static_cast<uint32_t>(count) * entry);
    ctx->r[2] = 0;
}

void sceNetAdhocGetPdpStat(CpuContext* ctx) {
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    pump(ctx);
    write_list(ctx, arg(ctx, 0), arg(ctx, 1), 20u, g_sockets.pdp.size(), [&](size_t i, uint32_t at) {
        const Pdp& s = *g_sockets.pdp[i];
        ctx->mem->write_u32(at + 4u, s.id);
        write_mac(*ctx->mem, at + 8u, local_mac());
        ctx->mem->write_u16(at + 14u, s.port);
        ctx->mem->write_u32(at + 16u, s.waiting());
    });
}

// ---- PTP

Writer ptp_message(const Ptp& s, PtpMessage kind) {
    return Writer().number(static_cast<uint8_t>(kind)).number(s.port).number(s.peer_port).number(s.connection);
}

void send_open(Ptp& s) {
    s.sent_at = host_now_us();
    send(Channel::Ptp, s.peer, ptp_message(s, PtpMessage::Open).number(s.buffer));
}
void send_opened(const Ptp& s) { send(Channel::Ptp, s.peer, ptp_message(s, PtpMessage::Opened).number(s.buffer)); }
void send_confirm(const Ptp& s) {
    send(Channel::Ptp, s.peer, ptp_message(s, PtpMessage::Confirm).number(s.in_position).number(s.in_position + s.room()));
}
void send_close(Ptp& s) {
    s.sent_at = host_now_us();
    send(Channel::Ptp, s.peer, ptp_message(s, PtpMessage::Close).number(s.out_position + static_cast<uint32_t>(s.out.size())));
}

/// Sends what the peer has room for. `s` may change meanwhile, when the peer is on this console.
void send_data(Ptp& s) {
    for (;;) {
        const uint32_t end = s.out_position + static_cast<uint32_t>(s.out.size());
        const uint32_t left = std::min(end - s.sent_position, s.send_limit - s.sent_position);
        if (s.state != PtpState::Connected || s.sent_position == end || s.sent_position == s.send_limit) return;
        const uint32_t size = std::min(left, kSegment);
        const auto from = s.out.begin() + (s.sent_position - s.out_position);
        const std::vector<uint8_t> data(from, from + size);
        const uint32_t position = s.sent_position;
        s.sent_position += size;
        s.sent_at = host_now_us();
        send(Channel::Ptp, s.peer, ptp_message(s, PtpMessage::Data).number(position).bytes(data));
    }
}

void say_goodbye(Ptp& s) {
    if (s.state == PtpState::Connecting || s.state == PtpState::Connected) {
        send_data(s);
        send_close(s);
    }
}

void close_connection(Ptp& s) {
    s.state = PtpState::Closed;
    s.out.clear();
    s.sent_position = s.send_limit = s.out_position;
    changed();
}

uint64_t give_up_time(const Ptp& s) { return std::max<uint64_t>(s.send_interval, 10'000) * (uint64_t{s.send_count} + 1u); }

/// A PSP looks at the age of what the peer has not confirmed once in each interval, counted from when the connection was
/// made, and gives up at the first look at which it is too old (pspautotests net/adhoc/pair/vanishtiming).
bool too_old(const Ptp& s, uint64_t now) {
    const uint64_t interval = std::max<uint64_t>(s.send_interval, 10'000);
    const uint64_t last_look = s.connected_at + (now - s.connected_at) / interval * interval;
    return last_look > s.progress_at + give_up_time(s);
}

uint32_t make_ptp(CpuContext* ctx, uint32_t mac, uint16_t port, bool bad_peer, uint32_t peer_port, std::unique_ptr<Ptp>& socket) {
    const uint32_t id = next_id();
    if (!connected() || read_mac(*ctx->mem, mac) != local_mac() || bad_peer) return kBadAddress;
    if (port == 0xffffu || peer_port == 0 || peer_port == 0xffffu) return kBadPort;
    if (port != 0 && ptp_port_used(port)) return kPortInUse;
    if (id == 0) return kNoMoreIds;
    socket = std::make_unique<Ptp>();
    socket->id = static_cast<int32_t>(id);
    socket->port = port != 0 ? port : choose_port(&ptp_port_used);
    return 0;
}

void sceNetAdhocPtpOpen(CpuContext* ctx) {
    const uint32_t mac = arg(ctx, 0), peer = arg(ctx, 2), peer_port = arg(ctx, 3) & 0xffffu;
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (mac == 0 || peer == 0 || arg(ctx, 7) != 0) { ctx->r[2] = kBadArgument; return; }
    pump(ctx);
    const Mac peer_mac = read_mac(*ctx->mem, peer);
    std::unique_ptr<Ptp> made;
    if (const uint32_t error = make_ptp(ctx, mac, static_cast<uint16_t>(arg(ctx, 1)), peer_mac == kNoMac, peer_port, made)) {
        ctx->r[2] = error;
        return;
    }
    Ptp& s = *made;
    s.peer = peer_mac;
    s.peer_port = static_cast<uint16_t>(peer_port);
    s.buffer = buffer_size(arg(ctx, 4));
    s.send_interval = arg(ctx, 5);
    s.send_count = std::min(arg(ctx, 6), 1000u);
    s.state = PtpState::Connecting;
    s.connection = static_cast<uint32_t>(host_now_us()) * 16u + (g_sockets.next_connection++ & 15u);
    s.opened_at = host_now_us();
    const auto id = static_cast<uint32_t>(s.id);
    // An old connection between the same ports is over.
    std::erase_if(g_sockets.ptp, [&](const auto& o) {
        return o->goodbye && o->port == s.port && o->peer == s.peer && o->peer_port == s.peer_port;
    });
    g_sockets.ptp.push_back(std::move(made));
    program_sends(s.peer);
    send_open(s); // it does not wait for sceNetAdhocPtpConnect
    wake(ctx);
    ctx->r[2] = id;
}

void sceNetAdhocPtpListen(CpuContext* ctx) {
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 0) == 0 || arg(ctx, 6) != 0) { ctx->r[2] = kBadArgument; return; }
    std::unique_ptr<Ptp> made;
    if (const uint32_t error = make_ptp(ctx, arg(ctx, 0), static_cast<uint16_t>(arg(ctx, 1)), false, 1u, made)) {
        ctx->r[2] = error;
        return;
    }
    made->buffer = buffer_size(arg(ctx, 2));
    made->send_interval = arg(ctx, 3);
    made->send_count = std::min(arg(ctx, 4), 1000u);
    made->backlog = std::max(arg(ctx, 5), 1u);
    made->state = PtpState::Listening;
    ctx->r[2] = static_cast<uint32_t>(made->id);
    g_sockets.ptp.push_back(std::move(made));
}

void sceNetAdhocPtpConnect(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), flag = arg(ctx, 2);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (flag > 1u) { ctx->r[2] = kBadArgument; return; }
    bool found = false;
    ctx->r[2] = wait_for(ctx, arg(ctx, 1), flag == 0, [&]() -> std::optional<uint32_t> {
        const Ptp* s = find_ptp(id);
        if (!s) return found ? kDeleted : kBadId;
        found = true;
        switch (s->state) {
        case PtpState::Connected: return 0u;
        case PtpState::Listening: return kNotListening;
        case PtpState::Closed: return s->refused ? kRefused : kDisconnected;
        case PtpState::Connecting: break;
        }
        return s->alerts & kAlertConnect ? std::optional(kAlerted) : std::nullopt;
    });
}

Ptp* first_waiting(int32_t listener) {
    for (const auto& s : g_sockets.ptp)
        if (s->id < 0 && s->listener == listener) return s.get();
    return nullptr;
}

void sceNetAdhocPtpAccept(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), mac = arg(ctx, 1), port = arg(ctx, 2), flag = arg(ctx, 4);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (flag > 1u) { ctx->r[2] = kBadArgument; return; }
    bool found = false;
    ctx->r[2] = wait_for(ctx, arg(ctx, 3), flag == 0, [&]() -> std::optional<uint32_t> {
        const Ptp* listener = find_ptp(id);
        if (!listener) return found ? kDeleted : kBadId;
        found = true;
        if (listener->state != PtpState::Listening) return kNotListening;
        Ptp* s = first_waiting(listener->id);
        if (!s) return listener->alerts & kAlertAccept ? std::optional(kAlerted) : std::nullopt;
        const uint32_t new_id = next_id();
        if (new_id == 0) return kNoMoreIds;
        s->id = static_cast<int32_t>(new_id);
        if (mac != 0) write_mac(*ctx->mem, mac, s->peer);
        if (port != 0) ctx->mem->write_u16(port, s->peer_port);
        return new_id;
    });
}

void sceNetAdhocPtpSend(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), data = arg(ctx, 1), length = arg(ctx, 2), flag = arg(ctx, 4);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (length == 0 || flag > 1u) { ctx->r[2] = kBadArgument; return; }
    const uint32_t size = ctx->mem->read_u32(length);
    uint32_t done = 0;
    bool found = false;
    const uint32_t result = wait_for(ctx, arg(ctx, 3), flag == 0, [&]() -> std::optional<uint32_t> {
        Ptp* s = find_ptp(id);
        if (!s) return found ? kDeleted : kBadId;
        if (s->state == PtpState::Listening || s->state == PtpState::Connecting) return kNotConnected;
        if (static_cast<int32_t>(size) < 0 || data == 0) return kBadLength;
        found = true; // from here on *length counts what was taken
        if (s->state == PtpState::Closed) return kDisconnected;
        if (s->alerts & kAlertSend) return kAlerted;
        if (const uint32_t now = std::min(size - done, s->free_to_send()); now != 0) {
            std::vector<uint8_t> bytes(now);
            ctx->mem->read_block(data + done, bytes.data(), now);
            if (s->out.empty()) s->progress_at = host_now_us();
            s->out.insert(s->out.end(), bytes.begin(), bytes.end());
            done += now;
            program_sends(s->peer);
            send_data(*s);
        }
        return done == size ? std::optional(0u) : std::nullopt;
    });
    if (found) ctx->mem->write_u32(length, done);
    if (done != 0) wake(ctx);
    ctx->r[2] = result;
}

void sceNetAdhocPtpRecv(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), data = arg(ctx, 1), length = arg(ctx, 2), flag = arg(ctx, 4);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (data == 0 || length == 0 || flag > 1u) { ctx->r[2] = kBadArgument; return; }
    const uint32_t size = ctx->mem->read_u32(length);
    bool found = false;
    ctx->r[2] = wait_for(ctx, arg(ctx, 3), flag == 0, [&]() -> std::optional<uint32_t> {
        Ptp* s = find_ptp(id);
        if (!s) return found ? kDeleted : kBadId;
        found = true;
        if (s->state == PtpState::Listening || s->state == PtpState::Connecting) return kNotConnected;
        if (static_cast<int32_t>(size) < 0) return kBadLength;
        const uint32_t count = std::min(size, s->readable());
        if (count == 0 && size != 0) {
            if (s->state == PtpState::Closed) return kDisconnected;
            return s->alerts & kAlertReceive ? std::optional(kAlerted) : std::nullopt;
        }
        const std::vector<uint8_t> bytes(s->in.begin(), s->in.begin() + count);
        s->in.erase(s->in.begin(), s->in.begin() + count);
        for (uint32_t left = count; left != 0;) {
            const uint32_t part = std::min(left, s->segments.front().size);
            left -= part;
            if ((s->segments.front().size -= part) == 0) s->segments.pop_front();
        }
        if (count != 0) ctx->mem->write_block(data, bytes.data(), count);
        ctx->mem->write_u32(length, count);
        if (s->state == PtpState::Connected) send_confirm(*s); // there is room again
        return 0u;
    });
}

void sceNetAdhocPtpFlush(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), flag = arg(ctx, 2);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (flag > 1u) { ctx->r[2] = kBadArgument; return; }
    bool found = false;
    ctx->r[2] = wait_for(ctx, arg(ctx, 1), flag == 0, [&]() -> std::optional<uint32_t> {
        const Ptp* s = find_ptp(id);
        if (!s) return found ? kDeleted : kBadId;
        found = true;
        if (s->state == PtpState::Listening || s->state == PtpState::Connecting) return kNotConnected;
        if (s->state == PtpState::Closed) return kDisconnected;
        if (s->out.empty()) return 0u;
        return s->alerts & kAlertFlush ? std::optional(kAlerted) : std::nullopt;
    });
}

void sceNetAdhocPtpClose(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 1) != 0) { ctx->r[2] = kBadArgument; return; }
    pump(ctx);
    Ptp* s = find_ptp(id);
    if (!s) { ctx->r[2] = kBadId; return; }
    if (s->state == PtpState::Listening) {
        // So do the connections that nobody has accepted.
        const int32_t listener = s->id;
        for (size_t i = 0; i < g_sockets.ptp.size(); ++i)
            if (g_sockets.ptp[i]->id < 0 && g_sockets.ptp[i]->listener == listener) say_goodbye(*g_sockets.ptp[i]);
        std::erase_if(g_sockets.ptp, [&](const auto& o) { return o->id < 0 && o->listener == listener; });
    }
    const bool tell = s->state == PtpState::Connected && s->peer != local_mac();
    say_goodbye(*s);
    s->id = 0;
    s->listener = 0;
    if (tell) {
        s->goodbye = true;
        s->opened_at = host_now_us();
    } else {
        std::erase_if(g_sockets.ptp, [&](const auto& o) { return o.get() == s; });
    }
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocGetPtpStat(CpuContext* ctx) {
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    pump(ctx);
    std::vector<const Ptp*> list;
    for (const auto& s : g_sockets.ptp)
        if (!s->goodbye) list.push_back(s.get());
    write_list(ctx, arg(ctx, 0), arg(ctx, 1), 36u, list.size(), [&](size_t i, uint32_t at) {
        const Ptp& s = *list[i];
        auto& mem = *ctx->mem;
        mem.write_u32(at + 4u, static_cast<uint32_t>(s.id));
        write_mac(mem, at + 8u, local_mac());
        write_mac(mem, at + 14u, s.peer);
        mem.write_u16(at + 20u, s.port);
        mem.write_u16(at + 22u, s.peer_port);
        mem.write_u32(at + 24u, static_cast<uint32_t>(s.out.size()));
        mem.write_u32(at + 28u, s.readable());
        mem.write_u32(at + 32u, static_cast<uint32_t>(s.state));
    });
}

Ptp* find_connection(const Mac& peer, uint16_t port, uint16_t peer_port, uint32_t connection) {
    for (const auto& s : g_sockets.ptp)
        if (s->state != PtpState::Listening && s->port == port && s->peer == peer && s->peer_port == peer_port &&
            s->connection == connection)
            return s.get();
    return nullptr;
}

void receive_open(const Mac& from, uint16_t port, uint16_t peer_port, uint32_t connection, uint32_t room) {
    // Between two ports of this console both ends have the same number, but not the same port.
    if (const Ptp* known = find_connection(from, port, peer_port, connection)) {
        if (known->state == PtpState::Connected) send_opened(*known);
        return;
    }
    const auto listener = std::find_if(g_sockets.ptp.begin(), g_sockets.ptp.end(), [&](const auto& s) {
        return s->state == PtpState::Listening && s->port == port;
    });
    auto made = std::make_unique<Ptp>();
    Ptp& s = *made;
    s.port = port;
    s.peer = from;
    s.peer_port = peer_port;
    s.connection = connection;
    if (listener == g_sockets.ptp.end()) {
        send(Channel::Ptp, from, ptp_message(s, PtpMessage::Refuse));
        return;
    }
    const Ptp& l = **listener;
    const auto waiting = std::count_if(g_sockets.ptp.begin(), g_sockets.ptp.end(),
                                       [&](const auto& o) { return o->id < 0 && o->listener == l.id; });
    if (static_cast<uint32_t>(waiting) >= l.backlog) return; // nobody answers
    s.listener = l.id;
    s.buffer = l.buffer;
    s.send_interval = l.send_interval;
    s.send_count = l.send_count;
    s.state = PtpState::Connected;
    s.connected_at = host_now_us();
    s.send_limit = room;
    g_sockets.ptp.push_back(std::move(made));
    send_opened(s);
    changed();
}

void receive_data(Ptp& s, uint32_t position, std::span<const uint8_t> data) {
    if (position == s.in_position && data.size() <= s.room()) {
        const uint64_t now = host_now_us();
        if (!data.empty()) {
            const uint64_t due = s.peer == local_mac() ? now : std::max(now, s.last_due + kSegmentTime);
            s.in.insert(s.in.end(), data.begin(), data.end());
            s.segments.push_back({due, static_cast<uint32_t>(data.size())});
            s.last_due = due;
            s.in_position += static_cast<uint32_t>(data.size());
            changed();
        }
    }
    send_confirm(s);
}

void receive_confirm(Ptp& s, uint32_t position, uint32_t limit) {
    const uint32_t confirmed = position - s.out_position;
    if (confirmed > s.out.size()) return; // an old one
    if (confirmed != 0) {
        s.out.erase(s.out.begin(), s.out.begin() + confirmed);
        s.out_position = position;
        if (static_cast<int32_t>(s.sent_position - position) < 0) s.sent_position = position;
        changed();
    }
    s.progress_at = host_now_us();
    if (static_cast<int32_t>(limit - s.send_limit) > 0) s.send_limit = limit;
    send_data(s);
}

// ---- Alerts and polling

uint32_t* find_alerts(uint32_t id) {
    if (Pdp* s = find_pdp(id)) return &s->alerts;
    if (Ptp* s = find_ptp(id)) return &s->alerts;
    return nullptr;
}

void sceNetAdhocSetSocketAlert(CpuContext* ctx) {
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    uint32_t* alerts = find_alerts(arg(ctx, 0));
    if (!alerts) { ctx->r[2] = kBadId; return; }
    *alerts = arg(ctx, 1) & kAlerts;
    wake(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocGetSocketAlert(CpuContext* ctx) {
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    const uint32_t* alerts = find_alerts(arg(ctx, 0));
    if (!alerts) { ctx->r[2] = kBadId; return; }
    ctx->mem->write_u32(arg(ctx, 1), *alerts);
    ctx->r[2] = 0;
}

uint32_t events_of(uint32_t id) {
    if (const Pdp* s = find_pdp(id)) {
        if (s->alerts & kAlertPoll) return kEventAlert;
        return kEventSend | (s->received.empty() ? 0u : kEventReceive);
    }
    const Ptp* s = find_ptp(id);
    if (!s) return kEventBadId;
    if (s->alerts & kAlertPoll) return kEventAlert;
    switch (s->state) {
    case PtpState::Closed: return kEventClosed;
    case PtpState::Listening: return kEventSend | kEventFlush | (first_waiting(s->id) ? kEventAccept : 0u);
    case PtpState::Connecting: return kEventSend | kEventFlush;
    case PtpState::Connected: break;
    }
    return kEventConnect | (s->free_to_send() != 0 ? kEventSend : 0u) | (s->out.empty() ? kEventFlush : 0u) |
           (s->readable() != 0 ? kEventReceive : 0u);
}

void sceNetAdhocPollSocket(CpuContext* ctx) {
    const uint32_t list = arg(ctx, 0), count = arg(ctx, 1), flag = arg(ctx, 3);
    if (!g_sockets.initialized) { ctx->r[2] = kNotInitialized; return; }
    if (list == 0 || static_cast<int32_t>(count) <= 0 || flag > 1u) { ctx->r[2] = kBadArgument; return; }
    const uint32_t result = wait_for(ctx, arg(ctx, 2), flag == 0, [&]() -> std::optional<uint32_t> {
        // As recorded: an unknown number in the second place shows in the first one.
        for (uint32_t i = 0; i < count; ++i) {
            if (events_of(ctx->mem->read_u32(list + i * 12u)) != kEventBadId) continue;
            ctx->mem->write_u32(list + 8u, kEventBadId);
            return kBadId;
        }
        uint32_t ready = 0;
        bool exception = false;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t at = list + i * 12u;
            uint32_t events = events_of(ctx->mem->read_u32(at));
            const bool special = (events & (kEventAlert | kEventClosed)) != 0;
            if (!special) events &= ctx->mem->read_u32(at + 4u);
            ctx->mem->write_u32(at + 8u, events);
            exception = exception || special;
            ready += events != 0;
        }
        if (exception) return kException;
        return ready != 0 ? std::optional(ready) : std::nullopt;
    });
    ctx->r[2] = result == kWouldBlock ? 0u : result;
}

} // namespace

bool sockets_initialized() { return g_sockets.initialized; }

void receive_pdp(const Mac& from, Reader message) {
    const auto from_port = message.number<uint16_t>(), port = message.number<uint16_t>();
    if (!message.ok()) return;
    const auto data = message.rest();
    for (const auto& s : g_sockets.pdp) {
        if (s->port != port) continue;
        if (s->waiting() + data.size() > s->buffer) return; // lost
        s->received.push_back({from, from_port, {data.begin(), data.end()}});
        changed();
    }
}

void receive_ptp(const Mac& from, Reader message) {
    const auto kind = static_cast<PtpMessage>(message.number<uint8_t>());
    const auto peer_port = message.number<uint16_t>(), port = message.number<uint16_t>();
    const auto connection = message.number<uint32_t>();
    if (!message.ok()) return;
    if (kind == PtpMessage::Open) {
        receive_open(from, port, peer_port, connection, message.number<uint32_t>());
        return;
    }
    Ptp* s = find_connection(from, port, peer_port, connection);
    if (!s) {
        Ptp unknown;
        unknown.port = port;
        unknown.peer = from;
        unknown.peer_port = peer_port;
        unknown.connection = connection;
        if (kind == PtpMessage::Close) send(Channel::Ptp, from, ptp_message(unknown, PtpMessage::Closed));
        else if (kind == PtpMessage::Data) send(Channel::Ptp, from, ptp_message(unknown, PtpMessage::Refuse));
        return;
    }
    switch (kind) {
    case PtpMessage::Opened:
        if (s->state != PtpState::Connecting) break;
        s->state = PtpState::Connected;
        s->connected_at = host_now_us();
        s->send_limit = message.number<uint32_t>();
        changed();
        break;
    case PtpMessage::Refuse:
    case PtpMessage::Closed:
        if (s->goodbye) {
            std::erase_if(g_sockets.ptp, [&](const auto& o) { return o.get() == s; });
        } else if (s->state != PtpState::Closed) {
            s->refused = s->state == PtpState::Connecting;
            close_connection(*s);
        }
        break;
    case PtpMessage::Data: {
        const auto position = message.number<uint32_t>();
        if (s->state == PtpState::Connected && message.ok()) receive_data(*s, position, message.rest());
        break;
    }
    case PtpMessage::Confirm: {
        const auto position = message.number<uint32_t>(), limit = message.number<uint32_t>();
        if (s->state == PtpState::Connected && message.ok()) receive_confirm(*s, position, limit);
        break;
    }
    case PtpMessage::Close:
        // Only when everything before it has arrived; otherwise it comes again.
        if (message.number<uint32_t>() != s->in_position) break;
        send(Channel::Ptp, s->peer, ptp_message(*s, PtpMessage::Closed));
        if (s->state != PtpState::Connected || s->closes_at != 0) break;
        s->closes_at = std::max(host_now_us(), s->last_due);
        if (s->closes_at <= host_now_us()) close_connection(*s);
        break;
    case PtpMessage::Open: break;
    }
}

void run_socket_timers() {
    const uint64_t now = host_now_us();
    for (size_t i = 0; i < g_sockets.ptp.size(); ++i) { // more may come at the end
        Ptp& s = *g_sockets.ptp[i];
        if (!s.segments.empty() && !s.segments.front().told && s.segments.front().due <= now) {
            s.segments.front().told = true; // once, or everybody who waits for news would never rest
            changed();
        }
        if (s.state == PtpState::Connecting) {
            if (now >= s.opened_at + give_up_time(s)) {
                s.refused = true;
                close_connection(s);
            } else if (now >= s.sent_at + std::max<uint64_t>(s.send_interval, 10'000)) {
                send_open(s);
            }
        } else if (s.state == PtpState::Connected) {
            if (s.closes_at != 0 && now >= s.closes_at) {
                close_connection(s);
            } else if (!s.out.empty()) {
                // A peer that is there but busy gets all the time it needs.
                if (too_old(s, now) && !is_peer(s.peer) && s.peer != local_mac()) {
                    close_connection(s);
                } else if (now >= std::max(s.progress_at, s.sent_at) + kSendAgain) {
                    s.sent_position = s.out_position;
                    if (s.sent_position == s.send_limit) { // asks whether there is room now
                        s.sent_at = now;
                        send(Channel::Ptp, s.peer, ptp_message(s, PtpMessage::Data).number(s.sent_position));
                    } else {
                        send_data(s);
                    }
                }
            } else if (s.goodbye && now >= s.sent_at + kSendAgain) {
                send_close(s);
            }
        }
    }
    std::erase_if(g_sockets.ptp, [&](const auto& s) {
        return s->goodbye && (s->state != PtpState::Connected || now >= s->opened_at + kLongestGoodbye);
    });
}

void register_sockets(nid::NidRegistry& reg) {
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocInit", &sceNetAdhocInit, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocTerm", &sceNetAdhocTerm, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPdpCreate", &sceNetAdhocPdpCreate, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPdpDelete", &sceNetAdhocPdpDelete, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPdpSend", &sceNetAdhocPdpSend, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPdpRecv", &sceNetAdhocPdpRecv, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGetPdpStat", &sceNetAdhocGetPdpStat, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpOpen", &sceNetAdhocPtpOpen, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpConnect", &sceNetAdhocPtpConnect, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpListen", &sceNetAdhocPtpListen, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpAccept", &sceNetAdhocPtpAccept, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpSend", &sceNetAdhocPtpSend, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpRecv", &sceNetAdhocPtpRecv, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpFlush", &sceNetAdhocPtpFlush, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPtpClose", &sceNetAdhocPtpClose, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGetPtpStat", &sceNetAdhocGetPtpStat, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocSetSocketAlert", &sceNetAdhocSetSocketAlert, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGetSocketAlert", &sceNetAdhocGetSocketAlert, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocPollSocket", &sceNetAdhocPollSocket, true);
}

} // namespace anypsp::prx::adhoc
