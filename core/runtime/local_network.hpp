#pragma once

#include "runtime/console_network.hpp"

#include <memory>

namespace anypsp {

/// Connects the programs that run on this computer at the same time, as the radio connects
/// consoles in one room. Only this computer's own loopback address is used, so nothing gets to
/// or from any other computer. Messages usually arrive in order, but can be lost.
class LocalNetwork : public ConsoleNetwork {
public:
    static constexpr uint32_t kStations = 8;

    /// Takes the first free place of those that use the UDP ports from `first_port` on, or
    /// returns nothing when all are taken or there is no network.
    static std::unique_ptr<LocalNetwork> join(uint16_t first_port);
    ~LocalNetwork() override;
    LocalNetwork(const LocalNetwork&) = delete;
    LocalNetwork& operator=(const LocalNetwork&) = delete;

    /// This program's place, below kStations.
    uint32_t station() const { return m_station; }
    Address own_address() const override { return address_of(m_station); }
    std::optional<Address> address(uint32_t place) const override;

    void send(uint32_t station, std::span<const uint8_t> message) override;
    void send_to_others(std::span<const uint8_t> message) override;
    void announce(std::span<const uint8_t> message, bool) override { send_to_others(message); }
    std::optional<Message> receive() override;

private:
    LocalNetwork() = default;
    static Address address_of(uint32_t station);
    void send_datagram(uint32_t station, std::span<const uint8_t> data);

    struct Partial {
        uint32_t id = 0;
        uint32_t next = 0; // number of the part that comes next
        uint64_t sent_at = 0;
        std::vector<uint8_t> data;
    };
    uintptr_t m_socket = 0;
    uint16_t m_first_port = 0;
    uint32_t m_station = 0;
    uint32_t m_next_id = 0;
    Partial m_partial[kStations];
    std::vector<uint8_t> m_buffer;
};

} // namespace anypsp
