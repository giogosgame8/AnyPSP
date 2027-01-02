// The network between programs on one computer, and the messages of the ad hoc libraries.
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"
#include "runtime/host_sleep.hpp"
#include "runtime/local_network.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <deque>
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
    EXPECT_TRUE(message && message->place == a->station() && message->data == Bytes({1, 2, 3}));
    EXPECT_TRUE(!c->receive().has_value());

    a->send(b->station(), Bytes{});
    message = receive(*b);
    EXPECT_TRUE(message && message->data.empty());

    Bytes large(65'523); // more than fits in one datagram everywhere
    for (size_t i = 0; i < large.size(); ++i) large[i] = static_cast<uint8_t>(i * 7u + (i >> 8u));
    b->send_to_others(large);
    for (LocalNetwork* other : {a.get(), c.get()}) {
        message = receive(*other);
        EXPECT_TRUE(message && message->place == b->station() && message->data == large);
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

/// Calls functions of the libraries outside a running program.
struct Handlers {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    Handlers() {
        anypsp::prx::register_all_prx_modules(nids);
        ctx.mem = &mem;
        ctx.r[29] = 0x08F00000u;
    }
    uint32_t call(const char* library, const char* name, const std::vector<uint32_t>& arguments) {
        const auto entry = nids.lookup(library, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->handler);
        if (!entry || !entry->handler) return 0xffffffffu;
        for (size_t i = 0; i < arguments.size(); ++i) ctx.r[4 + i] = arguments[i];
        entry->handler(&ctx);
        return ctx.r[2];
    }
};

} // namespace

void test_groups() {
    using namespace anypsp::prx::adhoc;
    EXPECT_EQ(new_group(GroupName{}, GroupMode::Normal).channel, 11u); // Ridge Racer 2 overlooks others
    EXPECT_EQ(anypsp::prx::system_setting(2), 0u);

    Handlers handlers;
    for (const uint32_t chosen : {1u, 6u, 11u, 0u}) {
        handlers.call("sceUtility", "sceUtilitySetSystemParamInt", {2, chosen});
        EXPECT_EQ(new_group(GroupName{}, GroupMode::Normal).channel, chosen != 0u ? chosen : 11u);
    }
}

/// Another console, which says only what a test makes it say.
struct OtherConsole {
    struct Link : anypsp::ConsoleNetwork {
        std::shared_ptr<std::deque<Message>> arriving;
        std::shared_ptr<std::deque<Bytes>> sent;
        Address own_address() const override { return {2, 0, 0, 0, 0, 1}; }
        std::optional<Address> address(uint32_t place) const override {
            return place == 1u || place == 2u ? std::optional(Address{2, 0, 0, 0, 0, static_cast<uint8_t>(place + 1u)}) : std::nullopt;
        }
        void send(uint32_t, std::span<const uint8_t> message) override { sent->emplace_back(message.begin(), message.end()); }
        void send_to_others(std::span<const uint8_t> message) override { send(1, message); }
        void announce(std::span<const uint8_t>, bool) override {}
        std::optional<Message> receive() override {
            if (arriving->empty()) return std::nullopt;
            Message message = std::move(arriving->front());
            arriving->pop_front();
            return message;
        }
    };
    using Message = anypsp::ConsoleNetwork::Message;
    std::shared_ptr<std::deque<Message>> to_us = std::make_shared<std::deque<Message>>();
    std::shared_ptr<std::deque<Bytes>> from_us = std::make_shared<std::deque<Bytes>>();

    OtherConsole() {
        auto link = std::make_unique<Link>();
        link->arriving = to_us;
        link->sent = from_us;
        anypsp::prx::adhoc::use_network(std::move(link));
    }
    ~OtherConsole() { anypsp::prx::adhoc::use_network(nullptr); }

    /// `age` is the time since it was sent, or nothing for a console on another computer.
    void say(anypsp::prx::adhoc::Channel channel, const anypsp::prx::adhoc::Writer& message, std::optional<uint64_t> age = 0,
             uint32_t place = 1) {
        Bytes data{static_cast<uint8_t>(channel)};
        data.insert(data.end(), message.data().begin(), message.data().end());
        to_us->push_back({place, std::move(data), age});
    }
    /// Says that it is in this group, or in none.
    void beacon(const std::optional<anypsp::prx::adhoc::Group>& group, uint32_t place = 1) {
        using namespace anypsp::prx::adhoc;
        Writer message;
        message.number(uint8_t{0}).number(uint8_t{group.has_value()});
        if (group) message.bytes(group->name).bytes(group->id).number(group->channel).number(static_cast<uint8_t>(group->mode));
        message.number(uint8_t{0});
        say(Channel::Control, message, 10'000, place);
    }
};

/// Time passes only when a test says so, until the end of the test, however that comes.
struct TestClock {
    TestClock() { anypsp::host_clock_only_waits(); }
    ~TestClock() { anypsp::host_clock_resume(); }
};

void pass_time(uint64_t us) { anypsp::host_sleep_until_us(anypsp::host_now_us() + us); }

/// A console with one PDP socket and two others in its group.
struct Talk {
    static constexpr uint32_t kMac = 0x08900000u, kData = 0x08900100u, kLength = 0x08900200u;
    Handlers handlers;
    TestClock clock;
    OtherConsole other;
    uint32_t id = 0;

    Talk() {
        using namespace anypsp::prx::adhoc;
        const Group group = new_group(GroupName{'A'}, GroupMode::Normal);
        enter_group(group);
        for (const uint32_t place : {1u, 2u}) other.beacon(group, place);
        pass_time(50'000);
        pump(&handlers.ctx);
        EXPECT_EQ(peers().size(), size_t{2});
        write_mac(handlers.mem, kMac, local_mac());
        EXPECT_EQ(handlers.call("sceNetAdhoc", "sceNetAdhocInit", {}), 0u);
        id = handlers.call("sceNetAdhoc", "sceNetAdhocPdpCreate", {kMac, 0x100, 0x1000, 0});
        EXPECT_TRUE(id > 0u && id < 256u);
        pass_time(16'683);
    }
    ~Talk() {
        handlers.call("sceNetAdhoc", "sceNetAdhocTerm", {});
        anypsp::prx::adhoc::leave_group();
    }
    void send_to(uint32_t place) {
        anypsp::prx::adhoc::write_mac(handlers.mem, kMac, {2, 0, 0, 0, 0, static_cast<uint8_t>(place + 1u)});
        EXPECT_EQ(handlers.call("sceNetAdhoc", "sceNetAdhocPdpSend", {id, kMac, 0x200, kData, 4, 0, 1}), 0u);
    }
    void say(std::optional<uint64_t> age, uint32_t place = 1) {
        using namespace anypsp::prx::adhoc;
        other.say(Channel::Pdp, Writer().number(uint16_t{0x200}).number(uint16_t{0x100}).bytes(Bytes{1, 2}), age, place);
    }
    bool hear() {
        handlers.mem.write_u32(kLength, 16);
        const uint32_t result = handlers.call("sceNetAdhoc", "sceNetAdhocPdpRecv", {id, 0, 0, kData, kLength, 0, 1});
        EXPECT_TRUE(result == 0u || result == anypsp::prx::adhoc::kWouldBlock);
        return result == 0u;
    }
};

/// A message is 2 ms in the air.
void test_arriving() {
    Talk t;
    t.send_to(1);
    t.say(0);
    EXPECT_TRUE(!t.hear());
    pass_time(1'900);
    EXPECT_TRUE(!t.hear());
    pass_time(100);
    EXPECT_TRUE(t.hear());

    // What crosses ours was sent at the same time and is no later for it.
    pass_time(16'683);
    t.send_to(1);
    pass_time(3'000);
    t.say(3'000);
    EXPECT_TRUE(t.hear());

    // A send to one console does not hold up another, and the others' order stays.
    pass_time(16'683);
    t.send_to(1);
    t.say(0, 1);
    t.say(0, 2);
    EXPECT_TRUE(t.hear());
    EXPECT_TRUE(!t.hear());
    pass_time(2'000);
    EXPECT_TRUE(t.hear());

    // What the libraries send by themselves asks for no answer.
    pass_time(16'683);
    anypsp::prx::adhoc::send(anypsp::prx::adhoc::Channel::Matching, {2, 0, 0, 0, 0, 2}, anypsp::prx::adhoc::Writer());
    t.say(0);
    EXPECT_TRUE(t.hear());
}

/// Two games that send and then look once in each picture hear each other in every one, wherever in our picture the
/// other one starts its own.
void test_lockstep() {
    constexpr uint64_t kPicture = 16'683;
    for (const uint64_t ahead : {0u, 100u, 1'000u, 1'900u, 3'000u, 8'000u, 16'000u}) {
        Talk t;
        for (int picture = 0; picture < 10; ++picture) {
            // Ours goes out after the look, as the answer to what was heard.
            t.say(ahead);
            EXPECT_TRUE(t.hear());
            t.send_to(1);
            pass_time(kPicture);
        }
    }
    // Both send when their picture starts, and look 3 ms later.
    Talk t;
    for (int picture = 0; picture < 10; ++picture) {
        t.send_to(1);
        pass_time(3'000);
        t.say(3'000);
        EXPECT_TRUE(t.hear());
        pass_time(kPicture - 3'000);
    }
}

/// A console on another computer has another clock. Its message has been in the air since the last look at most.
void test_other_computer() {
    Talk t;
    t.say(std::nullopt);
    EXPECT_TRUE(t.hear()); // the last look was a picture ago
    t.say(std::nullopt);
    EXPECT_TRUE(!t.hear());
    pass_time(2'000);
    EXPECT_TRUE(t.hear());
    pass_time(16'683);
    t.send_to(1);
    t.say(std::nullopt);
    EXPECT_TRUE(!t.hear());
    pass_time(2'000);
    EXPECT_TRUE(t.hear());
}

/// A console stays on the list for a moment after it has left.
void test_leaving() {
    using namespace anypsp::prx::adhoc;
    Talk t;
    pass_time(100'000); // one that leaves at once stays for longer
    t.other.beacon(std::nullopt);
    pump(&t.handlers.ctx);
    pass_time(10'900);
    pump(&t.handlers.ctx);
    EXPECT_EQ(peers().size(), size_t{2});
    pass_time(100);
    pump(&t.handlers.ctx);
    EXPECT_EQ(peers().size(), size_t{1});
}

/// A connection to a console that has gone ends when a look, one in each interval since it was made, finds data that
/// waits for longer than count + 1 intervals.
void test_lost_connection() {
    using namespace anypsp::prx::adhoc;
    Handlers handlers;
    const TestClock clock;
    {
        OtherConsole other;
        const Group group = new_group(GroupName{'A'}, GroupMode::Normal);
        enter_group(group);
        other.beacon(group);
        pass_time(50'000);
        constexpr uint32_t kMac = 0x08900000u, kPeer = 0x08900010u, kData = 0x08900100u, kLength = 0x08900200u;
        write_mac(handlers.mem, kMac, local_mac());
        write_mac(handlers.mem, kPeer, Mac{2, 0, 0, 0, 0, 2});
        EXPECT_EQ(handlers.call("sceNetAdhoc", "sceNetAdhocInit", {}), 0u);
        const uint32_t id = handlers.call("sceNetAdhoc", "sceNetAdhocPtpOpen", {kMac, 0x100, kPeer, 0x200, 0x1000, 200'000, 2, 0});
        EXPECT_TRUE(id > 0u && id < 256u && !other.from_us->empty());
        if (other.from_us->empty()) return;
        // Channel, kind, both ports, the number of the connection.
        Reader opening(std::span<const uint8_t>(other.from_us->back()).subspan(1));
        EXPECT_EQ(opening.number<uint8_t>(), uint8_t{0});
        opening.number<uint32_t>();
        const auto connection = opening.number<uint32_t>();
        Writer opened;
        opened.number(uint8_t{1}).number(uint16_t{0x200}).number(uint16_t{0x100}).number(connection).number(uint32_t{0x1000});
        other.say(Channel::Ptp, opened);
        pass_time(5'000);
        EXPECT_EQ(handlers.call("sceNetAdhoc", "sceNetAdhocPtpConnect", {id, 0, 1}), 0u);
        other.beacon(std::nullopt);
        pass_time(150'000); // 50 ms before the first look

        handlers.mem.write_u32(kLength, 4);
        EXPECT_EQ(handlers.call("sceNetAdhoc", "sceNetAdhocPtpSend", {id, kData, kLength, 0, 1}), 0u);
        const auto state_after = [&](uint64_t us) {
            pass_time(us);
            return handlers.call("sceNetAdhoc", "sceNetAdhocPtpConnect", {id, 0, 1});
        };
        EXPECT_EQ(state_after(610'000), 0u); // too old, but nobody has looked
        EXPECT_EQ(state_after(35'000), 0u);
        EXPECT_EQ(state_after(10'000), 0x8041070cu);
        EXPECT_EQ(handlers.call("sceNetAdhoc", "sceNetAdhocTerm", {}), 0u);
        leave_group();
    }
}

/// Only the stack of the thread for events is checked: Ridge Racer 2 passes 0 for the other one.
void test_matching_stacks() {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    anypsp::prx::register_all_prx_modules(nids);
    ctx.mem = &mem;
    ctx.r[29] = 0x08F00000u;
    const auto call = [&](const char* name, const std::vector<uint32_t>& arguments) {
        const auto entry = nids.lookup("sceNetAdhocMatching", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->handler);
        if (!entry || !entry->handler) return 0xffffffffu;
        for (size_t i = 0; i < arguments.size(); ++i) ctx.r[4 + i] = arguments[i];
        entry->handler(&ctx);
        return ctx.r[2];
    };
    const auto start = [&](uint32_t id, uint32_t events, uint32_t input) { return call("sceNetAdhocMatchingStart", {id, 0x30, events, 0x30, input, 0, 0}); };
    EXPECT_EQ(call("sceNetAdhocMatchingInit", {0x8000}), 0u);
    const uint32_t id = call("sceNetAdhocMatchingCreate", {1, 8, 1, 0x4000, 1'000'000, 5'000'000, 5, 1'000'000});
    EXPECT_TRUE(id > 0u && id < 0x80000000u);
    EXPECT_EQ(start(id, 0, 0x2000), 0x80410815u);
    EXPECT_EQ(start(id, 0x4C00, 0), 0u);
    EXPECT_EQ(call("sceNetAdhocMatchingStop", {id}), 0u);
    EXPECT_EQ(call("sceNetAdhocMatchingDelete", {id}), 0u);
    EXPECT_EQ(call("sceNetAdhocMatchingTerm", {}), 0u);
}

void run_local_network_tests() {
    test_messages();
    test_places();
    test_reader();
    test_groups();
    test_arriving();
    test_lockstep();
    test_other_computer();
    test_leaving();
    test_lost_connection();
    test_matching_stacks();
}
