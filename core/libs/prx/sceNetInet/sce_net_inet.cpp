#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "libs/prx/sceNetInet/inet_stack.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_internet.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <string>

// The calls of sceNetInet: arguments, waiting and errors. The sockets are in inet_stack.cpp.

namespace anypsp::prx::inet {
namespace {

constexpr uint32_t kAddressSize = 16;
constexpr uint32_t kLongestList = 1024;       // parts of a message
constexpr uint32_t kDescriptors = 256;        // of a set
constexpr char kFlagName[] = "SceNetInet";
constexpr uint32_t kNoThreadInfo = 0x80410001u, kNoThreadInfoPsp = 0x80010001u, kStackTooSmall = 0x80410005u;

struct Thread {
    int32_t error = 0;
    uint32_t aborts = 0;
};

Stack g_stack;
std::map<uint32_t, Thread> g_threads;
uint32_t g_flag = 0;

uint32_t arg(const CpuContext* ctx, uint32_t index) { return ctx->r[4 + index]; }
int32_t number_arg(const CpuContext* ctx, uint32_t index) { return static_cast<int32_t>(ctx->r[4 + index]); }

/// A thread with 4 KiB of stack gets this error instead of a socket, one with 16 KiB does not.
/// Where between them the limit lies is not known.
bool stack_too_small(CpuContext* ctx) { return guest_runtime_active() && current_thread_stack_left(ctx) < 0x1000u; }

uint32_t change_flag() {
    if (g_flag == 0 || !kernel_flag_exists(g_flag, kFlagName)) g_flag = create_kernel_flag(kFlagName, 0);
    return g_flag;
}

/// Lets due messages arrive and wakes the threads that wait. Others may run.
void update(CpuContext* ctx) {
    g_stack.run(host_now_us());
    if (g_stack.take_changed() && guest_runtime_active()) change_kernel_flag(ctx, change_flag(), 1u);
}

void finish(CpuContext* ctx, int32_t result) {
    update(ctx);
    if (stack_too_small(ctx)) { ctx->r[2] = 0xffffffffu; return; }
    g_threads[current_thread_id()].error = result < 0 ? -result : 0;
    ctx->r[2] = result < 0 ? 0xffffffffu : static_cast<uint32_t>(result);
}

/// Calls `attempt` until it returns something else than -kWouldBlock. A `timeout_us` of 0 means
/// for ever. `socket` is one whose abort ends the wait, or 0.
int32_t wait_for(CpuContext* ctx, bool blocking, uint64_t timeout_us, int32_t socket, const std::function<int32_t()>& attempt) {
    update(ctx);
    int32_t result = attempt();
    if (result != -kWouldBlock || !blocking || !guest_runtime_active() || guest_wait_error() != 0) return result;
    const uint64_t start = host_now_us();
    const uint32_t thread = current_thread_id();
    const uint32_t thread_aborts = g_threads[thread].aborts, socket_aborts = g_stack.aborts(socket);
    for (;;) {
        change_kernel_flag(ctx, change_flag(), 0u);
        update(ctx);
        result = attempt();
        if (result != -kWouldBlock) return result;
        if (g_threads[thread].aborts != thread_aborts || g_stack.aborts(socket) != socket_aborts) return -kInterrupted;
        const uint64_t now = host_now_us();
        uint64_t wait = 1'000'000;
        if (timeout_us != 0) {
            if (now - start >= timeout_us) return result;
            wait = std::min(wait, timeout_us - (now - start));
        }
        if (const uint64_t next = g_stack.next_event(); next != UINT64_MAX) wait = std::min(wait, next > now ? next - now : 1u);
        wait_kernel_flag(ctx, change_flag(), 1u, static_cast<uint32_t>(wait), false);
    }
}

// ---- Addresses

struct GuestAddress {
    uint8_t family = 0;
    Address address;
};

/// Returns 0 or an error.
int32_t read_address(CpuContext* ctx, uint32_t at, uint32_t size, GuestAddress& result) {
    if (size != kAddressSize) return -kInvalid;
    if (at == 0) return -kBadPointer;
    uint8_t bytes[kAddressSize]{};
    ctx->mem->read_block(at, bytes, sizeof(bytes));
    result.family = bytes[1];
    result.address.port = static_cast<uint16_t>(bytes[2] << 8u | bytes[3]);
    result.address.ip = uint32_t{bytes[4]} << 24u | uint32_t{bytes[5]} << 16u | uint32_t{bytes[6]} << 8u | bytes[7];
    return 0;
}

/// Writes as much of the address as there is room for and returns its size.
uint32_t write_address(CpuContext* ctx, uint32_t at, uint32_t room, const Address& address) {
    const uint8_t bytes[kAddressSize] = {
        kAddressSize, 2, static_cast<uint8_t>(address.port >> 8u), static_cast<uint8_t>(address.port),
        static_cast<uint8_t>(address.ip >> 24u), static_cast<uint8_t>(address.ip >> 16u),
        static_cast<uint8_t>(address.ip >> 8u), static_cast<uint8_t>(address.ip)};
    const uint32_t size = std::min(room, kAddressSize);
    if (size != 0) ctx->mem->write_block(at, bytes, size);
    return size;
}
void write_address_and_size(CpuContext* ctx, uint32_t at, uint32_t size_at, const Address& address) {
    if (at == 0 || size_at == 0) return;
    ctx->mem->write_u32(size_at, write_address(ctx, at, ctx->mem->read_u32(size_at), address));
}

uint32_t swapped(uint32_t v) { return v >> 24u | (v >> 8u & 0xff00u) | (v << 8u & 0xff0000u) | v << 24u; }

std::string read_text(CpuContext* ctx, uint32_t at) {
    std::string text;
    for (uint32_t i = 0; at != 0 && i < 256u; ++i) {
        const uint8_t c = ctx->mem->read_u8(at + i);
        if (c == 0) break;
        text.push_back(static_cast<char>(c));
    }
    return text;
}

void sceNetInetInetAddr(CpuContext* ctx) {
    const auto address = parse_address(read_text(ctx, arg(ctx, 0)).c_str());
    ctx->r[2] = address ? swapped(*address) : 0xffffffffu;
}

void sceNetInetInetAton(CpuContext* ctx) {
    const auto address = parse_address(read_text(ctx, arg(ctx, 0)).c_str());
    if (address && arg(ctx, 1) != 0) ctx->mem->write_u32(arg(ctx, 1), swapped(*address));
    ctx->r[2] = address ? 1u : 0u;
}

void sceNetInetInetPton(CpuContext* ctx) {
    if (arg(ctx, 0) != 2u) { finish(ctx, -kBadFamily); return; }
    const auto address = parse_dotted_address(read_text(ctx, arg(ctx, 1)).c_str());
    if (address && arg(ctx, 2) != 0) ctx->mem->write_u32(arg(ctx, 2), swapped(*address));
    ctx->r[2] = address ? 1u : 0u;
}

void sceNetInetInetNtop(CpuContext* ctx) {
    const uint32_t from = arg(ctx, 1), to = arg(ctx, 2), size = arg(ctx, 3);
    int32_t error = 0;
    if (arg(ctx, 0) != 2u) {
        error = -kBadFamily;
    } else {
        std::string text;
        for (uint32_t i = 0; i < 4u; ++i) text += (i != 0 ? "." : "") + std::to_string(ctx->mem->read_u8(from + i));
        if (size < text.size() + 1u) error = -kNoSpace;
        else ctx->mem->write_block(to, text.c_str(), static_cast<uint32_t>(text.size()) + 1u);
    }
    if (error != 0) finish(ctx, error);
    ctx->r[2] = error != 0 ? 0u : to;
}

// ---- Sockets

void sceNetInetInit(CpuContext* ctx) {
    g_stack.clear();
    ctx->r[2] = 0;
}

void sceNetInetTerm(CpuContext* ctx) {
    g_stack.clear();
    update(ctx);
    ctx->r[2] = 0;
}

void sceNetInetGetErrno(CpuContext* ctx) {
    if (stack_too_small(ctx)) { ctx->r[2] = kStackTooSmall; return; }
    const auto it = g_threads.find(current_thread_id());
    ctx->r[2] = it != g_threads.end() ? static_cast<uint32_t>(it->second.error) : kNoThreadInfo;
}

void sceNetInetGetPspError(CpuContext* ctx) {
    if (stack_too_small(ctx)) { ctx->r[2] = kStackTooSmall; return; }
    const auto it = g_threads.find(current_thread_id());
    if (it == g_threads.end()) { ctx->r[2] = kNoThreadInfoPsp; return; }
    ctx->r[2] = it->second.error != 0 ? 0x80010000u | static_cast<uint32_t>(it->second.error) : 0u;
}

void sceNetInetSocket(CpuContext* ctx) {
    if (stack_too_small(ctx)) { ctx->r[2] = 0xffffffffu; return; }
    finish(ctx, g_stack.open(number_arg(ctx, 0), number_arg(ctx, 1), number_arg(ctx, 2)));
}

void sceNetInetClose(CpuContext* ctx) {
    update(ctx);
    finish(ctx, g_stack.close(number_arg(ctx, 0)));
}
void sceNetInetCloseWithRST(CpuContext* ctx) {
    update(ctx);
    finish(ctx, g_stack.close(number_arg(ctx, 0), true));
}

void sceNetInetSocketAbort(CpuContext* ctx) { finish(ctx, g_stack.abort(number_arg(ctx, 0))); }

void sceNetInetBind(CpuContext* ctx) {
    GuestAddress address;
    int32_t result = g_stack.exists(number_arg(ctx, 0)) ? read_address(ctx, arg(ctx, 1), arg(ctx, 2), address) : -kBadDescriptor;
    if (result == 0) result = g_stack.bind(number_arg(ctx, 0), address.family, address.address);
    finish(ctx, result);
}

void sceNetInetListen(CpuContext* ctx) { finish(ctx, g_stack.listen(number_arg(ctx, 0), number_arg(ctx, 1))); }

void sceNetInetAccept(CpuContext* ctx) {
    const int32_t socket = number_arg(ctx, 0);
    const uint32_t to = arg(ctx, 1), size = arg(ctx, 2);
    Address from;
    const int32_t result = wait_for(ctx, !g_stack.non_blocking(socket), g_stack.receive_timeout(socket), socket,
                                    [&] { return g_stack.accept(socket, &from); });
    if (result >= 0) write_address_and_size(ctx, to, size, from);
    finish(ctx, result);
}

void sceNetInetConnect(CpuContext* ctx) {
    const int32_t socket = number_arg(ctx, 0);
    GuestAddress address;
    update(ctx);
    int32_t result = g_stack.exists(socket) ? read_address(ctx, arg(ctx, 1), arg(ctx, 2), address) : -kBadDescriptor;
    if (result == 0) result = g_stack.connect(socket, address.family, address.address);
    if (result == -kInProgress && !g_stack.non_blocking(socket)) {
        result = wait_for(ctx, true, 0, socket, [&] { return g_stack.connect_result(socket); });
        if (result == -kWouldBlock) result = -kInProgress; // waiting is not allowed here
    }
    finish(ctx, result);
}

void sceNetInetShutdown(CpuContext* ctx) {
    update(ctx);
    finish(ctx, g_stack.shutdown(number_arg(ctx, 0), number_arg(ctx, 1)));
}

/// Sends all of the data unless the socket does not wait.
int32_t send_data(CpuContext* ctx, int32_t socket, std::span<const uint8_t> data, uint32_t flags, const Address* to) {
    const bool blocking = !g_stack.non_blocking(socket) && (flags & kDontWait) == 0;
    size_t sent = 0;
    const int32_t result = wait_for(ctx, blocking, g_stack.send_timeout(socket), socket, [&] {
        const int32_t part = g_stack.send(socket, data.subspan(sent), to);
        if (part < 0) return part;
        sent += static_cast<size_t>(part);
        return sent < data.size() ? int32_t{-kWouldBlock} : 0;
    });
    if (result == 0 || (sent != 0 && (result == -kWouldBlock || result == -kInterrupted))) return static_cast<int32_t>(sent);
    return result;
}

/// Reads the data of a program, but no more than can matter.
std::vector<uint8_t> read_data(CpuContext* ctx, uint32_t at, uint32_t size) {
    std::vector<uint8_t> data(size);
    if (size != 0) ctx->mem->read_block(at, data.data(), size);
    return data;
}

void send_from(CpuContext* ctx, int32_t socket, uint32_t data, uint32_t size, uint32_t flags, uint32_t to, uint32_t to_size) {
    if (!g_stack.exists(socket)) { finish(ctx, -kBadDescriptor); return; }
    if (static_cast<int32_t>(size) < 0) { finish(ctx, -kInvalid); return; }
    GuestAddress address;
    if (to != 0)
        if (const int32_t error = read_address(ctx, to, to_size, address)) { finish(ctx, error); return; }
    if (g_stack.keeps_messages(socket)) size = std::min(size, g_stack.send_buffer(socket) + 1u); // is too long either way
    if (size != 0 && (data == 0 || !ctx->mem->device_ptr(data, size))) { finish(ctx, -kBadPointer); return; }
    finish(ctx, send_data(ctx, socket, read_data(ctx, data, size), flags, to != 0 ? &address.address : nullptr));
}

void sceNetInetSend(CpuContext* ctx) { send_from(ctx, number_arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), 0, 0); }
void sceNetInetSendto(CpuContext* ctx) {
    send_from(ctx, number_arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4), arg(ctx, 5));
}

int32_t receive_data(CpuContext* ctx, int32_t socket, uint32_t size, uint32_t flags, Received& received) {
    const bool blocking = !g_stack.non_blocking(socket) && (flags & kDontWait) == 0;
    return wait_for(ctx, blocking, g_stack.receive_timeout(socket), socket,
                    [&] { return g_stack.receive(socket, size, flags, received); });
}

void receive_to(CpuContext* ctx, int32_t socket, uint32_t data, uint32_t size, uint32_t flags, uint32_t from, uint32_t from_size) {
    if (!g_stack.exists(socket)) { finish(ctx, -kBadDescriptor); return; }
    if (static_cast<int32_t>(size) < 0) { finish(ctx, -kInvalid); return; }
    Received received;
    const int32_t result = receive_data(ctx, socket, size, flags, received);
    if (result > 0) ctx->mem->write_block(data, received.data.data(), static_cast<uint32_t>(result));
    if (result >= 0) {
        if (received.from) write_address_and_size(ctx, from, from_size, *received.from);
        else if (from != 0 && from_size != 0) ctx->mem->write_u32(from_size, 0); // connections name nobody
    }
    finish(ctx, result);
}

void sceNetInetRecv(CpuContext* ctx) { receive_to(ctx, number_arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), 0, 0); }
void sceNetInetRecvfrom(CpuContext* ctx) {
    receive_to(ctx, number_arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4), arg(ctx, 5));
}

/// Seven words: address, its size, list of parts, their number, control data, its size, flags.
struct Message {
    uint32_t name = 0, name_size = 0, parts = 0, count = 0, control = 0, control_size = 0, flags = 0;
};
Message read_message(CpuContext* ctx, uint32_t at) {
    const auto word = [&](uint32_t i) { return ctx->mem->read_u32(at + 4u * i); };
    return {word(0), word(1), word(2), word(3), word(4), word(5), word(6)};
}

/// The address and size of each part, or nothing when they make no sense.
std::optional<std::vector<std::pair<uint32_t, uint32_t>>> read_parts(CpuContext* ctx, const Message& message) {
    std::vector<std::pair<uint32_t, uint32_t>> parts;
    if (message.count > kLongestList) return std::nullopt;
    uint64_t total = 0;
    for (uint32_t i = 0; i < message.count; ++i) {
        parts.emplace_back(ctx->mem->read_u32(message.parts + 8u * i), ctx->mem->read_u32(message.parts + 8u * i + 4u));
        total += parts.back().second;
    }
    if (total > 0x7fffffffu) return std::nullopt;
    return parts;
}

void sceNetInetSendmsg(CpuContext* ctx) {
    const int32_t socket = number_arg(ctx, 0);
    if (!g_stack.exists(socket)) { finish(ctx, -kBadDescriptor); return; }
    if (arg(ctx, 1) == 0) { finish(ctx, -kBadPointer); return; }
    const Message message = read_message(ctx, arg(ctx, 1));
    GuestAddress address;
    if (message.name != 0)
        if (const int32_t error = read_address(ctx, message.name, message.name_size, address)) { finish(ctx, error); return; }
    const auto parts = read_parts(ctx, message);
    if (!parts || (message.control != 0 && message.control_size != 0)) { finish(ctx, -kInvalid); return; }
    std::vector<uint8_t> data;
    for (const auto& [at, size] : *parts) {
        if (size != 0 && (at == 0 || !ctx->mem->device_ptr(at, size))) { finish(ctx, -kBadPointer); return; }
        const auto part = read_data(ctx, at, size);
        data.insert(data.end(), part.begin(), part.end());
    }
    finish(ctx, send_data(ctx, socket, data, arg(ctx, 2), message.name != 0 ? &address.address : nullptr));
}

void sceNetInetRecvmsg(CpuContext* ctx) {
    const int32_t socket = number_arg(ctx, 0);
    const uint32_t at = arg(ctx, 1);
    if (!g_stack.exists(socket)) { finish(ctx, -kBadDescriptor); return; }
    if (at == 0) { finish(ctx, -kBadPointer); return; }
    const Message message = read_message(ctx, at);
    const auto parts = read_parts(ctx, message);
    if (!parts) { finish(ctx, -kInvalid); return; }
    uint32_t size = 0;
    for (const auto& part : *parts) size += part.second;
    Received received;
    const int32_t result = receive_data(ctx, socket, size, arg(ctx, 2), received);
    if (result >= 0) {
        uint32_t done = 0;
        for (const auto& [to, room] : *parts) {
            const uint32_t here = std::min(room, static_cast<uint32_t>(result) - done);
            if (here != 0) ctx->mem->write_block(to, received.data.data() + done, here);
            done += here;
        }
        if (message.name != 0)
            ctx->mem->write_u32(at + 4u, received.from ? write_address(ctx, message.name, message.name_size, *received.from) : 0u);
        ctx->mem->write_u32(at + 20u, 0);
        ctx->mem->write_u32(at + 24u, received.truncated ? 0x10u : 0u);
    }
    finish(ctx, result);
}

void sceNetInetGetsockname(CpuContext* ctx) {
    Address address;
    const int32_t result = g_stack.local_address(number_arg(ctx, 0), address);
    if (result == 0) write_address_and_size(ctx, arg(ctx, 1), arg(ctx, 2), address);
    finish(ctx, result);
}
void sceNetInetGetpeername(CpuContext* ctx) {
    update(ctx);
    Address address;
    const int32_t result = g_stack.peer_address(number_arg(ctx, 0), address);
    if (result == 0) write_address_and_size(ctx, arg(ctx, 1), arg(ctx, 2), address);
    finish(ctx, result);
}

void sceNetInetSetsockopt(CpuContext* ctx) {
    const uint32_t from = arg(ctx, 3), size = arg(ctx, 4);
    std::vector<uint32_t> value;
    for (uint32_t i = 0; from != 0 && i < std::min(size / 4u, 2u); ++i) value.push_back(ctx->mem->read_u32(from + 4u * i));
    finish(ctx, g_stack.set_option(number_arg(ctx, 0), number_arg(ctx, 1), number_arg(ctx, 2), value));
}

void sceNetInetGetsockopt(CpuContext* ctx) {
    update(ctx);
    const uint32_t to = arg(ctx, 3), size_at = arg(ctx, 4);
    std::vector<uint32_t> value;
    const int32_t result = g_stack.get_option(number_arg(ctx, 0), number_arg(ctx, 1), number_arg(ctx, 2), value);
    if (result == 0 && to != 0 && size_at != 0) {
        const uint32_t size = std::min(ctx->mem->read_u32(size_at), static_cast<uint32_t>(value.size()) * 4u);
        for (uint32_t i = 0; i < size; ++i) ctx->mem->write_u8(to + i, static_cast<uint8_t>(value[i / 4u] >> (8u * (i % 4u))));
        ctx->mem->write_u32(size_at, size);
    }
    finish(ctx, result);
}

// ---- Waiting for several

/// `check` returns how many are ready.
void wait_for_any(CpuContext* ctx, std::optional<uint64_t> timeout_us, const std::function<int32_t()>& check) {
    const int32_t result = wait_for(ctx, !timeout_us || *timeout_us != 0, timeout_us.value_or(0), 0, [&] {
        const int32_t count = check();
        return count == 0 ? int32_t{-kWouldBlock} : count;
    });
    finish(ctx, result == -kWouldBlock ? 0 : result);
}

void sceNetInetPoll(CpuContext* ctx) {
    enum : uint32_t { kIn = 0x1, kOut = 0x4, kNoSocket = 0x20, kInNormal = 0x40 };
    const uint32_t list = arg(ctx, 0), count = arg(ctx, 1);
    const int32_t timeout_ms = number_arg(ctx, 2);
    if (count > kLongestList) { finish(ctx, -kInvalid); return; }
    std::optional<uint64_t> timeout;
    if (timeout_ms >= 0) timeout = uint64_t{static_cast<uint32_t>(timeout_ms)} * 1000u;
    wait_for_any(ctx, timeout, [&] {
        int32_t ready = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t at = list + 8u * i;
            const auto socket = static_cast<int32_t>(ctx->mem->read_u32(at));
            const uint32_t events = ctx->mem->read_u16(at + 4u);
            uint32_t happened = 0;
            if (!g_stack.exists(socket)) {
                happened = kNoSocket;
            } else {
                if ((events & (kIn | kInNormal)) != 0 && g_stack.readable(socket)) happened |= events & (kIn | kInNormal);
                if ((events & kOut) != 0 && g_stack.writable(socket)) happened |= kOut;
            }
            ctx->mem->write_u16(at + 6u, static_cast<uint16_t>(happened));
            if (happened != 0) ++ready;
        }
        return ready;
    });
}

void sceNetInetSelect(CpuContext* ctx) {
    const int32_t end = std::min(number_arg(ctx, 0), static_cast<int32_t>(kDescriptors));
    const uint32_t time = arg(ctx, 4);
    std::optional<uint64_t> timeout;
    if (time != 0) {
        const uint32_t seconds = ctx->mem->read_u32(time), us = ctx->mem->read_u32(time + 4u);
        if (seconds > 100'000'000u || us >= 1'000'000u) { finish(ctx, -kInvalid); return; }
        timeout = uint64_t{seconds} * 1'000'000u + us;
    }
    if (end < 0) { finish(ctx, -kInvalid); return; }
    const uint32_t words = (static_cast<uint32_t>(end) + 31u) / 32u;
    using Set = std::array<uint32_t, kDescriptors / 32u>;
    Set wanted[3]{}, ready[3]{};
    for (uint32_t set = 0; set < 3u; ++set)
        for (uint32_t i = 0; arg(ctx, 1u + set) != 0 && i < words; ++i) wanted[set][i] = ctx->mem->read_u32(arg(ctx, 1u + set) + 4u * i);
    const uint32_t sets[3] = {arg(ctx, 1), arg(ctx, 2), arg(ctx, 3)};
    wait_for_any(ctx, timeout, [&] {
        int32_t count = 0;
        for (uint32_t set = 0; set < 3u; ++set) {
            ready[set] = {};
            for (int32_t socket = 0; socket < end; ++socket) {
                const uint32_t word = static_cast<uint32_t>(socket) / 32u, bit = 1u << (static_cast<uint32_t>(socket) % 32u);
                if ((wanted[set][word] & bit) == 0) continue;
                if (!g_stack.exists(socket)) return int32_t{-kBadDescriptor};
                // The third set is for urgent data, which there is not.
                if (set == 0 ? !g_stack.readable(socket) : set != 1u || !g_stack.writable(socket)) continue;
                ready[set][word] |= bit;
                ++count;
            }
        }
        return count;
    });
    if (static_cast<int32_t>(ctx->r[2]) < 0) return;
    for (uint32_t set = 0; set < 3u; ++set)
        for (uint32_t i = 0; sets[set] != 0 && i < words; ++i) ctx->mem->write_u32(sets[set] + 4u * i, ready[set][i]);
}

/// Lists the sockets, each entry starting with the address of the next. The size returned is
/// that of all of them, also when there was less room.
void write_statuses(CpuContext* ctx, Type type, uint32_t entry_size) {
    const uint32_t size_at = arg(ctx, 0), list = arg(ctx, 1);
    update(ctx);
    const auto all = g_stack.statuses(type);
    if (size_at == 0) { ctx->r[2] = 0; return; }
    auto& mem = *ctx->mem;
    const size_t count = list != 0 ? std::min<size_t>(all.size(), mem.read_u32(size_at) / entry_size) : 0u;
    for (size_t i = 0; i < count; ++i) {
        const auto& s = all[i];
        const uint32_t at = list + static_cast<uint32_t>(i) * entry_size;
        mem.write_u32(at, i + 1 < count ? at + entry_size : 0u);
        mem.write_u32(at + 4u, s.to_send);
        mem.write_u32(at + 8u, s.received);
        mem.write_u32(at + 12u, swapped(s.local.ip));
        mem.write_u32(at + 16u, swapped(s.peer.ip));
        mem.write_u16(at + 20u, static_cast<uint16_t>(s.local.port << 8u | s.local.port >> 8u));
        mem.write_u16(at + 22u, static_cast<uint16_t>(s.peer.port << 8u | s.peer.port >> 8u));
        if (entry_size > 24u) mem.write_u32(at + 24u, s.state);
    }
    mem.write_u32(size_at, static_cast<uint32_t>(all.size()) * entry_size);
    ctx->r[2] = 0;
}
void sceNetInetGetUdpcbstat(CpuContext* ctx) { write_statuses(ctx, Type::Datagram, 24u); }
void sceNetInetGetTcpcbstat(CpuContext* ctx) { write_statuses(ctx, Type::Stream, 28u); }

} // namespace

namespace {
/// As wait_for, but also outside of a running program.
int32_t wait_for_stream(CpuContext* ctx, uint64_t timeout_us, int32_t socket, const std::function<int32_t()>& attempt) {
    const uint64_t start = host_now_us();
    int32_t result = wait_for(ctx, true, timeout_us, socket, attempt);
    while (result == -kWouldBlock && !guest_runtime_active() && host_now_us() - start < timeout_us) {
        host_sleep_until_us(host_now_us() + 1'000u);
        update(ctx);
        result = attempt();
    }
    return result;
}
} // namespace

int32_t open_stream() { return g_stack.open(2, static_cast<int32_t>(Type::Stream), 0); }

int32_t connect_stream(CpuContext* ctx, int32_t socket, uint32_t ip, uint16_t port, uint64_t timeout_us) {
    const int32_t result = g_stack.connect(socket, 2, {ip, port});
    if (result != -kInProgress) return result;
    return wait_for_stream(ctx, timeout_us, socket, [&] { return g_stack.connect_result(socket); });
}

int32_t send_stream(CpuContext* ctx, int32_t socket, std::span<const uint8_t> data, uint64_t timeout_us) {
    size_t sent = 0;
    const int32_t result = wait_for_stream(ctx, timeout_us, socket, [&] {
        const int32_t part = g_stack.send(socket, data.subspan(sent), nullptr);
        if (part < 0) return part;
        sent += static_cast<size_t>(part);
        return sent < data.size() ? int32_t{-kWouldBlock} : 0;
    });
    update(ctx);
    return result;
}

int32_t receive_stream(CpuContext* ctx, int32_t socket, uint32_t size, uint64_t timeout_us, std::vector<uint8_t>& data) {
    Received received;
    const int32_t result =
        wait_for_stream(ctx, timeout_us, socket, [&] { return g_stack.receive(socket, size, 0, received); });
    data = std::move(received.data);
    return result;
}

void abort_stream(CpuContext* ctx, int32_t socket) {
    g_stack.abort(socket);
    if (guest_runtime_active()) change_kernel_flag(ctx, change_flag(), 1u);
}
void close_stream(CpuContext* ctx, int32_t socket) {
    g_stack.close(socket);
    update(ctx);
}

void abort_thread(CpuContext* ctx, uint32_t thread) {
    ++g_threads[thread].aborts;
    if (guest_runtime_active()) change_kernel_flag(ctx, change_flag(), 1u);
}
void forget_thread(uint32_t thread) { g_threads.erase(thread); }
void forget_all_threads() { g_threads.clear(); }
void set_own_address(CpuContext* ctx, uint32_t ip) {
    g_stack.set_outside(ip, internet_is_here());
    update(ctx);
}

void register_inet(nid::NidRegistry& reg) {
    reg.register_by_name("sceNetInet", "sceNetInetInit", &sceNetInetInit, true);
    reg.register_by_name("sceNetInet", "sceNetInetTerm", &sceNetInetTerm, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetErrno", &sceNetInetGetErrno, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetPspError", &sceNetInetGetPspError, true);
    reg.register_by_name("sceNetInet", "sceNetInetSocket", &sceNetInetSocket, true);
    reg.register_by_name("sceNetInet", "sceNetInetClose", &sceNetInetClose, true);
    reg.register_by_name("sceNetInet", "sceNetInetCloseWithRST", &sceNetInetCloseWithRST, true);
    reg.register_by_name("sceNetInet", "sceNetInetSocketAbort", &sceNetInetSocketAbort, true);
    reg.register_by_name("sceNetInet", "sceNetInetBind", &sceNetInetBind, true);
    reg.register_by_name("sceNetInet", "sceNetInetListen", &sceNetInetListen, true);
    reg.register_by_name("sceNetInet", "sceNetInetAccept", &sceNetInetAccept, true);
    reg.register_by_name("sceNetInet", "sceNetInetConnect", &sceNetInetConnect, true);
    reg.register_by_name("sceNetInet", "sceNetInetShutdown", &sceNetInetShutdown, true);
    reg.register_by_name("sceNetInet", "sceNetInetSend", &sceNetInetSend, true);
    reg.register_by_name("sceNetInet", "sceNetInetSendto", &sceNetInetSendto, true);
    reg.register_by_name("sceNetInet", "sceNetInetSendmsg", &sceNetInetSendmsg, true);
    reg.register_by_name("sceNetInet", "sceNetInetRecv", &sceNetInetRecv, true);
    reg.register_by_name("sceNetInet", "sceNetInetRecvfrom", &sceNetInetRecvfrom, true);
    reg.register_by_name("sceNetInet", "sceNetInetRecvmsg", &sceNetInetRecvmsg, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetsockname", &sceNetInetGetsockname, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetpeername", &sceNetInetGetpeername, true);
    reg.register_by_name("sceNetInet", "sceNetInetSetsockopt", &sceNetInetSetsockopt, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetsockopt", &sceNetInetGetsockopt, true);
    reg.register_by_name("sceNetInet", "sceNetInetPoll", &sceNetInetPoll, true);
    reg.register_by_name("sceNetInet", "sceNetInetSelect", &sceNetInetSelect, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetUdpcbstat", &sceNetInetGetUdpcbstat, true);
    reg.register_by_name("sceNetInet", "sceNetInetGetTcpcbstat", &sceNetInetGetTcpcbstat, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetAddr", &sceNetInetInetAddr, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetAton", &sceNetInetInetAton, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetPton", &sceNetInetInetPton, true);
    reg.register_by_name("sceNetInet", "sceNetInetInetNtop", &sceNetInetInetNtop, true);
}

} // namespace anypsp::prx::inet
