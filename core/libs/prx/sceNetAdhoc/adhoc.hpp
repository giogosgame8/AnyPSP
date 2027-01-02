#pragma once

#include "runtime/console_network.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// What the parts of the ad hoc libraries share: the console's address, its group, the other
// consoles in it, and the messages between them. Consoles are the programs that run on this
// computer (runtime/local_network.hpp). Behavior follows the recordings of pspautotests'
// net/adhoc tests, made on one and on two PSPs.

namespace anypsp::prx::adhoc {

using Mac = std::array<uint8_t, 6>;
constexpr Mac kNoMac{};
constexpr Mac kBroadcast{0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
using GroupName = std::array<uint8_t, 8>;

Mac read_mac(const GuestMemory& mem, uint32_t address);
void write_mac(GuestMemory& mem, uint32_t address, const Mac& mac);

/// This console's address. The programs that run at the same time have different ones.
Mac local_mac();
/// Whether the console's WLAN switch is on: always, unless ANYPSP_ADHOC is "off".
bool switched_on();

// ---- Messages

enum class Channel : uint8_t { Control, Pdp, Ptp, Matching, GameData };

/// Puts numbers and bytes one after the other.
class Writer {
public:
    template <typename T> Writer& number(T value) {
        for (size_t i = 0; i < sizeof(T); ++i) m_data.push_back(static_cast<uint8_t>(static_cast<uint64_t>(value) >> (8u * i)));
        return *this;
    }
    Writer& bytes(std::span<const uint8_t> data) {
        m_data.insert(m_data.end(), data.begin(), data.end());
        return *this;
    }
    const std::vector<uint8_t>& data() const { return m_data; }

private:
    std::vector<uint8_t> m_data;
};

/// Reads them again. What is missing at the end reads as zeros and makes ok() false.
class Reader {
public:
    explicit Reader(std::span<const uint8_t> data) : m_data(data) {}
    template <typename T> T number() {
        uint64_t value = 0;
        const auto from = bytes(sizeof(T));
        for (size_t i = 0; i < from.size(); ++i) value |= uint64_t{from[i]} << (8u * i);
        return static_cast<T>(value);
    }
    template <size_t N> std::array<uint8_t, N> array() {
        std::array<uint8_t, N> result{};
        const auto from = bytes(N);
        for (size_t i = 0; i < from.size(); ++i) result[i] = from[i];
        return result;
    }
    std::span<const uint8_t> bytes(size_t count) {
        if (count > m_data.size()) {
            m_ok = false;
            m_data = {};
            return {};
        }
        const auto result = m_data.first(count);
        m_data = m_data.subspan(count);
        return result;
    }
    std::span<const uint8_t> rest() { return bytes(m_data.size()); }
    bool ok() const { return m_ok; }

private:
    std::span<const uint8_t> m_data;
    bool m_ok = true;
};

/// Sends to one console, which can be this one, or to all others. Messages can be lost. Only
/// consoles that have this one in their list of peers take anything but Control messages.
void send(Channel channel, const Mac& to, const Writer& message);
/// Before a send that the program asked for, and not for what the libraries send by themselves: what comes next from
/// there may be the answer.
void program_sends(const Mac& to);

/// Takes the messages that have arrived and does what is due. Other threads may run.
void pump(CpuContext* ctx);
/// Says that something changed that a thread may be waiting for. Other threads may run.
void wake(CpuContext* ctx);
void changed(); // the same, at the end of the current pump()
/// True when there can be other consoles.
bool shared();
/// For tests: starts afresh, with these as the other consoles.
void use_network(std::unique_ptr<ConsoleNetwork> link);

constexpr uint32_t kWouldBlock = 0x80410709u, kTimeout = 0x80410715u;
/// Calls `attempt` until it returns something. Blocking calls end after `timeout_us`
/// microseconds, 0 for never.
uint32_t wait_for(CpuContext* ctx, uint32_t timeout_us, bool blocking,
                  const std::function<std::optional<uint32_t>()>& attempt);
/// Waits until something changes, at most `time_us` microseconds. Call changes_seen() before
/// looking at what may have changed.
void changes_seen(CpuContext* ctx);
void wait_for_change(CpuContext* ctx, uint64_t time_us);

// ---- Groups

enum class GroupMode : uint8_t { Normal = 0, Game = 1 };

struct Group {
    GroupName name{};
    Mac id{}; // BSSID
    uint32_t channel = 1;
    GroupMode mode = GroupMode::Normal;
    bool operator==(const Group&) const = default;
};

struct Peer {
    Mac mac{};
    std::string nickname;
    uint64_t heard_at = 0; // host_now_us()
};

const std::optional<Group>& group();
void enter_group(const Group& group);
void leave_group();
/// Tells the others that this console leaves, which it does a moment later.
void announce_leaving();
/// The other consoles in the group.
std::vector<Peer> peers();
bool is_peer(const Mac& mac);
/// The groups that other consoles are in now.
std::vector<Group> groups_around();
/// Asks the others to say at once which group they are in.
void ask_around();
Group new_group(const GroupName& name, GroupMode mode);

/// The console looks for others with sceNetAdhocDiscover, or no longer does.
void announce_discovery(const std::optional<GroupName>& name);
/// Others that look for the same name.
std::vector<Mac> others_discovering(const GroupName& name);

/// Used by game mode to agree on a start; `from` names one of the others.
void send_game_ready(const Mac& to, const std::vector<Mac>& members, uint64_t start_in_us);

// ---- What each part does with messages and time

void receive_pdp(const Mac& from, Reader message);
void receive_ptp(const Mac& from, Reader message);
void receive_matching(const Mac& from, Reader message);
void receive_game_data(const Mac& from, Reader message);
void receive_game_ready(const Mac& from, const std::vector<Mac>& members, uint64_t start_in_us);
void run_socket_timers();
void run_matching_timers();
void run_game_data_timers();

/// True while the console is in a group or in game mode.
bool connected();
/// The members, this console included, while in game mode; otherwise empty.
const std::vector<Mac>& game_members();
/// True since the first scan or group operation after sceNetAdhocctlInit.
bool radio_used();
void use_radio();
bool in_group();

/// Joins the group with this name or makes it, as sceNetAdhocctlConnect does. Returns 0 or an error.
uint32_t start_connecting(CpuContext* ctx, uint32_t name_address);
bool sockets_initialized();

} // namespace anypsp::prx::adhoc

namespace anypsp::nid {
class NidRegistry;
}

namespace anypsp::prx::adhoc {
void register_sockets(nid::NidRegistry& reg);
void register_control(nid::NidRegistry& reg);
void register_matching(nid::NidRegistry& reg);
void register_game_data(nid::NidRegistry& reg);
} // namespace anypsp::prx::adhoc
