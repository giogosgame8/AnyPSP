// The network between computers. Here they are addresses of this one, and time is made up.
#include "runtime/home_network.hpp"
#include "runtime/host_internet.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <memory>
#include <thread>
#include <vector>

namespace {

using anypsp::HomeNetwork;
using Bytes = std::vector<uint8_t>;

constexpr uint16_t kPort = 28600;
constexpr uint32_t kFirstIp = 0x7f000002, kSecondIp = 0x7f000003;

struct Computer {
    uint64_t time = 1'000'000;
    bool bad_radio = false;
    uint32_t random = 1;
    std::unique_ptr<HomeNetwork> network;
    std::vector<Bytes> received;

    void start(uint32_t ip, uint32_t mask = 0xffffff00u) {
        const auto loses = [this] {
            random = random * 1103515245u + 12345u;
            return bad_radio && (random >> 16u) % 3u == 0;
        };
        network = HomeNetwork::join({ip, mask, {kFirstIp, kSecondIp}, ip, kPort, 1, [this] { return time; }, loses});
        EXPECT_TRUE(network != nullptr);
    }
    void step() {
        time += 2'000;
        while (auto message = network->receive()) received.push_back(std::move(message->data));
    }
};

struct Room {
    Computer a, b;
    Room() {
        a.start(kFirstIp);
        b.start(kSecondIp);
    }
    bool until(const auto& done) {
        for (int i = 0; i < 5'000; ++i) {
            a.step();
            b.step();
            if (done()) return true;
            if (i % 8 == 7) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    void meet() {
        a.network->announce(Bytes{1}, true);
        EXPECT_TRUE(until([&] { return !b.received.empty(); }));
        b.network->announce(Bytes{2}, true);
        EXPECT_TRUE(until([&] { return !a.received.empty(); }));
        a.received.clear();
        b.received.clear();
    }
};

/// Messages that differ in length and content.
Bytes text(size_t number) {
    Bytes data(number * 37u % 4'000u + 2u);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(number + i * 3u);
    return data;
}

void test_meeting() {
    Room room;
    EXPECT_TRUE(!room.a.network->address(0).has_value());
    room.meet();
    EXPECT_TRUE(room.a.network->address(0) == room.b.network->own_address());
    EXPECT_TRUE(room.b.network->address(0) == room.a.network->own_address());
    EXPECT_TRUE(room.a.network->own_address() != room.b.network->own_address());
    EXPECT_TRUE(!room.a.network->address(1).has_value()); // it does not hear itself

    // It is forgotten when it says nothing.
    room.a.time += 20'000'000;
    room.a.step();
    EXPECT_TRUE(!room.a.network->address(0).has_value());
}

void test_lost_datagrams() {
    Room room;
    room.meet();
    room.a.bad_radio = room.b.bad_radio = true;
    constexpr size_t kCount = 300;
    for (size_t i = 0; i < kCount; ++i) {
        room.a.network->send(0, text(i));
        room.b.network->send(0, text(i + 1'000));
    }
    EXPECT_TRUE(room.until([&] { return room.a.received.size() == kCount && room.b.received.size() == kCount; }));
    bool same = room.a.received.size() == kCount && room.b.received.size() == kCount;
    for (size_t i = 0; same && i < kCount; ++i) same = room.b.received[i] == text(i) && room.a.received[i] == text(i + 1'000);
    EXPECT_TRUE(same);
}

void test_program_starts_again() {
    Room room;
    room.meet();
    for (size_t i = 0; i < 100; ++i) room.a.network->send(0, text(i));
    EXPECT_TRUE(room.until([&] { return room.b.received.size() == 100u; }));
    room.b.network.reset();
    room.b.start(kSecondIp);
    room.a.received.clear();
    room.b.network->announce(Bytes{3}, true);
    EXPECT_TRUE(room.until([&] { return !room.a.received.empty(); }));
    room.b.received.clear();
    room.a.network->send(0, text(5));
    EXPECT_TRUE(room.until([&] { return !room.b.received.empty(); }));
    EXPECT_TRUE(room.b.received[0] == text(5));
}

/// One side was away for a while, so the other one starts anew with it, in the middle of its count.
void test_forgotten_by_one_side() {
    Room room;
    room.meet();
    for (size_t i = 0; i < 100; ++i) room.a.network->send(0, text(i));
    EXPECT_TRUE(room.until([&] { return room.b.received.size() == 100u; }));
    room.until([] { return false; }); // everything is confirmed
    room.b.time += 20'000'000;
    room.b.step();
    room.b.received.clear();
    for (size_t i = 0; i < 100; ++i) room.a.network->send(0, text(i));
    EXPECT_TRUE(room.until([&] { return room.b.received.size() == 100u; }));
    EXPECT_TRUE(!room.b.received.empty() && room.b.received[0] == text(0));
}

void test_strangers() {
    Computer a;
    a.start(kFirstIp, 0xffffffffu); // a network with nobody else in it
    const auto stranger = anypsp::HostSocket::datagrams(kSecondIp, kPort);
    EXPECT_TRUE(stranger != nullptr);
    if (!stranger) return;
    stranger->send_to(kFirstIp, kPort, Bytes(24, 0));
    stranger->send_to(kFirstIp, kPort, Bytes(3'000, 'A'));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    a.step();
    EXPECT_TRUE(a.received.empty() && !a.network->address(0).has_value());
}

} // namespace

void run_home_network_tests() {
    test_meeting();
    test_lost_datagrams();
    test_program_starts_again();
    test_forgotten_by_one_side();
    test_strangers();
}
