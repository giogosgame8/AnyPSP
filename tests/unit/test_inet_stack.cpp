// Sockets inside one console. pspautotests' net/inet recordings check the calls; here time is made up.
#include "libs/prx/sceNetInet/inet_stack.hpp"
#include "runtime/host_internet.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <functional>
#include <thread>
#include <vector>

namespace {

using namespace anypsp::prx::inet;
using Bytes = std::vector<uint8_t>;

struct Net {
    Stack stack;
    uint64_t now = 0;
    void pass(uint64_t us = 5'000) { stack.run(now += us); }

    int32_t listener(uint16_t port, int32_t backlog, int32_t type = 1) {
        const int32_t s = stack.open(2, type, 0);
        EXPECT_EQ(stack.bind(s, 2, {kLoopback, port}), 0);
        EXPECT_EQ(stack.listen(s, backlog), 0);
        return s;
    }
    int32_t client(uint16_t port, int32_t type = 1) {
        const int32_t s = stack.open(2, type, 0);
        EXPECT_EQ(stack.connect(s, 2, {kLoopback, port}), int32_t{-kInProgress});
        return s;
    }
    int32_t receive(int32_t s, uint32_t size, Bytes& data, uint32_t flags = 0) {
        Received received;
        const int32_t result = stack.receive(s, size, flags, received);
        data = received.data;
        return result;
    }
};

void test_addresses() {
    EXPECT_TRUE(parse_address("127.0.0.1") == kLoopback);
    EXPECT_TRUE(parse_address("0x7f.1") == kLoopback);
    EXPECT_TRUE(parse_address("010.0.0.1") == 0x08000001u);
    EXPECT_TRUE(parse_address("1.2.3 ") == 0x01020003u);
    EXPECT_TRUE(!parse_address("256.0.0.1") && !parse_address("1.2.3.") && !parse_address("") && !parse_address("1.2.3.4.5"));
    EXPECT_TRUE(!parse_address("1.16777216") && !parse_address("09.0.0.1"));
    EXPECT_TRUE(parse_dotted_address("192.168.1.20") == 0xc0a80114u);
    EXPECT_TRUE(!parse_dotted_address("1.2.3") && !parse_dotted_address("01.2.3.4") && !parse_dotted_address("1.2.3.4.5"));
}

void test_datagrams() {
    Net net;
    const int32_t a = net.stack.open(2, 2, 0), b = net.stack.open(2, 2, 0);
    EXPECT_EQ(net.stack.bind(b, 2, {0, 500}), 0);
    const Address to{kLoopback, 500};
    EXPECT_EQ(net.stack.send(a, Bytes{1, 2, 3}, &to), 3);
    EXPECT_TRUE(!net.stack.readable(b)); // it takes time
    EXPECT_TRUE(net.stack.next_event() > net.now && net.stack.next_event() < net.now + 1000u);
    net.pass();
    EXPECT_EQ(net.stack.next_event(), UINT64_MAX);
    Received received;
    EXPECT_EQ(net.stack.receive(b, 2, 0, received), 2);
    EXPECT_TRUE(received.truncated && received.data == Bytes({1, 2}));
    Address source;
    EXPECT_EQ(net.stack.local_address(a, source), 0);
    EXPECT_TRUE(received.from && received.from->ip == kLoopback && received.from->port == source.port);
    EXPECT_TRUE(!net.stack.readable(b)); // the third byte is lost

    // What does not fit is lost as well.
    const uint32_t small[] = {100};
    EXPECT_EQ(net.stack.set_option(b, kLevelSocket, kReceiveBuffer, small), 0);
    EXPECT_EQ(net.stack.send(a, Bytes(60), &to), 60);
    EXPECT_EQ(net.stack.send(a, Bytes(60), &to), 60);
    net.pass();
    Bytes data;
    EXPECT_EQ(net.receive(b, 100, data), 60);
    EXPECT_EQ(net.receive(b, 100, data), int32_t{-kWouldBlock});
    const Address elsewhere{0x08080808u, 500};
    EXPECT_EQ(net.stack.send(a, Bytes(1), &elsewhere), int32_t{-kUnreachable});
}

void test_connection() {
    Net net;
    const int32_t listener = net.listener(600, 1), client = net.client(600);
    EXPECT_EQ(net.stack.connect_result(client), int32_t{-kWouldBlock});
    // Everything between them takes place even when nobody looks for a long time.
    net.pass(1'000'000);
    EXPECT_EQ(net.stack.connect_result(client), 0);
    Address from, local;
    const int32_t server = net.stack.accept(listener, &from);
    EXPECT_TRUE(server > 0);
    EXPECT_EQ(net.stack.local_address(client, local), 0);
    EXPECT_TRUE(from == local);

    // More than both buffers hold, in the right order.
    Bytes sent, got;
    for (int round = 0; round < 200 && got.size() < 100'000; ++round) {
        Bytes part(3'000);
        for (size_t i = 0; i < part.size(); ++i) part[i] = static_cast<uint8_t>((sent.size() + i) * 7u + ((sent.size() + i) >> 8u));
        if (sent.size() < 100'000) {
            const int32_t taken = net.stack.send(client, part, nullptr);
            if (taken > 0) sent.insert(sent.end(), part.begin(), part.begin() + taken);
            else EXPECT_EQ(taken, int32_t{-kWouldBlock});
        }
        net.pass(300);
        Bytes data;
        if (round % 3 == 0 && net.receive(server, 5'000, data) > 0) got.insert(got.end(), data.begin(), data.end());
    }
    EXPECT_TRUE(got.size() >= 100'000 && std::equal(got.begin(), got.end(), sent.begin()));

    // What was sent before closing still arrives.
    Bytes data;
    while (net.receive(server, 50'000, data) > 0) net.pass();
    EXPECT_EQ(net.stack.send(client, Bytes{9, 8}, nullptr), 2);
    EXPECT_EQ(net.stack.close(client), 0);
    net.pass();
    EXPECT_EQ(net.receive(server, 10, data), 2);
    EXPECT_EQ(net.receive(server, 10, data), 0);
    EXPECT_EQ(net.stack.send(server, Bytes{1}, nullptr), 1);
    net.pass();
    EXPECT_EQ(net.stack.send(server, Bytes{1}, nullptr), int32_t{-kBrokenPipe});
    EXPECT_EQ(net.stack.close(server), 0);
    EXPECT_EQ(net.stack.close(listener), 0);
    net.pass();
    EXPECT_EQ(net.stack.statuses(Type::Stream).size(), size_t{0});
}

void test_connection_ends() {
    Net net;
    const int32_t listener = net.listener(700, 1);
    const int32_t a = net.client(700), b = net.client(700), c = net.client(700);
    net.pass();
    // Two wait at the listener; the third believes that it is connected.
    for (const int32_t s : {a, b, c}) EXPECT_EQ(net.stack.connect_result(s), 0);
    EXPECT_TRUE(net.stack.accept(listener, nullptr) > 0);
    EXPECT_TRUE(net.stack.accept(listener, nullptr) > 0);
    EXPECT_EQ(net.stack.accept(listener, nullptr), int32_t{-kWouldBlock});
    EXPECT_EQ(net.stack.send(c, Bytes{5}, nullptr), 1); // now there is room for it
    net.pass();
    const int32_t third = net.stack.accept(listener, nullptr);
    Bytes data;
    EXPECT_TRUE(third > 0 && net.receive(third, 10, data) == 1 && data == Bytes{5});

    // Closing the listener ends those that nobody accepted.
    const int32_t d = net.client(700);
    net.pass();
    EXPECT_EQ(net.stack.close(listener), 0);
    net.pass();
    EXPECT_EQ(net.receive(d, 10, data), int32_t{-kReset});
    const int32_t e = net.client(700);
    net.pass();
    EXPECT_EQ(net.stack.connect_result(e), int32_t{-kRefused});

    // A listener of the other kind never answers, and in the end nobody waits any more.
    net.listener(701, 1, 10);
    const int32_t f = net.client(701);
    net.pass(1'000'000);
    EXPECT_EQ(net.stack.connect_result(f), int32_t{-kWouldBlock});
    net.pass(80'000'000);
    EXPECT_EQ(net.stack.connect_result(f), int32_t{-kTimedOut});
}

void test_messages_on_a_connection() {
    Net net;
    const int32_t listener = net.listener(800, 1, 10), client = net.client(800, 10);
    net.pass();
    const int32_t server = net.stack.accept(listener, nullptr);
    EXPECT_EQ(net.stack.send(client, Bytes(10, 1), nullptr), 10);
    EXPECT_EQ(net.stack.send(client, Bytes(20, 2), nullptr), 20);
    net.pass();
    Bytes data;
    EXPECT_EQ(net.receive(server, 100, data), 10);
    EXPECT_EQ(net.receive(server, 5, data), 5);
    EXPECT_EQ(net.receive(server, 100, data), 15);
    EXPECT_EQ(net.receive(server, 100, data), int32_t{-kWouldBlock});
}

/// Other computers, which are all this one: 10.0.0.1 stands for 127.0.0.1.
struct Outside : Net {
    static constexpr uint32_t kOwn = 0x0a000005, kOther = 0x0a000001;
    Outside() { stack.set_outside(kOwn, true); }
    bool until(const std::function<bool()>& done) {
        for (int i = 0; i < 3'000; ++i) {
            pass(1'000);
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

void test_connecting_to_other_computers() {
    Outside net;
    const auto listener = anypsp::HostSocket::listener(kLoopback, 0);
    EXPECT_TRUE(listener != nullptr);
    if (!listener) return;
    const int32_t s = net.stack.open(2, 1, 0);
    EXPECT_EQ(net.stack.connect(s, 2, {Outside::kOther, listener->port()}), int32_t{-kInProgress});
    std::unique_ptr<anypsp::HostSocket> other;
    uint32_t ip = 0;
    uint16_t port = 0;
    EXPECT_TRUE(net.until([&] { return other || (other = listener->accept(ip, port)) != nullptr; }));
    EXPECT_TRUE(net.until([&] { return net.stack.connect_result(s) == 0; }));
    if (!other) return;
    Address peer;
    EXPECT_EQ(net.stack.peer_address(s, peer), 0);
    EXPECT_TRUE(peer.ip == Outside::kOther);

    const Bytes text(20'000, 7);
    size_t sent = 0;
    Bytes got;
    EXPECT_TRUE(net.until([&] {
        if (sent < text.size()) {
            const int32_t n = net.stack.send(s, std::span(text).subspan(sent), nullptr);
            if (n > 0) sent += static_cast<size_t>(n);
        }
        Bytes piece;
        if (other->receive(4'096, piece) == anypsp::HostSocket::Status::Ok) got.insert(got.end(), piece.begin(), piece.end());
        return got.size() == text.size();
    }));
    EXPECT_TRUE(got == text);

    size_t taken = 0;
    const Bytes answer{1, 2, 3};
    EXPECT_TRUE(other->send(answer, taken) == anypsp::HostSocket::Status::Ok);
    EXPECT_TRUE(net.until([&] { return net.stack.readable(s); }));
    Bytes data;
    EXPECT_EQ(net.receive(s, 100, data), 3);
    EXPECT_TRUE(data == answer);
    other.reset();
    EXPECT_TRUE(net.until([&] { return net.stack.readable(s); }));
    EXPECT_EQ(net.receive(s, 100, data), 0);
}

void test_other_computers_connect() {
    Outside net;
    const int32_t s = net.stack.open(2, 1, 0);
    // A port that is free now.
    const uint16_t port = anypsp::HostSocket::listener(kLoopback, 0)->port();
    EXPECT_EQ(net.stack.bind(s, 2, {0, port}), 0);
    EXPECT_EQ(net.stack.listen(s, 2), 0);
    net.pass();
    const auto other = anypsp::HostSocket::connect(kLoopbackNetwork | 5u, port, kLoopback);
    EXPECT_TRUE(net.until([&] { return net.stack.readable(s); }));
    Address from;
    const int32_t child = net.stack.accept(s, &from);
    EXPECT_TRUE(child > 0);
    EXPECT_TRUE(from.ip == Outside::kOther);
    size_t sent = 0;
    if (other) other->send(Bytes{5, 6}, sent);
    EXPECT_TRUE(net.until([&] { return net.stack.readable(child); }));
    Bytes data;
    EXPECT_EQ(net.receive(child, 100, data), 2);
}

void test_datagrams_to_other_computers() {
    Outside net;
    const auto other = anypsp::HostSocket::datagrams(kLoopback, 0);
    const int32_t s = net.stack.open(2, 2, 0);
    const Address to{Outside::kOther, other->port()};
    EXPECT_EQ(net.stack.send(s, Bytes{9, 8, 7}, &to), 3);
    uint32_t ip = 0;
    uint16_t port = 0;
    Bytes data;
    EXPECT_TRUE(net.until([&] { return other->receive_from(ip, port, data) == anypsp::HostSocket::Status::Ok; }));
    EXPECT_TRUE(data == Bytes({9, 8, 7}));
    EXPECT_TRUE(other->send_to(ip, port, Bytes{1}) == anypsp::HostSocket::Status::Ok);
    EXPECT_TRUE(net.until([&] { return net.stack.readable(s); }));
    EXPECT_EQ(net.receive(s, 100, data), 1);

    // To all, only when the program has said that it wants to.
    const Address all{0xffffffffu, 9};
    EXPECT_EQ(net.stack.send(s, Bytes{1}, &all), int32_t{-kNotAllowed});
    // The console's own address stays inside.
    const Address own{Outside::kOwn, 4'000};
    const int32_t inside = net.stack.open(2, 2, 0);
    EXPECT_EQ(net.stack.bind(inside, 2, own), 0);
    EXPECT_EQ(net.stack.send(s, Bytes{4}, &own), 1);
    net.pass();
    EXPECT_TRUE(net.stack.readable(inside));
}

void test_leaving_the_network() {
    Outside net;
    const auto listener = anypsp::HostSocket::listener(kLoopback, 0);
    const int32_t s = net.stack.open(2, 1, 0);
    EXPECT_EQ(net.stack.connect(s, 2, {Outside::kOther, listener->port()}), int32_t{-kInProgress});
    EXPECT_TRUE(net.until([&] { return net.stack.connect_result(s) == 0; }));
    net.stack.set_outside(0);
    Bytes data;
    EXPECT_EQ(net.receive(s, 10, data), int32_t{-kReset});
    const int32_t t = net.stack.open(2, 1, 0);
    EXPECT_EQ(net.stack.connect(t, 2, {Outside::kOther, 80}), int32_t{-kUnreachable});
}

} // namespace

void run_inet_stack_tests() {
    test_addresses();
    test_datagrams();
    test_connection();
    test_connection_ends();
    test_messages_on_a_connection();
    test_connecting_to_other_computers();
    test_other_computers_connect();
    test_datagrams_to_other_computers();
    test_leaving_the_network();
}
