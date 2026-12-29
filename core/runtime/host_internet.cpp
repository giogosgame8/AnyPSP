#include "runtime/host_internet.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <iphlpapi.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace anypsp {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
const Socket kNoSocket = INVALID_SOCKET;
constexpr int kNoSignal = 0, kEndSending = SD_SEND;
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
int last_error() { return WSAGetLastError(); }
HostSocket::Status status_of(int error) {
    switch (error) {
    case WSAEWOULDBLOCK:
    case WSAEINPROGRESS: return HostSocket::Status::Wait;
    case WSAECONNREFUSED: return HostSocket::Status::Refused;
    case WSAECONNRESET:
    case WSAECONNABORTED:
    case WSAESHUTDOWN:
    case WSAENETRESET: return HostSocket::Status::Reset;
    case WSAETIMEDOUT: return HostSocket::Status::TimedOut;
    case WSAEHOSTUNREACH:
    case WSAENETUNREACH:
    case WSAENETDOWN: return HostSocket::Status::Unreachable;
    default: return HostSocket::Status::Failed;
    }
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
#ifdef MSG_NOSIGNAL
constexpr int kNoSignal = MSG_NOSIGNAL;
#else
constexpr int kNoSignal = 0;
#endif
constexpr int kEndSending = SHUT_WR;
void close_socket(Socket s) { ::close(s); }
bool start_sockets() { return true; }
bool no_waiting(Socket s) { return fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK) == 0; }
int last_error() { return errno; }
HostSocket::Status status_of(int error) {
    if (error == EWOULDBLOCK || error == EAGAIN || error == EINPROGRESS || error == EINTR) return HostSocket::Status::Wait;
    switch (error) {
    case ECONNREFUSED: return HostSocket::Status::Refused;
    case ECONNRESET:
    case EPIPE: return HostSocket::Status::Reset;
    case ETIMEDOUT: return HostSocket::Status::TimedOut;
    case EHOSTUNREACH:
    case ENETUNREACH:
    case ENETDOWN: return HostSocket::Status::Unreachable;
    default: return HostSocket::Status::Failed;
    }
}
#endif

using Status = HostSocket::Status;

sockaddr_in host_address(uint32_t ip, uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(ip);
    return address;
}

const sockaddr* generic(const sockaddr_in& address) { return reinterpret_cast<const sockaddr*>(&address); }
sockaddr* generic(sockaddr_in& address) { return reinterpret_cast<sockaddr*>(&address); }

void turn_on(Socket s, int option) {
    const int on = 1;
    setsockopt(s, SOL_SOCKET, option, reinterpret_cast<const char*>(&on), sizeof(on));
}

/// A socket that does not wait, bound to the address unless `bind_it` is false.
Socket make_socket(int type, uint32_t ip, uint16_t port, bool bind_it) {
    if (!start_sockets()) return kNoSocket;
    const Socket s = ::socket(AF_INET, type, 0);
    if (s == kNoSocket) return kNoSocket;
    const sockaddr_in address = host_address(ip, port);
    if (type == SOCK_DGRAM) turn_on(s, SO_BROADCAST);
    if (no_waiting(s) && (!bind_it || ::bind(s, generic(address), sizeof(address)) == 0)) return s;
    close_socket(s);
    return kNoSocket;
}

/// The computer's address on the way to the internet. Connecting a datagram socket sends nothing.
uint32_t own_address() {
    const Socket s = make_socket(SOCK_DGRAM, 0, 0, false);
    if (s == kNoSocket) return 0;
    const sockaddr_in somewhere = host_address(0xc0000201u, 9); // 192.0.2.1, kept for examples: nobody has it
    sockaddr_in own{};
    socklen_t size = sizeof(own);
    const bool known = ::connect(s, generic(somewhere), sizeof(somewhere)) == 0 && getsockname(s, generic(own), &size) == 0;
    close_socket(s);
    return known ? ntohl(own.sin_addr.s_addr) : 0u;
}

std::atomic<bool> g_allowed{false};

/// Read anew every time: a pointer from getenv() is no longer valid once the variable has changed.
std::string internet_variable() {
    const char* const value = std::getenv("ANYPSP_INTERNET");
    return value ? value : "";
}

/// This program's address in the network that is only this computer. A socket keeps it.
std::optional<HostConnection> connection_here() {
    static uint32_t number = 0;
    static std::unique_ptr<HostSocket> reserved;
    constexpr uint16_t kReservedPort = 27'300;
    for (uint32_t n = kFirstHere; n <= kLastHere && !reserved; ++n) {
        reserved = HostSocket::listener(0x7f000000u | n, kReservedPort);
        number = n;
    }
    if (!reserved) return std::nullopt;
    return HostConnection{kHereNetwork | number, 0xffffff00u, kHereNetwork | 1u, kHereNetwork | 1u, 0};
}

} // namespace

bool internet_allowed() {
    const std::string value = internet_variable();
    return value.empty() ? g_allowed.load(std::memory_order_relaxed) : value == "on" || value == "here";
}
bool internet_is_here() { return internet_variable() == "here"; }
void allow_internet(bool allowed) { g_allowed.store(allowed, std::memory_order_relaxed); }

std::optional<HostConnection> host_connection() {
    if (internet_is_here()) return connection_here();
    HostConnection result;
    result.ip = own_address();
    if (result.ip == 0) return std::nullopt;
    // Without better knowledge: the usual network at home.
    result.mask = 0xffffff00u;
    result.gateway = result.first_dns = (result.ip & result.mask) | 1u;
#ifdef _WIN32
    const auto ip_of = [](const SOCKET_ADDRESS& a) {
        return a.lpSockaddr->sa_family == AF_INET ? ntohl(reinterpret_cast<const sockaddr_in*>(a.lpSockaddr)->sin_addr.s_addr) : 0u;
    };
    ULONG size = 32'768;
    std::vector<uint64_t> buffer;
    ULONG error = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && error == ERROR_BUFFER_OVERFLOW; ++i) {
        buffer.resize(size / 8u + 1u);
        error = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr,
                                     reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (error != NO_ERROR) return result;
    for (auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter; adapter = adapter->Next) {
        for (auto* own = adapter->FirstUnicastAddress; own; own = own->Next) {
            if (ip_of(own->Address) != result.ip) continue;
            const uint32_t length = std::min<uint32_t>(own->OnLinkPrefixLength, 32u);
            result.mask = length != 0 ? 0xffffffffu << (32u - length) : 0u;
            if (adapter->FirstGatewayAddress) result.gateway = ip_of(adapter->FirstGatewayAddress->Address);
            uint32_t servers[2]{};
            size_t count = 0;
            for (auto* dns = adapter->FirstDnsServerAddress; dns && count < 2; dns = dns->Next)
                if (const uint32_t ip = ip_of(dns->Address)) servers[count++] = ip;
            if (count != 0) result.first_dns = servers[0], result.second_dns = servers[1];
            return result;
        }
    }
#endif
    return result;
}

std::unique_ptr<HostSocket> HostSocket::datagrams(uint32_t ip, uint16_t port) {
    const Socket s = make_socket(SOCK_DGRAM, ip, port, true);
    return s != kNoSocket ? std::unique_ptr<HostSocket>(new HostSocket(static_cast<uintptr_t>(s))) : nullptr;
}

std::unique_ptr<HostSocket> HostSocket::listener(uint32_t ip, uint16_t port) {
    const Socket s = make_socket(SOCK_STREAM, ip, port, true);
    if (s == kNoSocket) return nullptr;
    auto result = std::unique_ptr<HostSocket>(new HostSocket(static_cast<uintptr_t>(s)));
    return ::listen(s, 16) == 0 ? std::move(result) : nullptr;
}

std::unique_ptr<HostSocket> HostSocket::connect(uint32_t ip, uint16_t port, uint32_t from) {
    const Socket s = make_socket(SOCK_STREAM, from, 0, from != 0);
    if (s == kNoSocket) return nullptr;
    auto result = std::unique_ptr<HostSocket>(new HostSocket(static_cast<uintptr_t>(s)));
    const sockaddr_in address = host_address(ip, port);
    if (::connect(s, generic(address), sizeof(address)) != 0 && status_of(last_error()) != Status::Wait) return nullptr;
    return result;
}

HostSocket::~HostSocket() { close_socket(static_cast<Socket>(m_socket)); }

uint16_t HostSocket::port() const {
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    return getsockname(static_cast<Socket>(m_socket), generic(address), &size) == 0 ? ntohs(address.sin_port) : uint16_t{0};
}

Status HostSocket::connected() {
    const auto s = static_cast<Socket>(m_socket);
#ifndef _WIN32
    if (s >= FD_SETSIZE) return Status::Failed;
#endif
    fd_set done, failed;
    FD_ZERO(&done);
    FD_ZERO(&failed);
    FD_SET(s, &done);
    FD_SET(s, &failed);
    timeval no_time{};
    const int count = ::select(static_cast<int>(s) + 1, nullptr, &done, &failed, &no_time);
    if (count == 0) return Status::Wait;
    int error = 0;
    socklen_t size = sizeof(error);
    if (count < 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0) return Status::Failed;
    return error == 0 ? Status::Ok : status_of(error);
}

std::unique_ptr<HostSocket> HostSocket::accept(uint32_t& ip, uint16_t& port) {
    sockaddr_in from{};
    socklen_t size = sizeof(from);
    const Socket s = ::accept(static_cast<Socket>(m_socket), generic(from), &size);
    if (s == kNoSocket) return nullptr;
    auto result = std::unique_ptr<HostSocket>(new HostSocket(static_cast<uintptr_t>(s)));
    if (!no_waiting(s)) return nullptr;
    ip = ntohl(from.sin_addr.s_addr);
    port = ntohs(from.sin_port);
    return result;
}

Status HostSocket::send(std::span<const uint8_t> data, size_t& sent) {
    const auto count = ::send(static_cast<Socket>(m_socket), reinterpret_cast<const char*>(data.data()),
                              static_cast<int>(std::min<size_t>(data.size(), 0x100000)), kNoSignal);
    sent = count > 0 ? static_cast<size_t>(count) : 0u;
    return count >= 0 ? Status::Ok : status_of(last_error());
}

Status HostSocket::receive(size_t size, std::vector<uint8_t>& data) {
    data.resize(std::min<size_t>(size, 0x100000));
    const auto count = ::recv(static_cast<Socket>(m_socket), reinterpret_cast<char*>(data.data()), static_cast<int>(data.size()), 0);
    const int error = count < 0 ? last_error() : 0;
    data.resize(count > 0 ? static_cast<size_t>(count) : 0u);
    return count >= 0 ? Status::Ok : status_of(error);
}

void HostSocket::finish() { ::shutdown(static_cast<Socket>(m_socket), kEndSending); }

void HostSocket::reset_on_close() {
    linger setting{};
    setting.l_onoff = 1;
    setsockopt(static_cast<Socket>(m_socket), SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&setting), sizeof(setting));
}

void HostSocket::enlarge_buffer(int size) {
    setsockopt(static_cast<Socket>(m_socket), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&size), sizeof(size));
}

Status HostSocket::send_to(uint32_t ip, uint16_t port, std::span<const uint8_t> data) {
    const sockaddr_in address = host_address(ip, port);
    const auto count = ::sendto(static_cast<Socket>(m_socket), reinterpret_cast<const char*>(data.data()),
                                static_cast<int>(data.size()), kNoSignal, generic(address), sizeof(address));
    return count >= 0 ? Status::Ok : status_of(last_error());
}

Status HostSocket::receive_from(uint32_t& ip, uint16_t& port, std::vector<uint8_t>& data) {
    thread_local std::vector<uint8_t> buffer(65'536);
    sockaddr_in from{};
    socklen_t size = sizeof(from);
    const auto count = ::recvfrom(static_cast<Socket>(m_socket), reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0,
                                  generic(from), &size);
    const int error = count < 0 ? last_error() : 0;
    data.assign(buffer.begin(), buffer.begin() + std::max<std::ptrdiff_t>(count, 0));
    ip = ntohl(from.sin_addr.s_addr);
    port = ntohs(from.sin_port);
    return count >= 0 ? Status::Ok : status_of(error);
}

struct HostLookup::Shared {
    mutable std::mutex mutex;
    std::optional<Result> result;
};

HostLookup HostLookup::address_of(const std::string& name) {
    HostLookup lookup;
    lookup.m_shared = std::make_shared<Shared>();
    std::thread([shared = lookup.m_shared, name] {
        Result result;
        addrinfo wanted{};
        wanted.ai_family = AF_INET;
        addrinfo* list = nullptr;
        if (start_sockets() && getaddrinfo(name.c_str(), nullptr, &wanted, &list) == 0) {
            for (const addrinfo* a = list; a && !result.found; a = a->ai_next) {
                if (a->ai_family != AF_INET) continue;
                sockaddr_in address{};
                std::memcpy(&address, a->ai_addr, sizeof(address));
                result = {true, ntohl(address.sin_addr.s_addr), {}};
            }
            freeaddrinfo(list);
        }
        const std::scoped_lock lock(shared->mutex);
        shared->result = std::move(result);
    }).detach();
    return lookup;
}

HostLookup HostLookup::name_of(uint32_t ip) {
    HostLookup lookup;
    lookup.m_shared = std::make_shared<Shared>();
    std::thread([shared = lookup.m_shared, ip] {
        Result result;
        char name[1025]{};
        const sockaddr_in address = host_address(ip, 0);
        if (start_sockets() && getnameinfo(generic(address), sizeof(address), name, sizeof(name), nullptr, 0, NI_NAMEREQD) == 0)
            result = {true, ip, name};
        const std::scoped_lock lock(shared->mutex);
        shared->result = std::move(result);
    }).detach();
    return lookup;
}

std::optional<HostLookup::Result> HostLookup::result() const {
    const std::scoped_lock lock(m_shared->mutex);
    return m_shared->result;
}

} // namespace anypsp
