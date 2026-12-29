#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "libs/prx/sceNetInet/inet_stack.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_internet.hpp"
#include "runtime/host_sleep.hpp"

#include <map>
#include <optional>
#include <string>

// sceNetResolver: names to addresses and back, with the computer's name service. Behavior follows the
// recordings net/inet/offline and net/inet/pair/lan_host of pspautotests.

namespace anypsp::prx::inet {
namespace {

constexpr uint32_t kNoServer = 0x80410402u, kBadPointer = 0x80410403u, kBadSize = 0x80410404u, kBadId = 0x80410408u,
                   kBusy = 0x80410409u, kNotRunning = 0x8041040au, kNoRoom = 0x8041040cu, kStopped = 0x8041040eu,
                   kTookTooLong = 0x80410410u, kNoHost = 0x80410414u, kBadName = 0x80410418u, kBadResult = 0x80410419u,
                   kNothingPending = 0x8041041au, kInitializedAlready = 0x80000020u;
constexpr uint32_t kNotFinished = 1; // as other calls that poll; not recorded
constexpr uint32_t kLongestName = 255;
constexpr uint64_t kPause = 2'000; // between two looks at a lookup

struct Lookup {
    bool to_address = true;
    uint32_t to = 0, room = 0; // where the result goes
    std::optional<uint32_t> result;
    std::optional<HostLookup> host;
    uint64_t gives_up = 0;
};
struct Resolver {
    std::optional<Lookup> lookup;
    bool async = false;
    uint32_t number = 0; // of the lookup, to notice another one
};
std::map<uint32_t, Resolver> g_resolvers;
bool g_initialized = false;

uint32_t arg(const CpuContext* ctx, uint32_t index) { return ctx->r[4 + index]; }

Resolver* find(uint32_t id) {
    const auto it = g_resolvers.find(id);
    return it != g_resolvers.end() ? &it->second : nullptr;
}

uint32_t swapped(uint32_t v) { return v >> 24u | (v >> 8u & 0xff00u) | (v << 8u & 0xff0000u) | v << 24u; }

uint32_t write_name(CpuContext* ctx, const Lookup& lookup, const std::string& name) {
    if (name.size() >= lookup.room) return kNoRoom;
    ctx->mem->write_block(lookup.to, name.c_str(), name.size() + 1u);
    return 0;
}

/// Whether the lookup is over. Then its result is there and has been written.
bool finished(CpuContext* ctx, Lookup& lookup) {
    if (lookup.result) return true;
    if (const auto answer = lookup.host->result()) {
        if (!answer->found) lookup.result = kNoHost;
        else if (!lookup.to_address) lookup.result = write_name(ctx, lookup, answer->name);
        else ctx->mem->write_u32(lookup.to, swapped(answer->ip)), lookup.result = 0u;
    } else if (host_now_us() >= lookup.gives_up) {
        lookup.result = kTookTooLong;
    }
    return lookup.result.has_value();
}

/// Starts a lookup. Returns an error that has nothing to do with the network, or 0.
uint32_t start(CpuContext* ctx, bool to_address, bool async) {
    Resolver* const resolver = find(arg(ctx, 0));
    if (!resolver) return kBadId;
    const uint32_t from = arg(ctx, 1), to = arg(ctx, 2);
    if (from == 0 || to == 0) return kBadPointer;
    if (resolver->lookup) return kBusy;
    const uint32_t room = to_address ? 0u : arg(ctx, 3);
    const uint32_t timeout = to_address ? arg(ctx, 3) : ctx->r[8], retries = to_address ? ctx->r[8] : ctx->r[9];

    std::string name;
    for (uint32_t i = 0; to_address && i <= kLongestName; ++i) {
        const uint8_t c = ctx->mem->read_u8(from + i);
        if (c == 0) break;
        name.push_back(static_cast<char>(c));
    }
    if (to_address && (name.empty() || name.size() > kLongestName)) return kBadName;

    Lookup lookup;
    lookup.to_address = to_address;
    lookup.to = to;
    lookup.room = room;
    // The timeout seems to be in seconds, for each try.
    lookup.gives_up = host_now_us() + (uint64_t{timeout % 1000u} + 1u) * (uint64_t{retries % 100u} + 1u) * 1'000'000u;
    if (!access_connected()) {
        lookup.result = kNoServer;
    } else if (!to_address) {
        lookup.host = HostLookup::name_of(swapped(ctx->mem->read_u32(from)));
    } else if (const auto ip = parse_dotted_address(name.c_str())) {
        ctx->mem->write_u32(to, swapped(*ip));
        lookup.result = 0u;
    } else {
        lookup.host = HostLookup::address_of(name);
    }
    resolver->lookup = std::move(lookup);
    resolver->async = async;
    ++resolver->number;
    return 0;
}

/// Waits for the lookup that runs now, and takes its result.
uint32_t wait(CpuContext* ctx, uint32_t id) {
    const uint32_t number = find(id)->number;
    for (;;) {
        Resolver* const resolver = find(id); // it can go away while others run
        if (!resolver || resolver->number != number || !resolver->lookup) return kStopped;
        if (finished(ctx, *resolver->lookup)) {
            const uint32_t result = *resolver->lookup->result;
            resolver->lookup.reset();
            return result;
        }
        if (!guest_runtime_active() || guest_wait_error() != 0) return kTookTooLong;
        guest_delay_us(ctx, kPause);
    }
}

void look_up(CpuContext* ctx, bool to_address) {
    const uint32_t id = arg(ctx, 0);
    const uint32_t error = start(ctx, to_address, false);
    const uint32_t result = error != 0 ? error : wait(ctx, id);
    ctx->r[2] = result;
}

void sceNetResolverStartNtoA(CpuContext* ctx) { look_up(ctx, true); }
void sceNetResolverStartAtoN(CpuContext* ctx) { look_up(ctx, false); }
void sceNetResolverStartNtoAAsync(CpuContext* ctx) { ctx->r[2] = start(ctx, true, true); }
void sceNetResolverStartAtoNAsync(CpuContext* ctx) { ctx->r[2] = start(ctx, false, true); }

/// The result is the lookup's error, or 0; only then `status` is written.
void sceNetResolverWaitAsync(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), status = arg(ctx, 1);
    const Resolver* const resolver = find(id);
    if (!resolver) { ctx->r[2] = kBadId; return; }
    if (status == 0) { ctx->r[2] = kBadResult; return; }
    if (!resolver->lookup || !resolver->async) { ctx->r[2] = kNothingPending; return; }
    const uint32_t result = wait(ctx, id);
    if (result == 0) ctx->mem->write_u32(status, 0);
    ctx->r[2] = result;
}

void sceNetResolverPollAsync(CpuContext* ctx) {
    Resolver* const resolver = find(arg(ctx, 0));
    if (resolver && arg(ctx, 1) != 0 && resolver->lookup && resolver->async && !finished(ctx, *resolver->lookup)) {
        ctx->r[2] = kNotFinished;
        return;
    }
    sceNetResolverWaitAsync(ctx);
}

void sceNetResolverStop(CpuContext* ctx) {
    Resolver* const resolver = find(arg(ctx, 0));
    if (!resolver) { ctx->r[2] = kBadId; return; }
    ctx->r[2] = resolver->lookup ? 0u : kNotRunning;
    if (!resolver->lookup) return;
    if (resolver->async) resolver->lookup->result = kStopped;
    else resolver->lookup.reset();
}

void sceNetResolverCreate(CpuContext* ctx) {
    if (arg(ctx, 0) == 0 || arg(ctx, 1) == 0) { ctx->r[2] = kBadPointer; return; }
    if (arg(ctx, 2) == 0) { ctx->r[2] = kBadSize; return; }
    uint32_t id = 1;
    while (find(id)) ++id;
    g_resolvers[id] = {};
    ctx->mem->write_u32(arg(ctx, 0), id);
    ctx->r[2] = 0;
}

void sceNetResolverDelete(CpuContext* ctx) { ctx->r[2] = g_resolvers.erase(arg(ctx, 0)) != 0 ? 0u : kBadId; }

void sceNetResolverInit(CpuContext* ctx) {
    ctx->r[2] = g_initialized ? kInitializedAlready : 0u;
    g_initialized = true;
}

void sceNetResolverTerm(CpuContext* ctx) {
    g_initialized = false;
    g_resolvers.clear();
    ctx->r[2] = 0;
}

} // namespace

uint32_t find_address(CpuContext* ctx, const std::string& name, uint64_t timeout_us, const std::function<bool()>& stopped,
                      uint32_t& ip) {
    if (!access_connected()) return kNoServer;
    const HostLookup lookup = HostLookup::address_of(name);
    const uint64_t start = host_now_us();
    for (;;) {
        if (const auto answer = lookup.result()) {
            ip = answer->ip;
            return answer->found ? 0u : kNoHost;
        }
        if (stopped()) return kStopped;
        if (!guest_runtime_active() || guest_wait_error() != 0 || host_now_us() - start >= timeout_us) return kTookTooLong;
        guest_delay_us(ctx, kPause);
    }
}

void register_resolver(nid::NidRegistry& reg) {
    reg.register_by_name("sceNetResolver", "sceNetResolverInit", &sceNetResolverInit, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverTerm", &sceNetResolverTerm, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverCreate", &sceNetResolverCreate, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverDelete", &sceNetResolverDelete, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartNtoA", &sceNetResolverStartNtoA, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartAtoN", &sceNetResolverStartAtoN, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartNtoAAsync", &sceNetResolverStartNtoAAsync, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStartAtoNAsync", &sceNetResolverStartAtoNAsync, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverWaitAsync", &sceNetResolverWaitAsync, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverPollAsync", &sceNetResolverPollAsync, true);
    reg.register_by_name("sceNetResolver", "sceNetResolverStop", &sceNetResolverStop, true);
}

} // namespace anypsp::prx::inet
