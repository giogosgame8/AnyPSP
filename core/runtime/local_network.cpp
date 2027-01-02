#include "runtime/local_network.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace anypsp {
namespace {

// Each datagram: "APS2", message id, part, number of parts (all 4 bytes), when it was sent (8 bytes), data.
constexpr uint8_t kMagic[4] = {'A', 'P', 'S', '2'};
constexpr size_t kHeader = 24, kPart = 8192; // some systems send no datagrams over 9 KiB
constexpr size_t kLongestMessage = size_t{1} << 20;

#ifdef _WIN32
using Socket = SOCKET;
const Socket kNoSocket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
bool start_sockets() {
    static const bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return started;
}
bool no_waiting(Socket s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
/// Another station closed its socket, which Windows reports here.
bool ignorable_error() { return WSAGetLastError() == WSAECONNRESET; }
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void close_socket(Socket s) { ::close(s); }
bool start_sockets() { return true; }
bool no_waiting(Socket s) { return fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK) == 0; }
bool ignorable_error() { return errno == ECONNREFUSED || errno == EINTR; }
#endif

sockaddr_in loopback(uint32_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

void put(uint8_t* to, uint32_t value) {
    for (uint32_t i = 0; i < 4u; ++i) to[i] = static_cast<uint8_t>(value >> (8u * i));
}
uint32_t get(const uint8_t* from) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4u; ++i) value |= uint32_t{from[i]} << (8u * i);
    return value;
}

/// Microseconds of the clock that all programs on this computer share.
uint64_t shared_clock_us() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

} // namespace

std::unique_ptr<LocalNetwork> LocalNetwork::join(uint16_t first_port) {
    if (first_port == 0 || first_port > 0xffffu - kStations || !start_sockets()) return nullptr;
    for (uint32_t station = 0; station < kStations; ++station) {
        const Socket s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == kNoSocket) return nullptr;
        const int buffer = 4 << 20;
        ::setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
#ifdef _WIN32
        // Without this another program could take the same port as well.
        const BOOL exclusive = TRUE;
        ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
        // Without this a message to a place where nobody is makes a later one to somebody else fail.
        constexpr DWORD kReportClosedPorts = 0x9800000c; // SIO_UDP_CONNRESET, which not every SDK header has
        BOOL report = FALSE;
        DWORD unused = 0;
        ::WSAIoctl(s, kReportClosedPorts, &report, sizeof(report), nullptr, 0, &unused, nullptr, nullptr);
#endif
        const sockaddr_in address = loopback(first_port + station);
        if (::bind(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || !no_waiting(s)) {
            close_socket(s);
            continue;
        }
        std::unique_ptr<LocalNetwork> network(new LocalNetwork);
        network->m_socket = static_cast<uintptr_t>(s);
        network->m_first_port = first_port;
        network->m_station = station;
        network->m_buffer.resize(kHeader + kPart);
        return network;
    }
    return nullptr;
}

ConsoleNetwork::Address LocalNetwork::address_of(uint32_t station) {
    return {0x02, 0x00, 0x00, 0x41, 0x50, static_cast<uint8_t>(0x50 + station)}; // locally administered
}
std::optional<ConsoleNetwork::Address> LocalNetwork::address(uint32_t place) const {
    if (place >= kStations) return std::nullopt;
    return address_of(place);
}

LocalNetwork::~LocalNetwork() { close_socket(static_cast<Socket>(m_socket)); }

void LocalNetwork::send_datagram(uint32_t station, std::span<const uint8_t> data) {
    const sockaddr_in to = loopback(m_first_port + station);
    // When it cannot be sent it is lost, as in the air.
    [[maybe_unused]] const auto sent =
        ::sendto(static_cast<Socket>(m_socket), reinterpret_cast<const char*>(data.data()),
#ifdef _WIN32
                 static_cast<int>(data.size()),
#else
                 data.size(),
#endif
                 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

void LocalNetwork::send(uint32_t station, std::span<const uint8_t> message) {
    if (station >= kStations || station == m_station || message.size() > kLongestMessage) return;
    const uint32_t parts = std::max<uint32_t>(1u, static_cast<uint32_t>((message.size() + kPart - 1) / kPart));
    const uint32_t id = m_next_id++;
    const uint64_t now = shared_clock_us();
    std::vector<uint8_t> datagram;
    for (uint32_t part = 0; part < parts; ++part) {
        const auto data = message.subspan(part * kPart, std::min(kPart, message.size() - part * kPart));
        datagram.resize(kHeader + data.size());
        std::copy(std::begin(kMagic), std::end(kMagic), datagram.begin());
        put(&datagram[4], id);
        put(&datagram[8], part);
        put(&datagram[12], parts);
        put(&datagram[16], static_cast<uint32_t>(now));
        put(&datagram[20], static_cast<uint32_t>(now >> 32u));
        std::copy(data.begin(), data.end(), datagram.begin() + kHeader);
        send_datagram(station, datagram);
    }
}

void LocalNetwork::send_to_others(std::span<const uint8_t> message) {
    for (uint32_t station = 0; station < kStations; ++station) send(station, message);
}

std::optional<LocalNetwork::Message> LocalNetwork::receive() {
    for (;;) {
        sockaddr_in from{};
#ifdef _WIN32
        int from_size = sizeof(from);
        const auto size = ::recvfrom(static_cast<Socket>(m_socket), reinterpret_cast<char*>(m_buffer.data()),
                                     static_cast<int>(m_buffer.size()), 0, reinterpret_cast<sockaddr*>(&from), &from_size);
#else
        socklen_t from_size = sizeof(from);
        const auto size = ::recvfrom(static_cast<Socket>(m_socket), m_buffer.data(), m_buffer.size(), 0,
                                     reinterpret_cast<sockaddr*>(&from), &from_size);
#endif
        if (size < 0) {
            if (ignorable_error()) continue;
            return std::nullopt;
        }
        const uint32_t station = uint32_t{ntohs(from.sin_port)} - m_first_port;
        if (static_cast<size_t>(size) < kHeader || station >= kStations || station == m_station ||
            from.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || std::memcmp(m_buffer.data(), kMagic, sizeof(kMagic)) != 0)
            continue;
        const uint32_t id = get(&m_buffer[4]), part = get(&m_buffer[8]), parts = get(&m_buffer[12]);
        Partial& partial = m_partial[station];
        if (part == 0) {
            partial.id = id;
            partial.next = 0;
            partial.sent_at = get(&m_buffer[16]) | uint64_t{get(&m_buffer[20])} << 32u;
            partial.data.clear();
        }
        if (part >= parts || partial.id != id || partial.next != part || partial.data.size() > kLongestMessage) continue;
        partial.data.insert(partial.data.end(), m_buffer.begin() + kHeader, m_buffer.begin() + static_cast<ptrdiff_t>(size));
        if (++partial.next < parts) continue;
        const uint64_t now = shared_clock_us();
        Message message{station, std::move(partial.data), now - std::min(now, partial.sent_at)};
        partial = Partial{id, parts, 0, {}}; // the message is complete, a repeated part is not
        return message;
    }
}

} // namespace anypsp
