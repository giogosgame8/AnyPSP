#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"
#include "runtime/home_network.hpp"
#include "runtime/host_sleep.hpp"
#include "runtime/local_network.hpp"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <memory>
#include <random>
#include <string_view>

namespace anypsp::prx::adhoc {
namespace {

constexpr uint16_t kDefaultPort = 27312;
constexpr uint64_t kBeaconInterval = 100'000;
constexpr uint64_t kSilenceLimit = 12'000'000;  // a console that says nothing leaves the list
constexpr uint64_t kQuietAfterJoining = 40'000; // the others appear only after the event
constexpr uint64_t kShortestStay = 100'000;     // a console that leaves at once was still there
constexpr uint64_t kStaysListed = 11'000;     // after it has left (net/adhoc/pair/vanishtiming)
constexpr uint64_t kAirTime = 2'000;            // half of the shortest way there and back, 4077 us (net/adhoc/pair/timing)
constexpr uint64_t kAnswerTime = 2 * kAirTime;
constexpr char kFlagName[] = "SceNetAdhoc";

struct Other {
    std::optional<Group> group;
    std::string nickname;
    std::optional<GroupName> discovers;
    uint64_t heard_at = 0;
    bool listed = false;
    uint64_t listed_at = 0; // from then on it is in the list,
    uint64_t gone_at = 0;   // and until then, or 0
    uint64_t sent_to_at = 0; // the program's own sends, or 0
};

struct Network {
    struct Arriving {
        uint64_t due = 0;
        bool can_be_early = false;
        ConsoleNetwork::Message message;
    };
    std::unique_ptr<ConsoleNetwork> link;
    std::deque<Arriving> arriving;
    uint64_t looked_at = 0; // for messages
    std::array<Other, ConsoleNetwork::kMostPlaces> others;
    std::optional<Group> group;
    bool leaving = false;
    std::optional<GroupName> discovers;
    uint64_t joined_at = 0;
    uint64_t next_beacon = 0;
    uint32_t last_beacons = 0; // still to send after leaving, because one could be lost
    uint32_t flag = 0;
    bool pumping = false;
    bool changed = false;
};

Network& network() {
    static Network state = [] {
        Network n;
        // ANYPSP_ADHOC: "off", or the first of the UDP ports that the consoles use.
        const char* setting = std::getenv("ANYPSP_ADHOC");
        // A program that never waits has a clock of its own and cannot talk to others.
        if (std::getenv("ANYPSP_SKIP_WAITS") || !switched_on()) return n;
        const int port = setting ? std::atoi(setting) : kDefaultPort;
        if (port <= 0 || port > 0xffff) return n;
        const auto first_port = static_cast<uint16_t>(port);
        if (home_network_allowed()) n.link = HomeNetwork::join(first_port);
        if (!n.link) n.link = LocalNetwork::join(first_port);
        return n;
    }();
    return state;
}

Mac mac_of(uint32_t place) {
    const auto& link = network().link;
    return link ? link->address(place).value_or(kNoMac) : kNoMac;
}
std::optional<uint32_t> place_of(const Mac& mac) {
    for (uint32_t i = 0; network().link && i < ConsoleNetwork::kMostPlaces; ++i)
        if (network().link->address(i) == mac) return i;
    return std::nullopt;
}

enum class Control : uint8_t { Beacon, Question, GameReady };

std::vector<uint8_t> with_channel(Channel channel, const Writer& message) {
    std::vector<uint8_t> data{static_cast<uint8_t>(channel)};
    data.insert(data.end(), message.data().begin(), message.data().end());
    return data;
}

void write_group(Writer& to, const Group& group) {
    to.bytes(group.name).bytes(group.id).number(group.channel).number(static_cast<uint8_t>(group.mode));
}
Group read_group(Reader& from) {
    Group group;
    group.name = from.array<8>();
    group.id = from.array<6>();
    group.channel = from.number<uint32_t>();
    group.mode = from.number<uint8_t>() != 0 ? GroupMode::Game : GroupMode::Normal;
    return group;
}

/// Tells the others where this console is.
void send_beacon(bool news = true) {
    Network& net = network();
    if (!net.link) return;
    Writer message;
    message.number(static_cast<uint8_t>(Control::Beacon));
    const bool here = net.group && !net.leaving;
    message.number(uint8_t{here});
    if (here) write_group(message, *net.group);
    message.number(uint8_t{net.discovers.has_value()});
    if (net.discovers) message.bytes(*net.discovers);
    const std::string name = system_nickname();
    message.bytes({reinterpret_cast<const uint8_t*>(name.data()), name.size()});
    net.link->announce(with_channel(Channel::Control, message), news);
    net.next_beacon = host_now_us() + kBeaconInterval;
}

/// Puts a console on the list of peers or takes it off after its group or ours has changed.
void update_listing(Other& other) {
    Network& net = network();
    const uint64_t now = host_now_us();
    const bool here = net.group && other.group && other.group->id == net.group->id;
    if (here && (!other.listed || other.gone_at != 0)) {
        other.listed = true;
        other.listed_at = std::max(now, net.joined_at + kQuietAfterJoining);
        other.gone_at = 0;
        changed();
    } else if (!here && other.listed && other.gone_at == 0) {
        other.gone_at = std::max(now + kStaysListed, other.listed_at + kShortestStay);
    }
}

bool on_list(const Other& other) {
    const uint64_t now = host_now_us();
    return other.listed && now >= other.listed_at && (other.gone_at == 0 || now < other.gone_at);
}

void receive_control(uint32_t place, Reader message) {
    Network& net = network();
    Other& other = net.others[place];
    switch (static_cast<Control>(message.number<uint8_t>())) {
    case Control::Beacon: {
        std::optional<Group> group;
        if (message.number<uint8_t>() != 0) group = read_group(message);
        std::optional<GroupName> discovers;
        if (message.number<uint8_t>() != 0) discovers = message.array<8>();
        if (!message.ok()) return;
        const bool news = group != other.group;
        other.group = group;
        other.discovers = discovers;
        const auto name = message.rest();
        other.nickname.assign(name.begin(), name.end());
        other.nickname.resize(std::min<size_t>(other.nickname.size(), 127));
        other.heard_at = host_now_us();
        update_listing(other);
        // A console that has just come should not have to wait for ours.
        if (news && net.group && group && group->id == net.group->id) send_beacon();
        break;
    }
    case Control::Question: send_beacon(); break;
    case Control::GameReady: {
        const auto start_in = message.number<uint64_t>();
        std::vector<Mac> members(std::min<size_t>(message.number<uint8_t>(), 16));
        for (Mac& member : members) member = message.array<6>();
        if (message.ok()) receive_game_ready(mac_of(place), members, start_in);
        break;
    }
    }
}

void receive(const Mac& from, Channel channel, Reader message) {
    if (network().leaving) return; // it hears nobody any more
    const bool game = network().group && network().group->mode == GroupMode::Game;
    if (game != (channel == Channel::GameData)) return; // nothing else gets through in game mode
    switch (channel) {
    case Channel::Pdp: receive_pdp(from, message); break;
    case Channel::Ptp: receive_ptp(from, message); break;
    case Channel::Matching: receive_matching(from, message); break;
    case Channel::GameData: receive_game_data(from, message); break;
    case Channel::Control: break;
    }
}

/// Takes what has come from the system and works out when it can be read. Another computer has another clock, so there
/// the time in the air counts from the last look, the earliest that the message can have come.
void collect_messages() {
    Network& net = network();
    const uint64_t now = host_now_us();
    while (auto message = net.link->receive()) {
        if (message->data.empty()) continue;
        const auto channel = static_cast<Channel>(message->data[0]);
        const uint64_t from = message->age_us ? now - std::min(now, *message->age_us) : net.looked_at;
        const bool can_be_early = message->age_us && (channel == Channel::Pdp || channel == Channel::Ptp);
        net.arriving.push_back({from + kAirTime, can_be_early, std::move(*message)});
    }
    net.looked_at = now;
}

/// Not as on a PSP: what cannot be an answer, because the program has sent nothing to that console lately, can be read
/// before its time. Programs on one computer have the same clock, so the distance between their pictures never changes.
/// With less than the time in the air between them, two games in lockstep would miss each other in every picture.
bool can_be_read(const Network::Arriving& a, uint64_t now) {
    return now >= a.due || (a.can_be_early && now >= network().others[a.message.place].sent_to_at + kAnswerTime);
}

void take_messages() {
    Network& net = network();
    if (!net.link) return;
    collect_messages();
    const uint64_t now = host_now_us();
    std::array<bool, ConsoleNetwork::kMostPlaces> held{}; // the messages of one console stay in order
    for (size_t i = 0; i < net.arriving.size();) {        // more may come at the end
        const uint32_t place = net.arriving[i].message.place;
        if (held[place] || !can_be_read(net.arriving[i], now)) {
            held[place] = true;
            ++i;
            continue;
        }
        const ConsoleNetwork::Message message = std::move(net.arriving[i].message);
        net.arriving.erase(net.arriving.begin() + static_cast<ptrdiff_t>(i));
        const auto channel = static_cast<Channel>(message.data[0]);
        const Reader reader(std::span<const uint8_t>(message.data).subspan(1));
        if (channel == Channel::Control) receive_control(place, reader);
        else if (on_list(net.others[place])) receive(mac_of(place), channel, reader);
    }
}

void run_list_timers() {
    Network& net = network();
    if (!net.link) return;
    const uint64_t now = host_now_us();
    for (Other& other : net.others) {
        if (other.gone_at != 0 && now >= other.gone_at) {
            other.listed = false;
            other.gone_at = 0;
            changed();
        }
        if (other.heard_at != 0 && now > other.heard_at + kSilenceLimit) other = Other{};
    }
    if (now < net.next_beacon) return;
    if (net.group || net.discovers) {
        net.last_beacons = 3;
        send_beacon(false);
    } else if (net.last_beacons != 0) {
        --net.last_beacons;
        send_beacon(false);
    }
}

uint32_t change_flag() {
    Network& net = network();
    if (net.flag == 0 || !kernel_flag_exists(net.flag, kFlagName)) net.flag = create_kernel_flag(kFlagName, 0);
    return net.flag;
}

} // namespace

Mac read_mac(const GuestMemory& mem, uint32_t address) {
    Mac mac{};
    mem.read_block(address, mac.data(), mac.size());
    return mac;
}
void write_mac(GuestMemory& mem, uint32_t address, const Mac& mac) { mem.write_block(address, mac.data(), mac.size()); }

Mac local_mac() {
    constexpr Mac kAlone{0x02, 0x00, 0x00, 0x41, 0x50, 0x50};
    return network().link ? network().link->own_address() : kAlone;
}
bool switched_on() {
    const char* setting = std::getenv("ANYPSP_ADHOC");
    return !setting || std::string_view(setting) != "off";
}
void use_network(std::unique_ptr<ConsoleNetwork> link) {
    const uint32_t flag = network().flag;
    network() = {};
    network().flag = flag;
    network().link = std::move(link);
}
bool shared() { return network().link != nullptr; }

void send(Channel channel, const Mac& to, const Writer& message) {
    Network& net = network();
    if (to == local_mac()) {
        if (channel != Channel::Control) receive(to, channel, Reader(message.data()));
        return;
    }
    if (!net.link || !net.group || net.leaving) return;
    const auto data = with_channel(channel, message);
    collect_messages(); // what comes after this may be an answer
    if (to == kBroadcast) net.link->send_to_others(data);
    else if (const auto place = place_of(to)) net.link->send(*place, data);
}

void program_sends(const Mac& to) {
    Network& net = network();
    for (uint32_t i = 0; i < net.others.size(); ++i)
        if (on_list(net.others[i]) && (to == kBroadcast || mac_of(i) == to)) net.others[i].sent_to_at = host_now_us();
}

void changed() { network().changed = true; }

void wake(CpuContext* ctx) {
    network().changed = false;
    if (guest_runtime_active()) change_kernel_flag(ctx, change_flag(), 1u);
}

void pump(CpuContext* ctx) {
    Network& net = network();
    if (net.pumping) return;
    net.pumping = true;
    take_messages();
    run_list_timers();
    run_socket_timers();
    run_matching_timers();
    run_game_data_timers();
    net.pumping = false;
    if (net.changed) wake(ctx);
}

void changes_seen(CpuContext* ctx) { change_kernel_flag(ctx, change_flag(), 0u); }

void wait_for_change(CpuContext* ctx, uint64_t time_us) {
    if (time_us == 0) return;
    // Messages from others do not wake anybody by themselves.
    const uint64_t longest = shared() ? 1'000u : 10'000u;
    wait_kernel_flag(ctx, change_flag(), 1u, static_cast<uint32_t>(std::min(time_us, longest)), false);
}

uint32_t wait_for(CpuContext* ctx, uint32_t timeout_us, bool blocking,
                  const std::function<std::optional<uint32_t>()>& attempt) {
    pump(ctx);
    if (const auto result = attempt()) return *result;
    if (!blocking) return kWouldBlock;
    if (const uint32_t error = guest_wait_error()) return error;
    if (!guest_runtime_active()) return kTimeout;
    const uint64_t end = timeout_us != 0 ? host_now_us() + timeout_us : UINT64_MAX;
    for (;;) {
        changes_seen(ctx);
        pump(ctx);
        if (const auto result = attempt()) return *result;
        const uint64_t now = host_now_us();
        if (now >= end) return kTimeout;
        wait_for_change(ctx, end - now);
    }
}

const std::optional<Group>& group() { return network().group; }

void enter_group(const Group& group) {
    Network& net = network();
    net.group = group;
    net.leaving = false;
    net.joined_at = host_now_us();
    for (Other& other : net.others) update_listing(other);
    send_beacon();
}

void announce_leaving() {
    network().leaving = true;
    send_beacon();
}

void leave_group() {
    Network& net = network();
    if (!net.group) return;
    net.group.reset();
    net.leaving = false;
    for (Other& other : net.others) other.listed = false, other.gone_at = 0;
    send_beacon();
}

std::vector<Peer> peers() {
    std::vector<Peer> result;
    const Network& net = network();
    for (uint32_t i = 0; i < net.others.size(); ++i)
        if (on_list(net.others[i])) result.push_back({mac_of(i), net.others[i].nickname, net.others[i].heard_at});
    return result;
}

bool is_peer(const Mac& mac) {
    const auto place = place_of(mac);
    return place && on_list(network().others[*place]);
}

std::vector<Group> groups_around() {
    std::vector<Group> result;
    for (const Other& other : network().others) {
        if (!other.group) continue;
        const bool known = std::any_of(result.begin(), result.end(), [&](const Group& g) { return g.id == other.group->id; });
        if (!known) result.push_back(*other.group);
    }
    return result;
}

void ask_around() {
    if (network().link)
        network().link->announce(with_channel(Channel::Control, Writer().number(static_cast<uint8_t>(Control::Question))), true);
}

Group new_group(const GroupName& name, GroupMode mode) {
    Group group;
    group.name = name;
    group.mode = mode;
    // The recordings have 1, 6 or 11. Ridge Racer 2 overlooks groups on another channel than the one in the system
    // settings, and takes 11 for "automatic".
    const uint32_t chosen = system_setting(2);
    group.channel = chosen == 1u || chosen == 6u ? chosen : 11u;
    std::random_device random;
    for (uint8_t& byte : group.id) byte = static_cast<uint8_t>(random());
    group.id[0] = static_cast<uint8_t>((group.id[0] & 0xfcu) | 2u); // an address that nobody was given
    return group;
}

void announce_discovery(const std::optional<GroupName>& name) {
    network().discovers = name;
    send_beacon();
}

std::vector<Mac> others_discovering(const GroupName& name) {
    std::vector<Mac> result;
    const Network& net = network();
    for (uint32_t i = 0; i < net.others.size(); ++i)
        if (net.others[i].discovers == name) result.push_back(mac_of(i));
    return result;
}

void send_game_ready(const Mac& to, const std::vector<Mac>& members, uint64_t start_in_us) {
    const auto place = place_of(to);
    if (!network().link || !place) return;
    Writer message;
    message.number(static_cast<uint8_t>(Control::GameReady)).number(start_in_us).number(static_cast<uint8_t>(members.size()));
    for (const Mac& member : members) message.bytes(member);
    network().link->send(*place, with_channel(Channel::Control, message));
}

} // namespace anypsp::prx::adhoc

namespace anypsp::prx {
void register_sce_net_adhoc(nid::NidRegistry& reg) {
    adhoc::register_sockets(reg);
    adhoc::register_control(reg);
    adhoc::register_matching(reg);
    adhoc::register_game_data(reg);
}
} // namespace anypsp::prx
