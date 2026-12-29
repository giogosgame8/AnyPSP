#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace anypsp {
class HostSocket;
}

// The internet sockets of sceNetInet inside one console: descriptors, UDP and TCP over the loopback
// address. What the calls return follows the recordings of pspautotests' net/inet tests. They fit
// the BSD network code from around 2000, so its published rules are used where a recording shows
// the result but not the reason. Nothing here knows about guest memory or threads.

namespace anypsp::prx::inet {

/// Error numbers as sceNetInetGetErrno returns them.
enum Error : int32_t {
    kInterrupted = 4,
    kBadDescriptor = 9,
    kWouldBlock = 11,
    kNotAllowed = 13,
    kBadPointer = 14,
    kInvalid = 22,
    kTooManySockets = 24,
    kNoSpace = 28,
    kBrokenPipe = 32,
    kNotSupported = 95,
    kReset = 104,
    kNoBuffers = 105,
    kBadFamily = 106,
    kBadOption = 109,
    kRefused = 111,
    kInUse = 112,
    kAborted = 113,
    kTimedOut = 116,
    kUnreachable = 118,
    kInProgress = 119,
    kNoDestination = 121,
    kTooLong = 122,
    kBadProtocol = 123,
    kNotAvailable = 125,
    kConnected = 127,
    kNotConnected = 128,
};

enum class Type : int32_t {
    Stream = 1,
    Datagram = 2,
    Raw = 3,
    Unknown6 = 6, // can be made; what it does is not known
    Packets = 10, // a connection that keeps the messages apart
};

enum Level : int32_t { kLevelIp = 0, kLevelTcp = 6, kLevelSocket = 0xffff };
enum Option : int32_t {
    kDebug = 0x1, kReuseAddress = 0x4, kKeepAlive = 0x8, kDontRoute = 0x10, kBroadcast = 0x20, kLinger = 0x80,
    kOutOfBandInline = 0x100, kReusePort = 0x200, kSendBuffer = 0x1001, kReceiveBuffer = 0x1002, kSendLow = 0x1003,
    kReceiveLow = 0x1004, kSendTimeout = 0x1005, kReceiveTimeout = 0x1006, kSocketError = 0x1007, kSocketType = 0x1008,
    kNonBlocking = 0x1009,
};
enum : uint32_t { kPeek = 0x2, kWaitAll = 0x40, kDontWait = 0x80 }; // flags of receiving

constexpr uint32_t kLoopback = 0x7f000001, kLoopbackNetwork = 0x7f000000;

/// In the computer's byte order.
struct Address {
    uint32_t ip = 0;
    uint16_t port = 0;
    bool operator==(const Address&) const = default;
};

struct Received {
    std::vector<uint8_t> data;
    std::optional<Address> from; // of datagrams
    bool truncated = false;
};

class Stack {
public:
    Stack();
    ~Stack();

    // Results are 0 or more, or an error number with a minus. Calls that a program can wait in
    // return -kWouldBlock and are made again later. `now` is in microseconds and never goes back.

    int32_t open(int32_t domain, int32_t type, int32_t protocol);
    int32_t close(int32_t number, bool reset = false);
    int32_t bind(int32_t number, uint8_t family, Address address);
    int32_t listen(int32_t number, int32_t backlog);
    int32_t accept(int32_t number, Address* from);
    /// Starts to connect: 0 when that is all, -kInProgress when the peer has yet to answer.
    int32_t connect(int32_t number, uint8_t family, Address address);
    /// Whether the connection has come about.
    int32_t connect_result(int32_t number);
    int32_t shutdown(int32_t number, int32_t how);

    /// Can take only a part of the data on a connection.
    int32_t send(int32_t number, std::span<const uint8_t> data, const Address* to);
    int32_t receive(int32_t number, uint32_t size, uint32_t flags, Received& result);

    int32_t local_address(int32_t number, Address& address) const;
    int32_t peer_address(int32_t number, Address& address) const;
    /// The value is one or two words.
    int32_t get_option(int32_t number, int32_t level, int32_t name, std::vector<uint32_t>& value);
    int32_t set_option(int32_t number, int32_t level, int32_t name, std::span<const uint32_t> value);

    bool exists(int32_t number) const { return find(number) != nullptr; }
    bool readable(int32_t number) const;
    bool writable(int32_t number) const;
    bool non_blocking(int32_t number) const;
    bool keeps_messages(int32_t number) const;
    /// In microseconds, 0 for none.
    uint32_t send_timeout(int32_t number) const;
    uint32_t receive_timeout(int32_t number) const;
    /// Longest message, or most that a connection buffers.
    uint32_t send_buffer(int32_t number) const;

    /// Makes the calls that wait for this socket end.
    int32_t abort(int32_t number);
    uint32_t aborts(int32_t number) const;

    struct Status {
        uint32_t to_send = 0, received = 0;
        Address local, peer;
        uint32_t state = 0;
    };
    /// The newest socket first.
    std::vector<Status> statuses(Type type) const;

    /// Connects the console, which has this address from now on, to the network of the computer, or
    /// with an address of 0 no longer. With `here`, that network is only this computer.
    void set_outside(uint32_t own_ip, bool here = false);

    /// Lets everything arrive that is due.
    void run(uint64_t now);
    /// When run() has something to do next, UINT64_MAX for never.
    uint64_t next_event() const;
    /// True once after something changed that a call may wait for.
    bool take_changed();
    void clear();

private:
    enum class State { Closed, Listening, Connecting, Connected };

    struct Socket {
        int32_t number = 0; // 0: not accepted yet, or closed by the program
        Type type = Type::Stream;
        State state = State::Closed;
        bool closed = false;
        bool has_block = true; // the protocol's part; TCP loses it with the connection
        bool can_send = true, can_receive = true;
        bool non_blocking = false, no_delay = false;
        uint32_t options = 0;
        int32_t error = 0;
        Address local, peer;
        uint32_t send_size = 0, receive_size = 0, send_low = 2048, receive_low = 1;
        uint32_t send_ticks = 0, receive_ticks = 0, linger = 0, time_to_live = 64;
        uint32_t aborts = 0;

        struct Piece {
            std::vector<uint8_t> data;
            size_t read = 0;
            Address from;
        };
        std::deque<Piece> in;
        uint32_t in_bytes = 0;

        // Connections
        std::weak_ptr<Socket> other;
        std::deque<std::vector<uint8_t>> out; // not confirmed yet
        uint32_t out_bytes = 0, travelling = 0; // bytes, pieces
        uint32_t travelling_bytes = 0;
        bool end_wanted = false, end_sent = false, end_received = false;
        uint64_t give_up_at = 0;

        // Listeners
        uint32_t backlog = 0;
        std::deque<std::shared_ptr<Socket>> waiting;
        std::weak_ptr<Socket> accepting; // the listener that this connection came to
        bool queued = false;             // it had room for it

        std::shared_ptr<HostSocket> host; // for what goes to other computers
        bool host_failed = false;         // there was no such port left
    };
    using Pointer = std::shared_ptr<Socket>;

    enum class Kind { Datagram, Open, Opened, Data, End, Reset };
    struct Packet {
        uint64_t due = 0;
        Kind kind = Kind::Datagram;
        std::weak_ptr<Socket> from, to;
        Address from_address, to_address;
        std::vector<uint8_t> data;
    };

    static bool connects(Type type) { return type == Type::Stream || type == Type::Packets; }

    Pointer find(int32_t number) const;
    void post(Packet packet);
    void deliver(Packet& packet);
    void deliver_datagram(Packet& packet);
    void deliver_open(Packet& packet);
    void transmit(const Pointer& socket);
    void send_end(const Pointer& socket);
    void send_reset(const Pointer& from, const std::weak_ptr<Socket>& to);
    void disconnected(Socket& socket, int32_t error);
    void enter_queue(const Pointer& socket);
    void consumed(Socket& socket);
    void forget_closed();
    bool port_taken(const Socket& socket, Address address, bool wildcard, uint32_t reuse) const;
    uint16_t free_port(const Socket& socket);
    enum class Way { Inside, Outside, None };
    Way way(Address& to) const;
    /// The computer's address for one that the program uses, and the other way round.
    uint32_t host_ip(uint32_t ip) const { return m_here ? kLoopbackNetwork | (ip & 0xffffffu) : ip; }
    uint32_t guest_ip(uint32_t ip) const { return m_here ? (m_own_ip & 0xff000000u) | (ip & 0xffffffu) : ip; }
    uint32_t own_host_ip() const { return m_here ? host_ip(m_own_ip) : 0u; }
    bool send_outside(Socket& socket, const Address& to, std::span<const uint8_t> data);
    void open_host(Socket& socket);
    void run_outside(const Pointer& socket);
    void run_connection_outside(Socket& socket);
    Pointer make_child(const Pointer& listener, Address local, Address peer);

    std::vector<Pointer> m_sockets; // in the order in which they were made
    std::deque<Packet> m_packets;
    uint64_t m_now = 0;
    uint32_t m_own_ip = 0;
    bool m_here = false;
    int32_t m_last_number = 0;
    uint16_t m_last_port = 0;
    bool m_changed = false;
};

/// Text to address, as inet_aton does: up to four numbers, also octal and hexadecimal.
std::optional<uint32_t> parse_address(const char* text);
/// Only four decimal numbers.
std::optional<uint32_t> parse_dotted_address(const char* text);

} // namespace anypsp::prx::inet
