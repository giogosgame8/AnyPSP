// The network between programs on one computer, and the messages of the ad hoc libraries.
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "runtime/local_network.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <memory>
#include <thread>
#include <vector>

namespace {

using anypsp::LocalNetwork;
using Bytes = std::vector<uint8_t>;

constexpr uint16_t kFirstPort = 28400; // not the one that games use

/// Messages between two sockets are not always there at once.
std::optional<LocalNetwork::Message> receive(LocalNetwork& network) {
    for (int i = 0; i < 1000; ++i) {
        if (auto message = network.receive()) return message;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::nullopt;
}

void test_messages() {
    const auto a = LocalNetwork::join(kFirstPort), b = LocalNetwork::join(kFirstPort), c = LocalNetwork::join(kFirstPort);
    EXPECT_TRUE(a && b && c);
    if (!a || !b || !c) return;
    EXPECT_TRUE(a->station() != b->station() && b->station() != c->station() && a->station() != c->station());
    EXPECT_TRUE(!a->receive().has_value());

    a->send(b->station(), Bytes{1, 2, 3});
    auto message = receive(*b);
    EXPECT_TRUE(message && message->station == a->station() && message->data == Bytes({1, 2, 3}));
    EXPECT_TRUE(!c->receive().has_value());

    a->send(b->station(), Bytes{});
    message = receive(*b);
    EXPECT_TRUE(message && message->data.empty());

    Bytes large(65'523); // more than fits in one datagram everywhere
    for (size_t i = 0; i < large.size(); ++i) large[i] = static_cast<uint8_t>(i * 7u + (i >> 8u));
    b->send_to_others(large);
    for (LocalNetwork* other : {a.get(), c.get()}) {
        message = receive(*other);
        EXPECT_TRUE(message && message->station == b->station() && message->data == large);
    }
    EXPECT_TRUE(!b->receive().has_value()); // not to itself
}

void test_places() {
    std::vector<std::unique_ptr<LocalNetwork>> all;
    while (auto network = LocalNetwork::join(kFirstPort + 100)) all.push_back(std::move(network));
    EXPECT_EQ(all.size(), size_t{LocalNetwork::kStations});
    if (all.size() != LocalNetwork::kStations) return;
    // A message to a program that has ended does no harm, and its place is free again.
    all[3].reset();
    all[0]->send(3, Bytes{1});
    EXPECT_TRUE(!all[0]->receive().has_value());
    all[3] = LocalNetwork::join(kFirstPort + 100);
    EXPECT_TRUE(all[3] && all[3]->station() == 3u);
    EXPECT_TRUE(LocalNetwork::join(0) == nullptr);
    EXPECT_TRUE(LocalNetwork::join(0xffff) == nullptr);
}

void test_reader() {
    using namespace anypsp::prx::adhoc;
    Writer writer;
    writer.number(uint8_t{0xfe}).number(uint16_t{0x1234}).number(uint64_t{0x1122334455667788u}).bytes(kBroadcast).number(uint32_t{7});
    Reader reader(writer.data());
    EXPECT_EQ(reader.number<uint8_t>(), uint8_t{0xfe});
    EXPECT_EQ(reader.number<uint16_t>(), uint16_t{0x1234});
    EXPECT_EQ(reader.number<uint64_t>(), uint64_t{0x1122334455667788u});
    EXPECT_TRUE(reader.array<6>() == kBroadcast);
    EXPECT_TRUE(reader.ok());
    EXPECT_EQ(reader.number<uint64_t>(), uint64_t{0}); // only 4 bytes are left
    EXPECT_TRUE(!reader.ok());
    EXPECT_TRUE(reader.rest().empty());
}

} // namespace

void run_local_network_tests() {
    test_messages();
    test_places();
    test_reader();
}
