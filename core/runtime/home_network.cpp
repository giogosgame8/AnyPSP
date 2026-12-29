#include "runtime/home_network.hpp"
#include "runtime/host_internet.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <random>
#include <string_view>
#include <utility>

namespace anypsp {
namespace {

// Each datagram begins with six words, lowest byte first:
//   "APHN", version and kind, the sender's instance, stream, number, flags
// Part: a piece of a message; stream and number say where it belongs. The second byte of the flags is
//   how many parts before it have not been confirmed.
// Confirmation: everything in the stream before this number has arrived.
// Announcement: a whole message that is not numbered.
constexpr uint32_t kMagic = 0x4e485041u, kVersion = 1;
enum Kind : uint32_t { kPart = 0, kConfirmation = 1, kAnnouncement = 2 };
constexpr uint32_t kMoreParts = 1;
constexpr size_t kHeader = 24, kPartSize = 1200; // fits in one packet of every usual network
constexpr size_t kLongestMessage = size_t{1} << 20;

constexpr size_t kUnderWay = 64;     // parts that are sent before the first one is confirmed
constexpr size_t kMostParts = 4096;  // that wait; what comes after is lost
constexpr size_t kMostReady = 4096;  // messages that nobody has fetched
constexpr uint64_t kSilenceLimit = 15'000'000;
constexpr uint64_t kAnnounceInterval = 300'000;
constexpr uint32_t kFirstWait = 40'000, kShortestWait = 15'000, kLongestWait = 500'000; // before sending again

void put(std::vector<uint8_t>& to, uint32_t value) {
    for (uint32_t i = 0; i < 4u; ++i) to.push_back(static_cast<uint8_t>(value >> (8u * i)));
}
uint32_t get(std::span<const uint8_t> from, size_t word) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4u; ++i) value |= uint32_t{from[word * 4u + i]} << (8u * i);
    return value;
}

uint32_t random_number() {
    std::random_device random;
    return std::max<uint32_t>(1u, static_cast<uint32_t>(random()));
}

std::vector<uint8_t> packet(Kind kind, uint32_t instance, uint32_t stream, uint32_t number, uint32_t flags,
                            std::span<const uint8_t> data = {}) {
    std::vector<uint8_t> result;
    result.reserve(kHeader + data.size());
    for (const uint32_t word : {kMagic, kVersion | uint32_t{kind} << 8u, instance, stream, number, flags}) put(result, word);
    result.insert(result.end(), data.begin(), data.end());
    return result;
}

std::atomic<bool> g_allowed{false};
std::string_view network_variable() {
    static const char* const value = std::getenv("ANYPSP_HOME_NETWORK");
    return value ? value : "";
}

} // namespace

bool home_network_allowed() {
    const std::string_view value = network_variable();
    return value.empty() ? g_allowed.load(std::memory_order_relaxed) : value == "on" || value == "here";
}
void allow_home_network(bool allowed) { g_allowed.store(allowed, std::memory_order_relaxed); }

std::unique_ptr<HomeNetwork> HomeNetwork::join(uint16_t first_port) {
    if (network_variable() == "here") {
        for (uint32_t n = 2; n <= 9u; ++n) {
            Settings settings{0x7f000000u | n, 0xffffff00u, {}, 0x7f000000u | n, first_port, 1, {}, {}};
            for (uint32_t other = 2; other <= 9u; ++other) settings.announce_to.push_back(0x7f000000u | other);
            if (auto network = join(std::move(settings))) return network;
        }
        return nullptr;
    }
    const auto connection = host_connection();
    if (!connection || connection->mask == 0) return nullptr;
    return join(Settings{connection->ip, connection->mask, {connection->ip | ~connection->mask}, 0, first_port, 8, {}, {}});
}

std::unique_ptr<HomeNetwork> HomeNetwork::join(Settings settings) {
    if (settings.first_port == 0 || settings.first_port + settings.ports > 0x10000u) return nullptr;
    std::unique_ptr<HomeNetwork> network(new HomeNetwork);
    for (uint32_t i = 0; i < settings.ports && !network->m_socket; ++i) {
        network->m_port = static_cast<uint16_t>(settings.first_port + i);
        network->m_socket = HostSocket::datagrams(settings.bind_to, network->m_port);
    }
    if (!network->m_socket) return nullptr;
    network->m_socket->enlarge_buffer(1 << 20);
    network->m_settings = std::move(settings);
    network->m_instance = random_number();
    return network;
}

HomeNetwork::~HomeNetwork() = default;

uint64_t HomeNetwork::now() const {
    if (m_settings.clock) return m_settings.clock();
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

/// Computers of one network differ in the lower bytes, programs on one of them in the port.
ConsoleNetwork::Address HomeNetwork::address_of(uint32_t ip, uint16_t port) const {
    return {0x02, static_cast<uint8_t>(ip >> 16u), static_cast<uint8_t>(ip >> 8u), static_cast<uint8_t>(ip), 0x50,
            static_cast<uint8_t>(port - m_settings.first_port)};
}

std::optional<ConsoleNetwork::Address> HomeNetwork::address(uint32_t place) const {
    if (place >= kMostPlaces || !m_peers[place]) return std::nullopt;
    return address_of(m_peers[place]->ip, m_peers[place]->port);
}

void HomeNetwork::start_peer(Peer& peer, uint32_t ip, uint16_t port, uint32_t instance) {
    peer.ip = ip;
    peer.port = port;
    peer.instance = instance;
    peer.out_stream = random_number();
}

/// Finds the console's place or gives it one. There is none when all are taken.
std::optional<uint32_t> HomeNetwork::place_of(uint32_t ip, uint16_t port, uint32_t instance) {
    const uint64_t time = now();
    std::optional<uint32_t> free;
    for (uint32_t i = 0; i < kMostPlaces; ++i) {
        std::optional<Peer>& peer = m_peers[i];
        if (peer && peer->ip == ip && peer->port == port) {
            if (peer->instance != instance) { // another program than before
                start_peer(peer.emplace(), ip, port, instance);
            }
            peer->heard_at = time;
            return i;
        }
        if (!free && (!peer || time > peer->heard_at + kSilenceLimit)) free = i;
    }
    if (!free) return std::nullopt;
    Peer& peer = m_peers[*free].emplace();
    start_peer(peer, ip, port, instance);
    peer.heard_at = time;
    return free;
}

void HomeNetwork::send_packet(uint32_t ip, uint16_t port, std::span<const uint8_t> data) {
    if (m_settings.loses && m_settings.loses()) return;
    m_socket->send_to(ip, port, data);
}

void HomeNetwork::send(uint32_t place, std::span<const uint8_t> message) {
    if (place >= kMostPlaces || !m_peers[place] || message.size() > kLongestMessage) return;
    Peer& peer = *m_peers[place];
    const size_t parts = std::max<size_t>(1, (message.size() + kPartSize - 1) / kPartSize);
    if (peer.out.size() + parts > kMostParts) return;
    for (size_t i = 0; i < parts; ++i) {
        const auto data = message.subspan(i * kPartSize, std::min(kPartSize, message.size() - i * kPartSize));
        const uint32_t number = peer.out_first + static_cast<uint32_t>(peer.out.size());
        peer.out.push_back({packet(kPart, m_instance, peer.out_stream, number, i + 1u < parts ? kMoreParts : 0u, data)});
    }
    send_due(peer);
}

void HomeNetwork::send_to_others(std::span<const uint8_t> message) {
    for (uint32_t place = 0; place < kMostPlaces; ++place) send(place, message);
}

void HomeNetwork::announce(std::span<const uint8_t> message, bool at_once) {
    if (message.size() > kPartSize) return;
    const auto data = packet(kAnnouncement, m_instance, 0, 0, 0, message);
    for (const auto& peer : m_peers)
        if (peer) send_packet(peer->ip, peer->port, data);
    const uint64_t time = now();
    if (!at_once && m_announced_at != 0 && time < m_announced_at + kAnnounceInterval) return;
    m_announced_at = time;
    for (const uint32_t ip : m_settings.announce_to)
        for (uint32_t i = 0; i < m_settings.ports; ++i) send_packet(ip, static_cast<uint16_t>(m_settings.first_port + i), data);
}

void HomeNetwork::send_part(Peer& peer, size_t index) {
    Part& part = peer.out[index];
    part.sent_at = now();
    ++part.tries;
    part.packet[21] = static_cast<uint8_t>(index);
    send_packet(peer.ip, peer.port, part.packet);
}

/// Sends what has not been sent yet, and again what should have been confirmed by now.
void HomeNetwork::send_due(Peer& peer) {
    const uint64_t time = now();
    const uint32_t usual = peer.round_trip == 0 ? kFirstWait : std::clamp(peer.round_trip * 3u, kShortestWait, kLongestWait);
    const size_t count = std::min(peer.out.size(), kUnderWay);
    for (size_t i = 0; i < count; ++i) {
        const Part& part = peer.out[i];
        const uint64_t wait = std::min<uint64_t>(uint64_t{usual} << std::min(part.tries, 6u) >> 1u, kLongestWait);
        if (part.tries == 0 || time >= part.sent_at + wait) send_part(peer, i);
    }
}

void HomeNetwork::take_confirmation(Peer& peer, uint32_t stream, uint32_t next) {
    if (stream != peer.out_stream) return;
    const uint32_t count = next - peer.out_first;
    if (count > peer.out.size()) return; // an old one
    if (count == 0) {
        // The other side still waits for the first part although later ones have come.
        if (++peer.same_confirmations == 3u && !peer.out.empty()) send_part(peer, 0);
        return;
    }
    peer.same_confirmations = 0;
    const Part& last = peer.out[count - 1u];
    if (last.tries == 1u) { // otherwise it is not known which try was confirmed
        const auto time = static_cast<uint32_t>(std::clamp<uint64_t>(now() - last.sent_at, 1u, kLongestWait));
        peer.round_trip = peer.round_trip == 0 ? time : (peer.round_trip * 7u + time) / 8u;
    }
    peer.out.erase(peer.out.begin(), peer.out.begin() + count);
    peer.out_first = next;
}

void HomeNetwork::take_part(uint32_t place, uint32_t stream, uint32_t number, uint32_t first, std::vector<uint8_t> data) {
    Peer& peer = *m_peers[place];
    if (stream != peer.in_stream) {
        if (stream == peer.last_stream) return; // it is over, this came late
        peer.last_stream = std::exchange(peer.in_stream, stream);
        peer.in_next = first;
        peer.early.clear();
        peer.partial.clear();
    }
    peer.confirm = true;
    if (number - peer.in_next >= kUnderWay) return; // had it already
    peer.early.emplace(number, std::move(data));
    // The first byte of each entry is its flags.
    for (auto it = peer.early.find(peer.in_next); it != peer.early.end(); it = peer.early.find(peer.in_next)) {
        if (m_ready.size() >= kMostReady) return;
        const std::vector<uint8_t> part = std::move(it->second);
        peer.early.erase(it);
        ++peer.in_next;
        peer.partial.insert(peer.partial.end(), part.begin() + 1, part.end());
        if (peer.partial.size() > kLongestMessage) peer.partial.clear(); // nobody sends such a message
        if (part[0] == 0) m_ready.push_back({place, std::exchange(peer.partial, {})});
    }
}

void HomeNetwork::take(uint32_t ip, uint16_t port, std::span<const uint8_t> data) {
    if (data.size() < kHeader || data.size() > kHeader + kPartSize || get(data, 0) != kMagic) return;
    if ((ip & m_settings.mask) != (m_settings.ip & m_settings.mask)) return;
    if (port < m_settings.first_port || port - m_settings.first_port >= static_cast<int>(m_settings.ports)) return;
    const uint32_t kind = get(data, 1) >> 8u, instance = get(data, 2), stream = get(data, 3), number = get(data, 4);
    if ((get(data, 1) & 0xffu) != kVersion || instance == m_instance) return; // messages to all come back
    const auto place = place_of(ip, port, instance);
    if (!place) return;
    const auto rest = data.subspan(kHeader);
    if (kind == kPart) {
        std::vector<uint8_t> part{static_cast<uint8_t>(get(data, 5) & kMoreParts)};
        part.insert(part.end(), rest.begin(), rest.end());
        take_part(*place, stream, number, number - (get(data, 5) >> 8u & 0xffu), std::move(part));
    } else if (kind == kConfirmation) {
        take_confirmation(*m_peers[*place], stream, number);
    } else if (kind == kAnnouncement && m_ready.size() < kMostReady) {
        m_ready.push_back({*place, {rest.begin(), rest.end()}});
    }
}

std::optional<ConsoleNetwork::Message> HomeNetwork::receive() {
    if (m_ready.empty()) {
        uint32_t ip = 0;
        uint16_t port = 0;
        std::vector<uint8_t> data;
        for (int i = 0; i < 256; ++i) {
            const auto status = m_socket->receive_from(ip, port, data);
            if (status == HostSocket::Status::Reset || status == HostSocket::Status::Refused) continue; // somebody has left; Windows says so here
            if (status != HostSocket::Status::Ok) break;
            take(ip, port, data);
        }
        for (auto& peer : m_peers) {
            if (!peer) continue;
            if (std::exchange(peer->confirm, false))
                send_packet(peer->ip, peer->port, packet(kConfirmation, m_instance, peer->in_stream, peer->in_next, 0));
            if (now() > peer->heard_at + kSilenceLimit) peer.reset();
            else send_due(*peer);
        }
    }
    if (m_ready.empty()) return std::nullopt;
    Message message = std::move(m_ready.front());
    m_ready.pop_front();
    return message;
}

} // namespace anypsp
