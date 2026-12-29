#pragma once

#include "runtime/console_network.hpp"

#include <deque>
#include <functional>
#include <map>
#include <memory>

namespace anypsp {

class HostSocket;

/// Whether consoles on other computers of the same network can take part: only when the user has
/// allowed it, with the setting "home_network" or with ANYPSP_HOME_NETWORK=on (or off).
bool home_network_allowed();
void allow_home_network(bool allowed);

/// Connects the programs on the computers of one network, and those on this one. Messages to one
/// console arrive in order, and are sent again when they were lost on the way. Nothing is
/// encrypted, and everybody in the same network can take part.
class HomeNetwork : public ConsoleNetwork {
public:
    struct Settings {
        uint32_t ip = 0, mask = 0;         // this computer's, in its own byte order
        std::vector<uint32_t> announce_to; // addresses for messages to all
        uint32_t bind_to = 0;              // 0: all of this computer's addresses
        uint16_t first_port = 0;
        uint32_t ports = 8;                // so many programs can take part on one computer
        std::function<uint64_t()> clock;   // in microseconds; empty: the real time
        std::function<bool()> loses;       // for tests: whether the next datagram is lost
    };
    /// Nothing when there is no network or no free port.
    static std::unique_ptr<HomeNetwork> join(Settings settings);
    /// For the network that this computer is in. With ANYPSP_HOME_NETWORK=here each program is a
    /// computer of its own at 127.0.0.2 to 127.0.0.9.
    static std::unique_ptr<HomeNetwork> join(uint16_t first_port);
    ~HomeNetwork() override;

    Address own_address() const override { return address_of(m_settings.ip, m_port); }
    std::optional<Address> address(uint32_t place) const override;
    void send(uint32_t place, std::span<const uint8_t> message) override;
    void send_to_others(std::span<const uint8_t> message) override;
    void announce(std::span<const uint8_t> message, bool now) override;
    std::optional<Message> receive() override;

private:
    struct Part {
        std::vector<uint8_t> packet;
        uint64_t sent_at = 0; // 0: not yet
        uint32_t tries = 0;
    };
    struct Peer {
        uint32_t ip = 0;
        uint16_t port = 0;
        uint32_t instance = 0; // of the program, to notice when another one has taken its place
        uint64_t heard_at = 0;

        uint32_t out_stream = 0, out_first = 0; // number of the first part in `out`
        std::deque<Part> out;                   // not confirmed yet
        uint32_t round_trip = 0;                // microseconds, 0: not known
        uint32_t same_confirmations = 0;

        uint32_t in_stream = 0, in_next = 0, last_stream = 0;
        std::map<uint32_t, std::vector<uint8_t>> early; // parts that came before their turn
        std::vector<uint8_t> partial;
        bool confirm = false;
    };

    HomeNetwork() = default;
    Address address_of(uint32_t ip, uint16_t port) const;
    std::optional<uint32_t> place_of(uint32_t ip, uint16_t port, uint32_t instance);
    void send_packet(uint32_t ip, uint16_t port, std::span<const uint8_t> packet);
    void take(uint32_t ip, uint16_t port, std::span<const uint8_t> packet);
    void take_part(uint32_t place, uint32_t stream, uint32_t number, uint32_t first, std::vector<uint8_t> data);
    void send_part(Peer& peer, size_t index);
    void take_confirmation(Peer& peer, uint32_t stream, uint32_t next);
    void send_due(Peer& peer);
    static void start_peer(Peer& peer, uint32_t ip, uint16_t port, uint32_t instance);
    uint64_t now() const;

    Settings m_settings;
    std::unique_ptr<HostSocket> m_socket;
    uint16_t m_port = 0;
    uint32_t m_instance = 0;
    uint64_t m_announced_at = 0;
    std::array<std::optional<Peer>, kMostPlaces> m_peers;
    std::deque<Message> m_ready;
};

} // namespace anypsp
