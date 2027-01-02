#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace anypsp {

/// Connects consoles, as the radio connects those in one room. Each of the others has a place, a
/// small number.
class ConsoleNetwork {
public:
    static constexpr uint32_t kMostPlaces = 32;
    using Address = std::array<uint8_t, 6>;

    virtual ~ConsoleNetwork() = default;

    virtual Address own_address() const = 0;
    /// Of the console in this place, or nothing when nobody has been heard there.
    virtual std::optional<Address> address(uint32_t place) const = 0;

    virtual void send(uint32_t place, std::span<const uint8_t> message) = 0;
    virtual void send_to_others(std::span<const uint8_t> message) = 0;
    /// Also reaches consoles that have not been heard yet. For short messages that come again and
    /// again: they can be lost, and may be held back unless `now` is set.
    virtual void announce(std::span<const uint8_t> message, bool now) = 0;

    struct Message {
        uint32_t place = 0;
        std::vector<uint8_t> data;
        /// Microseconds since it was sent, or nothing when the sender has another clock.
        std::optional<uint64_t> age_us{};
    };
    /// The next message that has arrived. Never waits.
    virtual std::optional<Message> receive() = 0;
};

} // namespace anypsp
