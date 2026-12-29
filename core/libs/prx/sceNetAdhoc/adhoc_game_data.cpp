#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>

// The part of sceNetAdhoc for game mode: every console has one block of data, its master, and
// copies of those of the others, its replicas. Consoles repeat their blocks all the time.

namespace anypsp::prx::adhoc {
namespace {

constexpr uint32_t kBadLength = 0x80410705u, kBadArgument = 0x80410711u, kNotInitialized = 0x80410712u,
                   kExists = 0x8041071au, kNotInGameMode = 0x8041071bu, kNotCreated = 0x8041071cu, kNotMember = 0x80410d13u;
constexpr uint64_t kInterval = 12'400; // most often seen between two updates of a replica (us)

struct Replica {
    uint32_t id = 0; // place among the members
    Mac owner{};
    uint32_t address = 0, size = 0;
    std::vector<uint8_t> received;
    uint64_t received_at = 0;
    bool news = false;
    uint64_t updated_at = 0;
};

struct GameData {
    uint32_t master = 0, master_size = 0; // no size: there is none
    std::vector<uint8_t> sent;            // the master when it was last updated
    uint64_t next_send = 0;
    std::vector<Replica> replicas;
};
GameData g_data;

uint32_t arg(const CpuContext* ctx, uint32_t index) { return ctx->r[4 + index]; }

/// Whether the data can be used now; otherwise $v0 is set. All of it goes when game mode ends.
bool ready(CpuContext* ctx, uint32_t error = kNotInGameMode) {
    if (!sockets_initialized()) { ctx->r[2] = kNotInitialized; return false; }
    if (!game_members().empty()) return true;
    g_data = {};
    ctx->r[2] = error;
    return false;
}

void take_master(CpuContext* ctx) {
    g_data.sent.resize(g_data.master_size);
    ctx->mem->read_block(g_data.master, g_data.sent.data(), g_data.sent.size());
}

void sceNetAdhocGameModeCreateMaster(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (arg(ctx, 0) == 0) { ctx->r[2] = kBadArgument; return; }
    if (static_cast<int32_t>(arg(ctx, 1)) <= 0) { ctx->r[2] = kBadLength; return; }
    if (g_data.master_size != 0) { ctx->r[2] = kExists; return; }
    g_data.master = arg(ctx, 0);
    g_data.master_size = arg(ctx, 1);
    g_data.next_send = 0;
    take_master(ctx);
    pump(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocGameModeUpdateMaster(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (g_data.master_size == 0) { ctx->r[2] = kNotCreated; return; }
    take_master(ctx);
    pump(ctx);
    ctx->r[2] = 0;
}

void sceNetAdhocGameModeDeleteMaster(CpuContext* ctx) {
    if (!ready(ctx, kNotCreated)) return;
    ctx->r[2] = g_data.master_size != 0 ? 0u : kNotCreated;
    g_data.master_size = 0;
}

void sceNetAdhocGameModeCreateReplica(CpuContext* ctx) {
    if (!ready(ctx)) return;
    if (arg(ctx, 0) == 0 || arg(ctx, 1) == 0) { ctx->r[2] = kBadArgument; return; }
    if (static_cast<int32_t>(arg(ctx, 2)) <= 0) { ctx->r[2] = kBadLength; return; }
    const Mac owner = read_mac(*ctx->mem, arg(ctx, 0));
    const auto& members = game_members();
    const auto place = std::find(members.begin(), members.end(), owner);
    if (place == members.end()) { ctx->r[2] = kNotMember; return; }
    const auto id = static_cast<uint32_t>(place - members.begin());
    if (std::any_of(g_data.replicas.begin(), g_data.replicas.end(), [&](const Replica& r) { return r.id == id; })) {
        ctx->r[2] = kExists;
        return;
    }
    Replica replica;
    replica.id = id;
    replica.owner = owner;
    replica.address = arg(ctx, 1);
    replica.size = arg(ctx, 2);
    g_data.replicas.push_back(std::move(replica));
    ctx->r[2] = id;
}

void sceNetAdhocGameModeUpdateReplica(CpuContext* ctx) {
    const uint32_t id = arg(ctx, 0), info = arg(ctx, 1);
    if (!ready(ctx)) return;
    pump(ctx);
    const auto it = std::find_if(g_data.replicas.begin(), g_data.replicas.end(), [&](const Replica& r) { return r.id == id; });
    if (it == g_data.replicas.end()) { ctx->r[2] = kNotCreated; return; }
    const bool news = it->news;
    if (news) {
        const size_t size = std::min<size_t>(it->received.size(), it->size);
        if (size != 0) ctx->mem->write_block(it->address, it->received.data(), size);
        it->updated_at = it->received_at;
        it->news = false;
    }
    if (info != 0) { // its length stays as it is
        ctx->mem->write_u32(info + 4u, news ? 1u : 0u);
        ctx->mem->write_u32(info + 8u, static_cast<uint32_t>(it->updated_at));
        ctx->mem->write_u32(info + 12u, static_cast<uint32_t>(it->updated_at >> 32u));
    }
    ctx->r[2] = 0;
}

void sceNetAdhocGameModeDeleteReplica(CpuContext* ctx) {
    if (!ready(ctx, kNotCreated)) return;
    const uint32_t id = arg(ctx, 0);
    ctx->r[2] = std::erase_if(g_data.replicas, [&](const Replica& r) { return r.id == id; }) != 0 ? 0u : kNotCreated;
}

} // namespace

void receive_game_data(const Mac& from, Reader message) {
    for (Replica& replica : g_data.replicas) {
        if (replica.owner != from) continue;
        const auto data = message.rest();
        replica.received.assign(data.begin(), data.end());
        replica.received_at = host_now_us();
        replica.news = true;
        return;
    }
}

void run_game_data_timers() {
    if (g_data.master_size == 0 || game_members().empty()) return;
    const uint64_t now = host_now_us();
    if (now < g_data.next_send) return;
    // On time on average, but never several at once after a pause.
    g_data.next_send = std::max(g_data.next_send + kInterval, now + kInterval / 2);
    send(Channel::GameData, kBroadcast, Writer().bytes(g_data.sent));
}

void register_game_data(nid::NidRegistry& reg) {
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGameModeCreateMaster", &sceNetAdhocGameModeCreateMaster, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGameModeUpdateMaster", &sceNetAdhocGameModeUpdateMaster, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGameModeDeleteMaster", &sceNetAdhocGameModeDeleteMaster, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGameModeCreateReplica", &sceNetAdhocGameModeCreateReplica, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGameModeUpdateReplica", &sceNetAdhocGameModeUpdateReplica, true);
    reg.register_by_name("sceNetAdhoc", "sceNetAdhocGameModeDeleteReplica", &sceNetAdhocGameModeDeleteReplica, true);
}

} // namespace anypsp::prx::adhoc
