#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The computer's own network connection, for programs that use the internet. IPv4 addresses are
// in the computer's byte order.

namespace anypsp {

/// Whether programs may use the internet: only when the user has allowed it, with the setting
/// "internet" or with ANYPSP_INTERNET=on (or off).
bool internet_allowed();
/// With ANYPSP_INTERNET=here the network is only this computer: up to 8 programs have the addresses
/// 10.0.0.2 to 10.0.0.9, which stand for 127.0.0.2 to 127.0.0.9. Names are still looked up.
bool internet_is_here();
constexpr uint32_t kHereNetwork = 0x0a000000u, kFirstHere = 2, kLastHere = 9;
void allow_internet(bool allowed);

struct HostConnection {
    uint32_t ip = 0, mask = 0, gateway = 0, first_dns = 0, second_dns = 0;
};
/// The connection that leads to the internet, if there is one. Sends nothing.
std::optional<HostConnection> host_connection();

/// A socket whose calls never wait.
class HostSocket {
public:
    enum class Status { Ok, Wait, Refused, Reset, TimedOut, Unreachable, Failed };

    /// An `ip` of 0 means all of the computer's addresses, a `port` of 0 any free one.
    static std::unique_ptr<HostSocket> datagrams(uint32_t ip, uint16_t port);
    static std::unique_ptr<HostSocket> listener(uint32_t ip, uint16_t port);
    /// `from` is the computer's address to use, or 0.
    static std::unique_ptr<HostSocket> connect(uint32_t ip, uint16_t port, uint32_t from = 0);
    ~HostSocket();
    HostSocket(const HostSocket&) = delete;
    HostSocket& operator=(const HostSocket&) = delete;

    uint16_t port() const;

    Status connected();
    std::unique_ptr<HostSocket> accept(uint32_t& ip, uint16_t& port);
    /// `sent` is how much of the data was taken.
    Status send(std::span<const uint8_t> data, size_t& sent);
    /// At most `size` bytes. Nothing at all means that the peer sends no more.
    Status receive(size_t size, std::vector<uint8_t>& data);
    /// Tells the peer that nothing more will come.
    void finish();
    /// Closing will break off the connection.
    void reset_on_close();

    void enlarge_buffer(int size); // of what has arrived
    Status send_to(uint32_t ip, uint16_t port, std::span<const uint8_t> data);
    Status receive_from(uint32_t& ip, uint16_t& port, std::vector<uint8_t>& data);

private:
    explicit HostSocket(uintptr_t socket) : m_socket(socket) {}
    uintptr_t m_socket;
};

/// Asks the computer's name service in the background.
class HostLookup {
public:
    static HostLookup address_of(const std::string& name);
    static HostLookup name_of(uint32_t ip);

    struct Result {
        bool found = false;
        uint32_t ip = 0;
        std::string name;
    };
    /// Nothing while the answer is not there.
    std::optional<Result> result() const;

private:
    struct Shared;
    std::shared_ptr<Shared> m_shared;
};

} // namespace anypsp
