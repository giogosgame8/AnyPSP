#include "libs/prx/sceNetInet/inet_stack.hpp"
#include "runtime/host_internet.hpp"

#include <algorithm>
#include <utility>

namespace anypsp::prx::inet {
namespace {

constexpr int32_t kLastNumber = 255;
constexpr uint32_t kLargestBuffer = 233016;
constexpr uint16_t kFirstFreePort = 49152;
constexpr uint32_t kLargestPiece = 8192;
constexpr uint32_t kTick = 10'000; // timeouts are kept in units of 10 ms
constexpr uint32_t kFlagOptions =
    kDebug | kReuseAddress | kKeepAlive | kDontRoute | kBroadcast | kOutOfBandInline | kReusePort;
constexpr int32_t kTimeToLive = 4, kNoDelay = 1;

// Measured from a call that sends to the end of one that waits: 0.23 ms, more for longer messages.
constexpr uint64_t kTravelTime = 230;
constexpr uint64_t kGiveUpConnecting = 75'000'000; // BSD's
constexpr uint64_t kLookOutside = 1'000; // the computer's sockets do not wake anybody

} // namespace

std::optional<uint32_t> parse_address(const char* text) {
    uint32_t parts[4]{};
    uint32_t count = 0;
    for (const char* c = text;;) {
        if (*c < '0' || *c > '9' || count == 4) return std::nullopt;
        uint32_t base = 10, value = 0;
        if (*c == '0') {
            base = 8;
            if (*++c == 'x' || *c == 'X') base = 16, ++c;
        }
        for (;; ++c) {
            uint32_t digit = 16;
            if (*c >= '0' && *c <= '9') digit = static_cast<uint32_t>(*c - '0');
            else if (*c >= 'a' && *c <= 'f') digit = static_cast<uint32_t>(*c - 'a') + 10u;
            else if (*c >= 'A' && *c <= 'F') digit = static_cast<uint32_t>(*c - 'A') + 10u;
            if (digit >= base) break;
            value = value * base + digit;
        }
        parts[count++] = value;
        if (*c == '.') { ++c; continue; }
        if (*c != '\0' && *c != ' ' && !(*c >= '\t' && *c <= '\r')) return std::nullopt;
        break;
    }
    uint32_t address = 0;
    for (uint32_t i = 0; i + 1 < count; ++i) {
        if (parts[i] > 0xffu) return std::nullopt;
        address |= parts[i] << (24u - 8u * i);
    }
    const uint32_t last = parts[count - 1];
    if (count > 1 && last > (0xffffffffu >> (8u * (count - 1)))) return std::nullopt;
    return address | last;
}

std::optional<uint32_t> parse_dotted_address(const char* text) {
    uint32_t address = 0;
    for (uint32_t i = 0; i < 4u; ++i) {
        if (i != 0 && *text++ != '.') return std::nullopt;
        if (*text < '0' || *text > '9') return std::nullopt;
        uint32_t value = 0;
        const bool zero = *text == '0';
        for (uint32_t digits = 0; *text >= '0' && *text <= '9'; ++text, ++digits) {
            if (zero && digits != 0) return std::nullopt;
            value = value * 10u + static_cast<uint32_t>(*text - '0');
            if (value > 0xffu) return std::nullopt;
        }
        address = address << 8u | value;
    }
    if (*text != '\0' && *text != ' ') return std::nullopt;
    return address;
}

Stack::Stack() = default;
Stack::~Stack() = default;

Stack::Pointer Stack::find(int32_t number) const {
    if (number <= 0) return nullptr;
    for (const Pointer& s : m_sockets)
        if (s->number == number) return s;
    return nullptr;
}

int32_t Stack::open(int32_t domain, int32_t type, int32_t protocol) {
    if (domain != 2) return -kBadProtocol;
    const auto kind = static_cast<Type>(type);
    switch (kind) {
    case Type::Stream:
    case Type::Packets:
        if (protocol != 0 && protocol != 6) return -kBadProtocol;
        break;
    case Type::Datagram:
        if (protocol != 0 && protocol != 17) return -kBadProtocol;
        break;
    case Type::Raw:
    case Type::Unknown6: break;
    default: return -kBadProtocol;
    }
    // Numbers are not used again before all others have had their turn.
    int32_t number = m_last_number;
    for (int32_t i = 0;; ++i) {
        if (i == kLastNumber) return -kTooManySockets;
        number = number % kLastNumber + 1;
        if (!find(number)) break;
    }
    m_last_number = number;
    auto socket = std::make_shared<Socket>();
    socket->number = number;
    socket->type = kind;
    socket->send_size = connects(kind) ? 16384u : 9216u;
    socket->receive_size = connects(kind) ? 16384u : 41600u;
    m_sockets.push_back(std::move(socket));
    return number;
}

void Stack::forget_closed() {
    std::erase_if(m_sockets, [](const Pointer& s) {
        return s->closed && (s->state != State::Connected || (s->out.empty() && s->end_sent));
    });
}

int32_t Stack::close(int32_t number, bool reset) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    s->number = 0;
    s->closed = true;
    m_changed = true;
    if (s->state == State::Listening) {
        for (const Pointer& child : m_sockets) { // nobody can accept these any more
            if (child->number != 0 || child->closed || child->accepting.lock() != s) continue;
            child->closed = true;
            send_reset(child, child->other);
            child->state = State::Closed;
        }
        s->waiting.clear();
        s->state = State::Closed;
    } else if (s->state == State::Connected) {
        s->in.clear();
        s->in_bytes = 0;
        if (reset || ((s->options & kLinger) != 0 && s->linger == 0)) {
            if (s->host) s->host->reset_on_close();
            else send_reset(s, s->other);
            s->state = State::Closed;
        } else {
            s->can_send = s->can_receive = false;
            s->end_wanted = true;
            transmit(s);
        }
    }
    forget_closed();
    return 0;
}

/// BSD's rules: without an option that allows sharing, "any address" and a certain one collide.
bool Stack::port_taken(const Socket& socket, Address address, bool wildcard, uint32_t reuse) const {
    const Socket* match = nullptr;
    uint32_t best = 3;
    for (auto it = m_sockets.rbegin(); it != m_sockets.rend(); ++it) {
        const Socket& s = **it;
        if (&s == &socket || s.closed || !s.has_block || s.type != socket.type || s.local.port != address.port) continue;
        uint32_t different = s.peer.port != 0 ? 1u : 0u;
        if (s.local.ip != address.ip) {
            if (s.local.ip != 0 && address.ip != 0) continue;
            ++different;
        }
        if (different != 0 && !wildcard) continue;
        if (different < best) best = different, match = &s;
    }
    return match && (match->options & reuse) == 0;
}

uint16_t Stack::free_port(const Socket& socket) {
    for (uint32_t i = 0; i < 0x4000u; ++i) {
        m_last_port = m_last_port < kFirstFreePort || m_last_port == 0xffff ? kFirstFreePort
                                                                            : static_cast<uint16_t>(m_last_port + 1);
        if (!port_taken(socket, {0, m_last_port}, true, 0)) break;
    }
    return m_last_port;
}

/// Replaces "any address" by the one it means.
Stack::Way Stack::way(Address& to) const {
    if (to.ip == 0) to.ip = kLoopback;
    if (to.ip >> 24u == 127u) return Way::Inside;
    if (m_own_ip == 0) return Way::None;
    return to.ip == m_own_ip ? Way::Inside : Way::Outside;
}

int32_t Stack::bind(int32_t number, uint8_t family, Address address) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (!s->has_block || s->local.port != 0 || s->local.ip != 0) return -kInvalid;
    if (family != 2) return -kNotAvailable;
    if (address.ip != 0 && address.ip != kLoopback && (m_own_ip == 0 || address.ip != m_own_ip)) return -kNotAvailable;
    if (address.port == 0) {
        address.port = free_port(*s);
    } else {
        const bool wildcard = (s->options & (kReuseAddress | kReusePort)) == 0;
        if (port_taken(*s, address, wildcard, s->options & kReusePort)) return -kInUse;
    }
    s->local = address;
    return 0;
}

int32_t Stack::listen(int32_t number, int32_t backlog) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (!connects(s->type)) return -kNotSupported;
    if (!s->has_block) return -kInvalid;
    if (s->state == State::Connected || s->state == State::Connecting) return 0; // the recording shows no more than that
    if (s->local.port == 0) s->local.port = free_port(*s);
    s->state = State::Listening;
    s->backlog = static_cast<uint32_t>(std::clamp(backlog, 0, 128));
    return 0;
}

int32_t Stack::accept(int32_t number, Address* from) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (!connects(s->type)) return -kNotSupported;
    if (s->state != State::Listening) return -kInvalid;
    if (s->waiting.empty()) return -kWouldBlock;
    const int32_t accepted = open(2, static_cast<int32_t>(s->type), 0);
    if (accepted < 0) return accepted;
    m_sockets.pop_back(); // only its number was needed
    const Pointer child = s->waiting.front();
    s->waiting.pop_front();
    child->number = accepted;
    if (from) *from = child->peer;
    return accepted;
}

int32_t Stack::connect(int32_t number, uint8_t family, Address address) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (s->state == State::Listening) return -kNotSupported;
    if (connects(s->type)) {
        if (s->state != State::Closed) return -kConnected;
        if (!s->has_block) return -kInvalid;
    } else if (s->state == State::Connected) {
        s->state = State::Closed;
        s->peer = {};
        s->local.ip = 0;
    }
    if (family != 2) return -kBadFamily;
    if (address.port == 0) return -kNotAvailable;
    const Way route = way(address);
    if (route == Way::None) return -kUnreachable;
    if (route == Way::Outside && connects(s->type)) {
        // The other side has to see a usual connection.
        if (s->type != Type::Stream) return -kUnreachable;
        s->host = HostSocket::connect(host_ip(address.ip), address.port, own_host_ip());
        if (!s->host) return -kUnreachable;
        if (s->local.port == 0) s->local.port = s->host->port();
    }
    s->peer = address;
    if (s->local.ip == 0) s->local.ip = address.ip >> 24u == 127u ? kLoopback : m_own_ip;
    if (s->local.port == 0) s->local.port = free_port(*s);
    m_changed = true;
    if (!connects(s->type)) {
        s->state = State::Connected;
        return 0;
    }
    s->state = State::Connecting;
    s->give_up_at = m_now + kGiveUpConnecting;
    if (s->host) return -kInProgress;
    Packet packet;
    packet.kind = Kind::Open;
    packet.from = s;
    packet.from_address = s->local;
    packet.to_address = address;
    post(std::move(packet));
    return -kInProgress;
}

int32_t Stack::connect_result(int32_t number) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (s->state == State::Connecting) return -kWouldBlock;
    return -std::exchange(s->error, 0);
}

int32_t Stack::shutdown(int32_t number, int32_t how) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (how < 0 || how > 2) return -kInvalid;
    m_changed = true;
    if (how != 1) {
        s->can_receive = false;
        s->in.clear();
        s->in_bytes = 0;
        consumed(*s);
    }
    if (how == 0) return 0;
    if (!s->has_block) return -kInvalid;
    s->can_send = false;
    if (!connects(s->type)) return 0;
    if (s->state == State::Connected) {
        s->end_wanted = true;
        transmit(s);
    } else {
        s->state = State::Closed;
        s->has_block = false;
    }
    return 0;
}

int32_t Stack::send(int32_t number, std::span<const uint8_t> data, const Address* to) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (!s->can_send) return -kBrokenPipe;
    if (s->error != 0) return -std::exchange(s->error, 0);
    const auto size = static_cast<uint32_t>(data.size());
    if (!connects(s->type)) {
        if (s->state != State::Connected && !to) return -kNoDestination;
        if (size > s->send_size) return -kTooLong;
        if (s->state == State::Connected && to) return -kConnected;
        Address address = to ? *to : s->peer;
        if (address.port == 0 && s->type == Type::Datagram) return -kNotAvailable;
        const Way route = way(address);
        if (route == Way::None) return -kUnreachable;
        if (s->local.port == 0) s->local.port = free_port(*s);
        if (s->type != Type::Datagram) return static_cast<int32_t>(size); // nobody here listens to other protocols
        if (route == Way::Outside) {
            if (address.ip == 0xffffffffu && (s->options & kBroadcast) == 0) return -kNotAllowed;
            return send_outside(*s, address, data) ? static_cast<int32_t>(size) : -kUnreachable;
        }
        Packet packet;
        packet.from = s;
        packet.from_address = {s->local.ip != 0 ? s->local.ip : address.ip, s->local.port};
        packet.to_address = address;
        packet.data.assign(data.begin(), data.end());
        post(std::move(packet));
        return static_cast<int32_t>(size);
    }
    if (s->state != State::Connected) return -kNotConnected;
    if (size == 0) return 0;
    const uint32_t space = s->send_size - std::min(s->send_size, s->out_bytes);
    uint32_t taken = size;
    if (s->type == Type::Packets) {
        if (size > s->send_size) return -kTooLong;
        if (space < size) return -kWouldBlock;
        s->out.emplace_back(data.begin(), data.end());
    } else {
        if (space < size && space < s->send_low) return -kWouldBlock;
        taken = std::min(space, size);
        for (uint32_t at = 0; at < taken;) {
            const uint32_t part = std::min(taken - at, kLargestPiece);
            s->out.emplace_back(data.begin() + at, data.begin() + at + part);
            at += part;
        }
    }
    s->out_bytes += taken;
    transmit(s);
    return static_cast<int32_t>(taken);
}

/// Sends what the peer has room for, and then the end of the connection if it is wanted.
void Stack::transmit(const Pointer& s) {
    if (s->state != State::Connected) return;
    if (s->host) return run_connection_outside(*s);
    const Pointer peer = s->other.lock();
    while (s->travelling < s->out.size()) {
        auto piece = s->out.begin() + s->travelling;
        if (peer && !peer->closed && peer->can_receive) {
            const uint32_t used = peer->in_bytes + s->travelling_bytes;
            const uint32_t room = peer->receive_size - std::min(peer->receive_size, used);
            const auto size = static_cast<uint32_t>(piece->size());
            if (size > room && used != 0) {
                // No crumbs: they would only make work.
                if (s->type != Type::Stream || room < std::max(1u, peer->receive_size / 4u)) return;
            }
            if (size > room && s->type == Type::Stream) {
                if (room == 0) return;
                std::vector<uint8_t> rest(piece->begin() + room, piece->end());
                piece->resize(room);
                piece = std::prev(s->out.insert(std::next(piece), std::move(rest)));
            }
        }
        Packet packet;
        packet.kind = Kind::Data;
        packet.from = s;
        packet.to = s->other;
        packet.data = *piece;
        ++s->travelling;
        s->travelling_bytes += static_cast<uint32_t>(packet.data.size());
        post(std::move(packet));
    }
    if (s->end_wanted && !s->end_sent) send_end(s);
}

void Stack::send_end(const Pointer& s) {
    s->end_sent = true;
    Packet packet;
    packet.kind = Kind::End;
    packet.from = s;
    packet.to = s->other;
    post(std::move(packet));
}

void Stack::send_reset(const Pointer& from, const std::weak_ptr<Socket>& to) {
    Packet packet;
    packet.kind = Kind::Reset;
    packet.from = from;
    packet.to = to;
    post(std::move(packet));
}

/// Data was taken out of the buffer, so the peer may go on.
void Stack::consumed(Socket& socket) {
    if (const Pointer peer = socket.other.lock()) transmit(peer);
    if (socket.host && connects(socket.type)) run_connection_outside(socket);
}

int32_t Stack::receive(int32_t number, uint32_t size, uint32_t flags, Received& result) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    const bool peek = (flags & kPeek) != 0;
    const bool stream = s->type == Type::Stream;
    uint32_t wanted = 1;
    if (stream) {
        wanted = std::min(size, s->receive_low);
        if ((flags & kWaitAll) != 0) wanted = std::min(size, s->receive_size);
    }
    if (s->in.empty() || (stream && s->in_bytes < wanted)) {
        if (s->in.empty() && s->error != 0) return peek ? -s->error : -std::exchange(s->error, 0);
        if (s->can_receive && s->error == 0) {
            if (connects(s->type) && s->state != State::Connected && s->state != State::Connecting) return -kNotConnected;
            if (size == 0 && connects(s->type)) return 0;
            return -kWouldBlock;
        }
        if (s->in.empty()) return 0;
    }
    if (!connects(s->type)) {
        Socket::Piece& first = s->in.front();
        const size_t taken = std::min<size_t>(size, first.data.size());
        result.data.assign(first.data.begin(), first.data.begin() + static_cast<std::ptrdiff_t>(taken));
        result.from = first.from;
        result.truncated = taken < first.data.size();
        if (!peek) {
            s->in_bytes -= static_cast<uint32_t>(first.data.size());
            s->in.pop_front();
        }
        return static_cast<int32_t>(taken);
    }
    for (size_t i = 0; i < s->in.size() && result.data.size() < size;) {
        Socket::Piece& piece = s->in[i];
        const size_t taken = std::min(size - result.data.size(), piece.data.size() - piece.read);
        const auto from = piece.data.begin() + static_cast<std::ptrdiff_t>(piece.read);
        result.data.insert(result.data.end(), from, from + static_cast<std::ptrdiff_t>(taken));
        if (peek) {
            ++i;
        } else {
            piece.read += taken;
            s->in_bytes -= static_cast<uint32_t>(taken);
            if (piece.read == piece.data.size()) s->in.pop_front();
        }
        if (!stream) break; // one message at a time; the rest of it stays
    }
    if (!peek) consumed(*s);
    return static_cast<int32_t>(result.data.size());
}

int32_t Stack::local_address(int32_t number, Address& address) const {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (!s->has_block) return -kInvalid;
    address = s->local;
    return 0;
}

int32_t Stack::peer_address(int32_t number, Address& address) const {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (s->state != State::Connected) return -kNotConnected;
    address = s->peer;
    return 0;
}

int32_t Stack::get_option(int32_t number, int32_t level, int32_t name, std::vector<uint32_t>& value) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (level == kLevelIp) {
        if (name != kTimeToLive) return -kBadOption;
        value = {s->time_to_live};
        return 0;
    }
    if (level == kLevelTcp) {
        if (!connects(s->type) || !s->has_block) return -kInvalid;
        if (name != kNoDelay) return -kBadOption;
        value = {s->no_delay ? 4u : 0u};
        return 0;
    }
    if (level != kLevelSocket) return -kInvalid;
    switch (name) {
    case kLinger: value = {s->options & kLinger, s->linger}; break;
    case kSendBuffer: value = {s->send_size}; break;
    case kReceiveBuffer: value = {s->receive_size}; break;
    case kSendLow: value = {s->send_low}; break;
    case kReceiveLow: value = {s->receive_low}; break;
    case kSendTimeout: value = {s->send_ticks}; break;
    case kReceiveTimeout: value = {s->receive_ticks}; break;
    case kSocketType: value = {static_cast<uint32_t>(s->type)}; break;
    case kNonBlocking: value = {s->non_blocking ? 0x80u : 0u}; break;
    case kSocketError: {
        const int32_t error = std::exchange(s->error, 0);
        value = {error != 0 ? 0x80010000u | static_cast<uint32_t>(error) : 0u};
        break;
    }
    default: {
        const auto flag = static_cast<uint32_t>(name);
        if (flag == 0 || (flag & (flag - 1u)) != 0 || (flag & kFlagOptions) == 0) return -kBadOption;
        value = {s->options & flag};
    }
    }
    return 0;
}

int32_t Stack::set_option(int32_t number, int32_t level, int32_t name, std::span<const uint32_t> value) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    if (level == kLevelIp) {
        if (name != kTimeToLive) return -kBadOption;
        if (value.empty()) return -kInvalid;
        s->time_to_live = value[0] & 0xffu;
        return 0;
    }
    if (level == kLevelTcp) {
        if (!connects(s->type) || !s->has_block) return -kInvalid;
        if (name != kNoDelay) return -kBadOption;
        if (value.empty()) return -kInvalid;
        s->no_delay = value[0] != 0;
        return 0;
    }
    if (level != kLevelSocket) return -kInvalid;
    const auto flag = static_cast<uint32_t>(name);
    const bool is_flag = flag != 0 && (flag & (flag - 1u)) == 0 && (flag & kFlagOptions) != 0;
    if (!is_flag && name != kLinger && (name < kSendBuffer || name > kReceiveTimeout) && name != kNonBlocking) return -kBadOption;
    if (value.size() < (name == kLinger ? 2u : 1u)) return -kInvalid;
    const uint32_t first = value[0];
    switch (name) {
    case kLinger:
        s->options = first != 0 ? s->options | kLinger : s->options & ~static_cast<uint32_t>(kLinger);
        s->linger = value[1];
        break;
    case kSendBuffer:
    case kReceiveBuffer:
        if (static_cast<int32_t>(first) <= 0) return -kInvalid;
        if (first > kLargestBuffer) return -kNoBuffers;
        (name == kSendBuffer ? s->send_size : s->receive_size) = first;
        s->send_low = std::min(s->send_low, s->send_size);
        s->receive_low = std::min(s->receive_low, s->receive_size);
        m_changed = true;
        break;
    case kSendLow: s->send_low = std::clamp(first, 1u, s->send_size); break;
    case kReceiveLow: s->receive_low = std::clamp(first, 1u, s->receive_size); break;
    case kSendTimeout: s->send_ticks = first / kTick; break;
    case kReceiveTimeout: s->receive_ticks = first / kTick; break;
    case kNonBlocking: s->non_blocking = first != 0; break;
    default: s->options = first != 0 ? s->options | flag : s->options & ~flag; break;
    }
    return 0;
}

bool Stack::readable(int32_t number) const {
    const Pointer s = find(number);
    if (!s) return false;
    if (s->error != 0 || !s->can_receive || !s->waiting.empty()) return true;
    return s->type == Type::Stream ? s->in_bytes >= s->receive_low : !s->in.empty();
}

bool Stack::writable(int32_t number) const {
    const Pointer s = find(number);
    if (!s) return false;
    if (s->error != 0 || !s->can_send) return true;
    if (!connects(s->type)) return true;
    return s->state == State::Connected && s->send_size >= s->out_bytes + s->send_low;
}

bool Stack::non_blocking(int32_t number) const {
    const Pointer s = find(number);
    return s && s->non_blocking;
}
bool Stack::keeps_messages(int32_t number) const {
    const Pointer s = find(number);
    return s && s->type != Type::Stream;
}
uint32_t Stack::send_timeout(int32_t number) const {
    const Pointer s = find(number);
    return s ? s->send_ticks * kTick : 0u;
}
uint32_t Stack::receive_timeout(int32_t number) const {
    const Pointer s = find(number);
    return s ? s->receive_ticks * kTick : 0u;
}
uint32_t Stack::send_buffer(int32_t number) const {
    const Pointer s = find(number);
    return s ? s->send_size : 0u;
}

int32_t Stack::abort(int32_t number) {
    const Pointer s = find(number);
    if (!s) return -kBadDescriptor;
    ++s->aborts;
    m_changed = true;
    return 0;
}
uint32_t Stack::aborts(int32_t number) const {
    const Pointer s = find(number);
    return s ? s->aborts : 0u;
}

std::vector<Stack::Status> Stack::statuses(Type type) const {
    std::vector<Status> result;
    for (auto it = m_sockets.rbegin(); it != m_sockets.rend(); ++it) {
        const Socket& s = **it;
        if (s.type != type || s.closed || !s.has_block) continue;
        uint32_t state = 0; // as BSD numbers them
        switch (s.state) {
        case State::Closed: break;
        case State::Listening: state = 1; break;
        case State::Connecting: state = 2; break;
        case State::Connected: state = s.end_received ? (s.end_sent ? 8u : 5u) : (s.end_sent ? 9u : 4u); break;
        }
        result.push_back({s.out_bytes, s.in_bytes, s.local, s.peer, connects(type) ? state : 0u});
    }
    return result;
}

void Stack::post(Packet packet) {
    packet.due = m_now + kTravelTime + packet.data.size() / 14u;
    if (!m_packets.empty()) packet.due = std::max(packet.due, m_packets.back().due);
    m_packets.push_back(std::move(packet));
    m_changed = true;
}

void Stack::run(uint64_t now) {
    // An answer leaves when its question arrives, even if nobody looks before much later.
    while (!m_packets.empty() && m_packets.front().due <= now) {
        Packet packet = std::move(m_packets.front());
        m_packets.pop_front();
        m_now = std::max(m_now, packet.due);
        deliver(packet);
        m_changed = true;
    }
    m_now = std::max(m_now, now);
    for (size_t i = 0; m_own_ip != 0 && i < m_sockets.size(); ++i) run_outside(Pointer(m_sockets[i])); // it can add some
    for (const Pointer& s : m_sockets) {
        if (s->state == State::Connecting && m_now >= s->give_up_at) {
            disconnected(*s, kTimedOut);
            m_changed = true;
        }
    }
    forget_closed();
}

uint64_t Stack::next_event() const {
    uint64_t next = m_packets.empty() ? UINT64_MAX : m_packets.front().due;
    for (const Pointer& s : m_sockets) {
        if (s->state == State::Connecting) next = std::min(next, s->give_up_at);
        if (s->host) next = std::min(next, m_now + kLookOutside);
    }
    return next;
}

bool Stack::take_changed() { return std::exchange(m_changed, false); }

void Stack::clear() {
    m_sockets.clear();
    m_packets.clear();
    m_changed = true;
}

void Stack::disconnected(Socket& s, int32_t error) {
    s.state = State::Closed;
    s.has_block = false;
    s.can_send = s.can_receive = false;
    s.error = error;
    s.out.clear();
    s.out_bytes = s.travelling = s.travelling_bytes = 0;
    s.host.reset();
}

void Stack::set_outside(uint32_t own_ip, bool here) {
    m_own_ip = own_ip;
    m_here = here;
    if (own_ip != 0) return;
    for (const Pointer& s : m_sockets) {
        if (s->host && connects(s->type) && s->state != State::Listening && s->state != State::Closed) disconnected(*s, kReset);
        s->host.reset();
        s->host_failed = false;
    }
    m_changed = true;
}

/// The computer's port has the same number if it is free, so that others can find it.
void Stack::open_host(Socket& s) {
    if (s.host || s.host_failed || s.closed) return;
    if (s.type == Type::Datagram) {
        s.host = HostSocket::datagrams(own_host_ip(), s.local.port);
        if (!s.host) s.host = HostSocket::datagrams(own_host_ip(), 0);
    } else {
        s.host = HostSocket::listener(own_host_ip(), s.local.port);
    }
    s.host_failed = !s.host;
}

bool Stack::send_outside(Socket& s, const Address& to, std::span<const uint8_t> data) {
    open_host(s);
    if (!s.host) return false;
    const bool to_all = to.ip == 0xffffffffu || to.ip == (m_own_ip | 0xffu);
    if (!m_here || !to_all) return s.host->send_to(host_ip(to.ip), to.port, data) != HostSocket::Status::Unreachable;
    for (uint32_t n = kFirstHere; n <= kLastHere; ++n) s.host->send_to(kLoopbackNetwork | n, to.port, data);
    return true;
}

void Stack::run_outside(const Pointer& socket) {
    Socket& s = *socket;
    const bool listens = s.type == Type::Stream && s.state == State::Listening;
    if ((s.type == Type::Datagram && s.local.port != 0) || listens) {
        if (s.local.ip != kLoopback) open_host(s);
    }
    if (!s.host) return;
    if (s.type == Type::Datagram) {
        for (;;) {
            Address from;
            std::vector<uint8_t> data;
            const auto status = s.host->receive_from(from.ip, from.port, data);
            if (status == HostSocket::Status::Refused && s.state == State::Connected) s.error = kRefused, m_changed = true;
            if (status != HostSocket::Status::Ok) break;
            const auto size = static_cast<uint32_t>(data.size());
            from.ip = guest_ip(from.ip);
            if (s.state == State::Connected && from != s.peer) continue;
            if (!s.can_receive || s.in_bytes + size + 16u > s.receive_size) continue;
            s.in_bytes += size;
            s.in.push_back({std::move(data), 0, from});
            m_changed = true;
        }
    } else if (listens) {
        while (s.waiting.size() <= size_t{s.backlog} * 3u / 2u) {
            Address peer;
            std::shared_ptr<HostSocket> host = s.host->accept(peer.ip, peer.port);
            if (!host) break;
            peer.ip = guest_ip(peer.ip);
            const Pointer child = make_child(socket, {m_own_ip, s.local.port}, peer);
            child->host = std::move(host);
            enter_queue(child);
            m_changed = true;
        }
    } else if (s.state == State::Connecting) {
        const auto status = s.host->connected();
        if (status == HostSocket::Status::Wait) return;
        m_changed = true;
        if (status == HostSocket::Status::Ok) s.state = State::Connected;
        else if (status == HostSocket::Status::Refused) disconnected(s, kRefused);
        else if (status == HostSocket::Status::TimedOut) disconnected(s, kTimedOut);
        else disconnected(s, kUnreachable);
    } else if (s.state == State::Connected) {
        run_connection_outside(s);
    }
}

/// Gives the computer's connection what the program has sent and takes what has come.
void Stack::run_connection_outside(Socket& s) {
    using Status = HostSocket::Status;
    if (s.state != State::Connected || !s.host) return;
    while (!s.out.empty()) {
        std::vector<uint8_t>& piece = s.out.front();
        size_t sent = 0;
        const Status status = s.host->send(piece, sent);
        if (status == Status::Wait) break;
        m_changed = true;
        if (status != Status::Ok) { disconnected(s, kReset); return; }
        s.out_bytes -= static_cast<uint32_t>(sent);
        if (sent == piece.size()) s.out.pop_front();
        else piece.erase(piece.begin(), piece.begin() + static_cast<std::ptrdiff_t>(sent));
    }
    if (s.end_wanted && !s.end_sent && s.out.empty()) {
        s.host->finish();
        s.end_sent = true;
    }
    while (!s.closed && !s.end_received && s.in_bytes < s.receive_size) {
        std::vector<uint8_t> data;
        const Status status = s.host->receive(s.receive_size - s.in_bytes, data);
        if (status == Status::Wait) return;
        m_changed = true;
        if (status != Status::Ok) { disconnected(s, status == Status::TimedOut ? kTimedOut : kReset); return; }
        if (data.empty()) {
            s.end_received = true;
            s.can_receive = false;
        } else if (s.can_receive) {
            s.in_bytes += static_cast<uint32_t>(data.size());
            s.in.push_back({std::move(data), 0, {}});
        }
    }
}

void Stack::deliver(Packet& packet) {
    if (packet.kind == Kind::Datagram) return deliver_datagram(packet);
    if (packet.kind == Kind::Open) return deliver_open(packet);
    const Pointer from = packet.from.lock(), to = packet.to.lock();
    const bool there = to && to->state != State::Closed && (!to->closed || packet.kind != Kind::Data);
    switch (packet.kind) {
    case Kind::Opened:
        if (!there || to->state != State::Connecting) {
            if (from) send_reset(nullptr, from);
            break;
        }
        to->state = State::Connected;
        to->other = from;
        break;
    case Kind::Data:
        if (from && from->travelling != 0) {
            const auto size = static_cast<uint32_t>(from->out.front().size());
            from->out.pop_front();
            from->out_bytes -= size;
            from->travelling_bytes -= size;
            --from->travelling;
        }
        if (!there) {
            if (from) send_reset(nullptr, from);
            break;
        }
        enter_queue(to);
        if (to->can_receive) {
            to->in_bytes += static_cast<uint32_t>(packet.data.size());
            to->in.push_back({std::move(packet.data), 0, {}});
        }
        break;
    case Kind::End:
        if (!there) break;
        enter_queue(to);
        to->can_receive = false;
        to->end_received = true;
        break;
    case Kind::Reset:
        if (!to || to->state == State::Closed) break;
        disconnected(*to, to->state == State::Connecting ? kRefused : kReset);
        if (const Pointer listener = to->accepting.lock(); listener && to->number == 0) {
            to->closed = true; // before anybody accepted it
            std::erase(listener->waiting, to);
        }
        break;
    default: break;
    }
}

void Stack::deliver_datagram(Packet& packet) {
    // A connected socket comes first, then one with this address, then one with any address.
    Socket* best = nullptr;
    int best_rank = 0;
    for (auto it = m_sockets.rbegin(); it != m_sockets.rend(); ++it) {
        Socket& s = **it;
        if (s.type != Type::Datagram || s.closed || s.local.port != packet.to_address.port) continue;
        if (s.local.ip != 0 && s.local.ip != packet.to_address.ip) continue;
        if (s.state == State::Connected && s.peer != packet.from_address) continue;
        const int rank = 1 + (s.local.ip != 0 ? 1 : 0) + (s.state == State::Connected ? 2 : 0);
        if (rank > best_rank) best = &s, best_rank = rank;
    }
    if (best) {
        const auto size = static_cast<uint32_t>(packet.data.size());
        if (!best->can_receive || best->in_bytes + size + 16u > best->receive_size) return;
        best->in_bytes += size;
        best->in.push_back({std::move(packet.data), 0, packet.from_address});
    } else if (const Pointer from = packet.from.lock(); from && from->state == State::Connected) {
        from->error = kRefused; // nobody else is told
    }
}

void Stack::deliver_open(Packet& packet) {
    const Pointer from = packet.from.lock();
    if (!from || from->state != State::Connecting) return;
    Pointer listener;
    bool other_type = false;
    for (const Pointer& s : m_sockets) {
        if (s->state != State::Listening || s->local.port != packet.to_address.port) continue;
        if (s->local.ip != 0 && s->local.ip != packet.to_address.ip) continue;
        if (s->type != from->type) { other_type = true; continue; }
        if (!listener || s->local.ip != 0) listener = s;
    }
    if (!listener) {
        if (!other_type) send_reset(nullptr, from); // else nobody ever answers
        return;
    }
    const Pointer child = make_child(listener, packet.to_address, packet.from_address);
    child->other = from;
    enter_queue(child);
    Packet answer;
    answer.kind = Kind::Opened;
    answer.from = child;
    answer.to = from;
    post(std::move(answer));
}

/// A connection that nobody has accepted yet.
Stack::Pointer Stack::make_child(const Pointer& listener, Address local, Address peer) {
    auto child = std::make_shared<Socket>();
    child->type = listener->type;
    child->state = State::Connected;
    child->local = local;
    child->peer = peer;
    child->options = listener->options;
    child->linger = listener->linger;
    child->non_blocking = listener->non_blocking; // so it is in BSD; not seen in a recording
    child->no_delay = listener->no_delay;
    child->send_size = listener->send_size;
    child->receive_size = listener->receive_size;
    child->send_low = listener->send_low;
    child->receive_low = listener->receive_low;
    child->send_ticks = listener->send_ticks;
    child->receive_ticks = listener->receive_ticks;
    child->accepting = listener;
    m_sockets.push_back(child);
    return child;
}

/// A listener keeps three connections for each two of its backlog, and one more. The peer of any
/// other is connected all the same, and the next thing that it sends tries again.
void Stack::enter_queue(const Pointer& child) {
    const Pointer listener = child->accepting.lock();
    if (!listener || listener->state != State::Listening || child->queued) return;
    if (listener->waiting.size() > size_t{listener->backlog} * 3u / 2u) return;
    child->queued = true;
    listener->waiting.push_back(child);
}

} // namespace anypsp::prx::inet
