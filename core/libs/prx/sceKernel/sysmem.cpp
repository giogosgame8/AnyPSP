#include "libs/prx/sceKernel/sysmem.hpp"

#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <string>

namespace anypsp::prx {
namespace sysmem {
namespace {

constexpr uint32_t kGranularity = 0x100u;
constexpr uint32_t kUserEnd = 0x0A000000u, kLargeUserEnd = 0x0BC00000u;

struct Partition {
    uint32_t start = 0;
    uint32_t end = 0;
    std::map<uint32_t, uint32_t> blocks; // address -> size
};

struct Partitions {
    Partition kernel{0x08000000u, 0x08300000u, {}};
    Partition other_kernel{0x08300000u, kVolatileStart, {}};
    Partition volatile_memory{kVolatileStart, kUserStart, {}};
    Partition user{kUserStart, kUserEnd, {}};
};

Partitions& partitions() {
    static Partitions instance;
    return instance;
}

Partition* find(uint32_t id) {
    Partitions& all = partitions();
    switch (id) {
    case 1:
    case 3: return &all.kernel;
    case 4: return &all.other_kernel;
    case 5: return &all.volatile_memory;
    case kUserPartition:
    case 6: return &all.user;
    default: return nullptr;
    }
}

/// Calls `visit(start, end)` for each free range, lowest first.
template <typename F> void free_ranges(const Partition& partition, F visit) {
    uint32_t cursor = partition.start;
    for (const auto& [address, size] : partition.blocks) {
        if (address > cursor) visit(cursor, address);
        cursor = std::max(cursor, address + size);
    }
    if (partition.end > cursor) visit(cursor, partition.end);
}

uint32_t g_resets = 1; // one for each program
uint32_t g_image_end = 0; // of the program, which starts at kUserStart
bool g_kernel_program = false;

/// What the library for programs (usersystemlib) tells the kernel, and where the kernel keeps it.
struct UserLibraryWork {
    uint32_t address = 0;
    std::array<uint32_t, 4> values{}; // size, display list, function, state of delayed updates
};
UserLibraryWork g_user_library_work;

uint32_t align_up(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

} // namespace

uint32_t user_end(const GuestMemory* memory) {
    return memory && memory->main_memory_size() >= LARGE_RAM_SIZE ? kLargeUserEnd : kUserEnd;
}
uint32_t user_end() { return partitions().user.end; }

void set_kernel_program(bool kernel) { g_kernel_program = kernel; }

bool partition_exists(uint32_t partition) { return find(partition) != nullptr; }

uint32_t check_user_partition(uint32_t partition, uint32_t kernel_error) {
    if (!find(partition)) return kErrIllegalPartition;
    const bool allowed = partition == kUserPartition || partition == 5u || partition == 6u || g_kernel_program;
    return allowed ? 0u : kernel_error;
}

bool called_from_kernel(const CpuContext* ctx) {
    const uint32_t stub = ctx->pc & 0x1FFFFFFFu;
    return g_kernel_program || (stub >= 0x08000000u && stub < kUserStart);
}

uint32_t KernelBlock::address() const { return m_program == g_resets ? m_address : 0u; }

uint32_t KernelBlock::get(GuestMemory& mem, uint32_t size) {
    if (const uint32_t known = address()) return known;
    m_program = g_resets;
    m_address = allocate(1u, Placement::High, size);
    for (uint32_t at = 0; m_address != 0u && at < size; ++at) mem.write_u8(m_address + at, 0);
    return m_address;
}

void reset(uint32_t image_end, const GuestMemory* memory) {
    ++g_resets;
    partitions() = Partitions{};
    partitions().user.end = user_end(memory);
    g_image_end = image_end;
    g_user_library_work = {};
    if (image_end > kUserStart) {
        partitions().user.blocks[kUserStart] = align_up(image_end, kGranularity) - kUserStart;
    }
}

uint32_t allocate(uint32_t id, Placement placement, uint32_t size, uint32_t argument) {
    Partition* partition = find(id);
    if (!partition || size == 0u || size > partition->end - partition->start) return 0u;
    size = align_up(size, kGranularity);
    if (placement == Placement::Address) {
        const uint32_t start = argument & ~(kGranularity - 1u);
        size = align_up(size + (argument - start), kGranularity);
        uint32_t found = 0;
        free_ranges(*partition, [&](uint32_t low, uint32_t high) {
            if (start >= low && start < high && size <= high - start) found = start;
        });
        if (found) partition->blocks[found] = size;
        return found;
    }
    const bool aligned = placement == Placement::LowAligned || placement == Placement::HighAligned;
    const bool from_top = placement == Placement::High || placement == Placement::HighAligned;
    const uint32_t alignment = std::max(aligned ? argument : 0u, kGranularity);
    uint32_t found = 0;
    free_ranges(*partition, [&](uint32_t low, uint32_t high) {
        if (found && !from_top) return;
        const uint64_t first = (static_cast<uint64_t>(low) + alignment - 1u) / alignment * alignment;
        if (first + size > high) return;
        found = from_top ? (high - size) & ~(alignment - 1u) : static_cast<uint32_t>(first);
    });
    if (found) partition->blocks[found] = size;
    return found;
}

void forget_block(uint32_t address);

bool release(uint32_t address) {
    forget_block(address);
    for (const uint32_t id : {kUserPartition, 5u, 1u, 4u}) {
        if (find(id)->blocks.erase(address)) return true;
    }
    return false;
}

uint32_t largest_free(uint32_t id) {
    uint32_t largest = 0;
    if (const Partition* partition = find(id)) {
        free_ranges(*partition,
                    [&](uint32_t low, uint32_t high) { largest = std::max(largest, high - low); });
    }
    return largest;
}

uint32_t total_free(uint32_t id) {
    uint32_t total = 0;
    if (const Partition* partition = find(id)) {
        free_ranges(*partition, [&](uint32_t low, uint32_t high) { total += high - low; });
    }
    return total;
}

} // namespace sysmem

namespace {

using namespace sysmem;

constexpr uint32_t kErrIllegalArgument = 0x80020001u;
constexpr uint32_t kErrIllegalAddress = 0x800200D3u;

struct Block {
    uint32_t partition = 0;
    uint32_t address = 0;
    uint32_t size = 0;
    std::string name{};
    uint32_t attributes = 0;
    bool size_locked = false;
};
constexpr uint32_t kMadeByUser = 0xFFu; // every right for programs; the kernel's own blocks have none

std::map<uint32_t, Block> g_blocks;
uint32_t g_next_block = 0x1000;

/// Id of the block that holds an address, or 0. Memory of kernel objects, such as stacks,
/// gets its id when a program first asks for it.
uint32_t block_id_at(uint32_t partition, uint32_t address) {
    for (const auto& [id, block] : g_blocks) {
        if (address >= block.address && address - block.address < block.size) return id;
    }
    const auto& blocks = find(partition)->blocks;
    auto it = blocks.upper_bound(address);
    if (it == blocks.begin() || address - std::prev(it)->first >= std::prev(it)->second) return 0u;
    --it;
    const uint32_t id = g_next_block++;
    g_blocks[id] = Block{partition, it->first, it->second};
    return id;
}

} // namespace

uint32_t sysmem::block_at(uint32_t partition, uint32_t address) {
    return partition_exists(partition) ? block_id_at(partition, address) : 0u;
}

void sysmem::forget_block(uint32_t address) {
    std::erase_if(g_blocks, [address](const auto& entry) { return entry.second.address == address; });
}

namespace {

/// Common part of the two allocation calls. `type` has already been limited by the caller.
uint32_t create_block(CpuContext* ctx, uint32_t partition, uint32_t name, uint32_t type, uint32_t size, uint32_t argument) {
    if (type > 4u) return kErrIllegalType;
    const bool aligned = type >= 3u;
    if (aligned && (argument == 0u || (argument & (argument - 1u)) != 0u)) return kErrIllegalAlignment;
    const uint32_t address = allocate(partition, static_cast<Placement>(type), size, argument);
    if (!address) return kErrAllocFailed;
    size = align_up(size, kGranularity);
    const uint32_t id = g_next_block++;
    Block& block = g_blocks[id] = Block{partition, address, size};
    block.attributes = called_from_kernel(ctx) ? 0u : kMadeByUser;
    try {
        if (name != 0u) block.name = ctx->mem->read_cstr(name, 31);
    } catch (const MemoryAccessError&) {
    }
    return id;
}

void alloc_partition_memory(CpuContext* ctx, bool kernel) {
    const uint32_t partition = ctx->r[4];
    if (!kernel) {
        if (ctx->r[6] > 4u) {
            ctx->r[2] = kErrIllegalType;
            return;
        }
        if (ctx->r[5] == 0u) {
            ctx->r[2] = kErrIllegalArgument;
            return;
        }
        const uint32_t error = check_user_partition(partition, kErrPartitionInUse);
        if (error && !(find(partition) && called_from_kernel(ctx))) {
            ctx->r[2] = error;
            return;
        }
    } else if (!find(partition)) {
        ctx->r[2] = kErrPartitionInUse;
        return;
    }
    ctx->r[2] = create_block(ctx, partition, ctx->r[5], ctx->r[6], ctx->r[7], ctx->r[8]);
}

void sceKernelAllocPartitionMemory(CpuContext* ctx) { alloc_partition_memory(ctx, false); }
void sceKernelAllocPartitionMemoryKernel(CpuContext* ctx) { alloc_partition_memory(ctx, true); }

void sceKernelFreePartitionMemory(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    if (it == g_blocks.end()) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    release(it->second.address);
    ctx->r[2] = 0u;
}

void sceKernelGetBlockHeadAddr(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    ctx->r[2] = it == g_blocks.end() ? 0u : it->second.address;
}

void sceKernelMaxFreeMemSize(CpuContext* ctx) { ctx->r[2] = largest_free(kUserPartition); }
void sceKernelTotalFreeMemSize(CpuContext* ctx) { ctx->r[2] = total_free(kUserPartition); }
void sceKernelPartitionMaxFreeMemSize(CpuContext* ctx) { ctx->r[2] = largest_free(ctx->r[4]); }
void sceKernelPartitionTotalFreeMemSize(CpuContext* ctx) { ctx->r[2] = total_free(ctx->r[4]); }
/// The size of a partition, used or not. As documented by uOFW (sysmem/partition.c).
uint32_t partition_size(uint32_t id) {
    const Partition* partition = find(id);
    return partition ? partition->end - partition->start : 0x800200D6u; // SCE_ERROR_KERNEL_ILLEGAL_PARTITION_ID
}
void sceKernelTotalMemSize(CpuContext* ctx) { ctx->r[2] = partition_size(kUserPartition); }
void sceKernelPartitionTotalMemSize(CpuContext* ctx) { ctx->r[2] = partition_size(ctx->r[4]); }

void sceKernelAllocMemoryBlock(CpuContext* ctx) {
    const uint32_t name = ctx->r[4], type = ctx->r[5], size = ctx->r[6], options = ctx->r[7];
    if (name == 0u) ctx->r[2] = kErrIllegalArgument;
    else if (type > 1u) ctx->r[2] = kErrIllegalType;
    else if (options != 0u && ctx->mem->read_u32(options) != 4u) ctx->r[2] = kErrIllegalPartition;
    else ctx->r[2] = create_block(ctx, kUserPartition, name, type, size, 0u);
}

void sceKernelGetMemoryBlockAddr(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    ctx->mem->write_u32(ctx->r[5], it == g_blocks.end() ? 0u : it->second.address);
    ctx->r[2] = 0u;
}

void sceKernelQueryMemoryInfo(CpuContext* ctx) {
    const uint32_t address = ctx->r[4], partition_out = ctx->r[5], block_out = ctx->r[6];
    const auto kernel_pointer = [](uint32_t p) { return (p & 0x80000000u) != 0u; };
    const uint32_t physical = address & 0x1FFFFFFFu;
    uint32_t partition = 0;
    if (physical >= 0x08000000u && physical < user_end()) {
        partition = physical < 0x08300000u ? 1u
                    : physical < kVolatileStart ? 4u
                    : physical < kUserStart ? 5u : kUserPartition;
    }
    if (kernel_pointer(address) || kernel_pointer(partition_out) || kernel_pointer(block_out)) {
        ctx->r[2] = kErrIllegalPermission;
        return;
    }
    if (partition == 0u) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    if (block_out != 0u) {
        if (address >= kUserStart && address < g_image_end) {
            ctx->r[2] = kErrIllegalPermission; // the program itself is a block of the kernel's
            return;
        }
        const uint32_t id = block_id_at(partition, address);
        if (id == 0u) {
            ctx->r[2] = kErrUnknownUid;
            return;
        }
        ctx->mem->write_u32(block_out, id);
    }
    if (partition_out != 0u) ctx->mem->write_u32(partition_out, partition);
    ctx->r[2] = 0u;
}

// Kernel-only block management, as documented by uOFW (sysmem/memory.c and partition.c).
constexpr uint32_t kErrSizeLocked = 0x800200DAu;
constexpr uint32_t kErrResizeFailed = 0x800200DBu;
constexpr uint32_t kErrNotAdjacent = 0x800200E1u;
constexpr uint32_t kErrCannotJoin = 0x800200E2u;
constexpr uint32_t kErrCannotSeparate = 0x800200E3u;

/// The block with the id in $a0, or nullptr with the error in $v0.
Block* find_block(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    ctx->r[2] = it == g_blocks.end() ? kErrUnknownUid : 0u;
    return it == g_blocks.end() ? nullptr : &it->second;
}

/// Gives the memory of a block another place without changing any ids. Returns false when something else is there.
bool move_block(Block& block, uint32_t address, uint32_t size) {
    Partition& partition = *find(block.partition);
    partition.blocks.erase(block.address);
    bool is_free = false;
    free_ranges(partition, [&](uint32_t low, uint32_t high) {
        is_free |= address >= low && address < high && size <= high - address;
    });
    if (is_free) {
        block.address = address;
        block.size = size;
    }
    partition.blocks[block.address] = block.size;
    return is_free;
}

// sceKernelQueryMemoryBlockInfo(id, info)
void sceKernelQueryMemoryBlockInfo(CpuContext* ctx) {
    constexpr uint32_t kSize = 56;
    const uint32_t out = ctx->r[5];
    if (out == 0u || ctx->mem->read_u32(out) != kSize) {
        ctx->r[2] = kErrIllegalArgument;
        return;
    }
    const Block* const block = find_block(ctx);
    if (!block) return;
    std::array<char, 32> name{};
    std::copy_n(block->name.data(), std::min<size_t>(block->name.size(), name.size() - 1), name.data());
    ctx->mem->write_block(out + 4, name.data(), name.size());
    ctx->mem->write_u32(out + 36, block->attributes);
    ctx->mem->write_u32(out + 40, block->address);
    ctx->mem->write_u32(out + 44, block->size);
    ctx->mem->write_u32(out + 48, block->size_locked ? 1u : 0u);
    ctx->mem->write_u32(out + 52, 1u); // in use
}

// sceKernelQueryMemoryPartitionInfo(partition, info)
void sceKernelQueryMemoryPartitionInfo(CpuContext* ctx) {
    constexpr uint32_t kSize = 16, kForKernel = 0xC, kForAll = 0xF;
    const Partition* partition = find(ctx->r[4]);
    const uint32_t out = ctx->r[5];
    if (!partition || out == 0u || ctx->mem->read_u32(out) != kSize) {
        ctx->r[2] = kErrIllegalArgument;
        return;
    }
    ctx->mem->write_u32(out + 4, partition->start);
    ctx->mem->write_u32(out + 8, partition->end - partition->start);
    ctx->mem->write_u32(out + 12, partition->start < kVolatileStart ? kForKernel : kForAll);
    ctx->r[2] = 0u;
}

/// SysMemForKernel_CC31DEAD(id), whose name is not known: the size of a block, or 0.
void sceKernelGetBlockSize(CpuContext* ctx) {
    const Block* const block = find_block(ctx);
    ctx->r[2] = block ? block->size : 0u;
}

/// A block whose size is locked cannot be resized, separated or joined any more. Nothing unlocks it.
void sceKernelSizeLockMemoryBlock(CpuContext* ctx) {
    if (Block* const block = find_block(ctx)) block->size_locked = true;
}

// sceKernelResizeMemoryBlock(id, left, right): moves both ends outwards, or inwards when negative.
void sceKernelResizeMemoryBlock(CpuContext* ctx) {
    const auto whole = [](uint32_t shift) { return static_cast<int64_t>(static_cast<int32_t>(shift)) / 256 * 256; };
    const int64_t left = whole(ctx->r[5]), right = whole(ctx->r[6]);
    if (left == 0 && right == 0) {
        ctx->r[2] = 0u;
        return;
    }
    Block* const block = find_block(ctx);
    if (!block) return;
    if (block->size_locked) {
        ctx->r[2] = kErrSizeLocked;
        return;
    }
    const Partition& partition = *find(block->partition);
    const int64_t start = block->address - left, end = static_cast<int64_t>(block->address) + block->size + right;
    const bool possible = start >= partition.start && end <= partition.end && start < end &&
                          move_block(*block, static_cast<uint32_t>(start), static_cast<uint32_t>(end - start));
    ctx->r[2] = possible ? 0u : kErrResizeFailed;
}

// sceKernelSeparateMemoryBlock(id, at_end, size): the block keeps `size` bytes at its start or end. The rest gets a new id.
// The error for a size of 0 is AnyPSP's own: uOFW has no check for it and would leave a block without any memory, whose
// address is that of the rest. Freeing one of them would free the other here.
void sceKernelSeparateMemoryBlock(CpuContext* ctx) {
    Block* const block = find_block(ctx);
    if (!block) return;
    if (block->size_locked) {
        ctx->r[2] = kErrSizeLocked;
        return;
    }
    const uint64_t rounded = (static_cast<uint64_t>(ctx->r[6]) + kGranularity - 1u) & ~static_cast<uint64_t>(kGranularity - 1u);
    if (rounded == 0u || rounded >= block->size) {
        ctx->r[2] = kErrCannotSeparate;
        return;
    }
    const uint32_t kept = static_cast<uint32_t>(rounded);
    const bool at_end = ctx->r[5] != 0u;
    Block rest = *block;
    rest.size -= kept;
    if (!at_end) rest.address += kept;
    move_block(*block, at_end ? block->address + rest.size : block->address, kept);
    find(rest.partition)->blocks[rest.address] = rest.size;
    const uint32_t id = g_next_block++;
    g_blocks[id] = std::move(rest);
    ctx->r[2] = id;
}

// sceKernelJointMemoryBlock(first, second): both ids are replaced by a new one.
void sceKernelJointMemoryBlock(CpuContext* ctx) {
    const auto first = g_blocks.find(ctx->r[4]), second = g_blocks.find(ctx->r[5]);
    if (first == g_blocks.end() || second == g_blocks.end()) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    const Block &low = first->second, &high = second->second;
    if (find(low.partition) != find(high.partition) || low.address + low.size != high.address) {
        ctx->r[2] = kErrNotAdjacent;
        return;
    }
    if (low.size_locked || high.size_locked) {
        ctx->r[2] = kErrSizeLocked;
        return;
    }
    if (low.attributes != high.attributes) {
        ctx->r[2] = kErrCannotJoin;
        return;
    }
    Block joined = low;
    joined.size += high.size;
    auto& blocks = find(joined.partition)->blocks;
    blocks.erase(high.address);
    blocks[joined.address] = joined.size;
    g_blocks.erase(first);
    g_blocks.erase(second);
    const uint32_t id = g_next_block++;
    g_blocks[id] = std::move(joined);
    ctx->r[2] = id;
}

// sceKernelSetUsersystemLibWork(list, update, state): uOFW sysmem/sysmem.c
void sceKernelSetUsersystemLibWork(CpuContext* ctx) {
    if (((ctx->r[4] | ctx->r[5] | ctx->r[6]) & 0x80000000u) != 0u && !called_from_kernel(ctx)) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    g_user_library_work.values = {16u, ctx->r[4], ctx->r[5], ctx->r[6]};
    if (const uint32_t out = g_user_library_work.address) ctx->mem->write_block(out, g_user_library_work.values.data(), 16);
    ctx->r[2] = 0u;
}

void sceKernelGetUsersystemLibWork(CpuContext* ctx) {
    UserLibraryWork& work = g_user_library_work;
    if (work.address == 0u) {
        work.address = allocate(1u, Placement::Low, 16u);
        if (work.address != 0u) ctx->mem->write_block(work.address, work.values.data(), 16);
    }
    ctx->r[2] = work.address;
}

// sceKernelGetSysMemoryInfo(partition, start, SceSysMemoryInfo*): goes through the pieces of a partition, used and free
// ones, as documented by uOFW (sysmem/sysmem.c). The call with `start` gives their number and the size of the partition,
// each later one the address and size of the next piece. Bit 0 of the size marks a free piece; a call after the last one
// gives the start of the partition and 1. The structure keeps the place: for uOFW a pointer to the kernel's note about
// the piece, here its address. Bit 1, for memory with such notes, is never set: AnyPSP keeps them outside of the guest.
void sceKernelGetSysMemoryInfo(CpuContext* ctx) {
    constexpr uint32_t kFree = 1u, kSize = 4u, kNext = 12u;
    const Partition* const partition = find(ctx->r[4]);
    const uint32_t out = ctx->r[6];
    if (!partition || out == 0u) return;
    std::map<uint32_t, uint32_t> pieces = partition->blocks;
    free_ranges(*partition, [&](uint32_t low, uint32_t high) { pieces[low] = (high - low) | kFree; });
    if (ctx->r[5] != 0u) {
        ctx->mem->write_u32(out, static_cast<uint32_t>(pieces.size()));
        ctx->mem->write_u32(out + kSize, partition->end - partition->start);
        ctx->mem->write_u32(out + kNext, pieces.begin()->first);
        return;
    }
    const auto piece = pieces.find(ctx->mem->read_u32(out + kNext));
    if (piece == pieces.end()) {
        ctx->mem->write_u32(out, partition->start);
        ctx->mem->write_u32(out + kSize, kFree);
        return;
    }
    ctx->mem->write_u32(out, piece->first);
    ctx->mem->write_u32(out + kSize, piece->second);
    ctx->mem->write_u32(out + kNext, std::next(piece) == pieces.end() ? 0u : std::next(piece)->first);
}

} // namespace

uint32_t tm_alloc_user_memory(uint32_t size) {
    return allocate(kUserPartition, Placement::Low, size);
}

void register_sysmem(nid::NidRegistry& reg) {
    reg.register_by_name("SysMemUserForUser", "sceKernelAllocPartitionMemory", &sceKernelAllocPartitionMemory, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelFreePartitionMemory", &sceKernelFreePartitionMemory, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelGetBlockHeadAddr", &sceKernelGetBlockHeadAddr, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelMaxFreeMemSize", &sceKernelMaxFreeMemSize, true);
    reg.register_handler("SysMemUserForUser", 0xACBD88CAu, "sceKernelTotalMemSize", &sceKernelTotalMemSize, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelTotalFreeMemSize", &sceKernelTotalFreeMemSize, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelQueryMemoryInfo", &sceKernelQueryMemoryInfo, true);
    reg.register_handler("SysMemUserForUser", 0xE6581468u, "sceKernelPartitionMaxFreeMemSize",
                         &sceKernelPartitionMaxFreeMemSize, true);
    reg.register_handler("SysMemUserForUser", 0x9697CD32u, "sceKernelPartitionTotalFreeMemSize",
                         &sceKernelPartitionTotalFreeMemSize, true);
    reg.register_handler("SysMemUserForUser", 0xFE707FDFu, "sceKernelAllocMemoryBlock",
                         &sceKernelAllocMemoryBlock, true);
    reg.register_handler("SysMemUserForUser", 0xDB83A952u, "sceKernelGetMemoryBlockAddr",
                         &sceKernelGetMemoryBlockAddr, true);
    reg.register_handler("SysMemUserForUser", 0x50F61D8Au, "sceKernelFreeMemoryBlock",
                         &sceKernelFreePartitionMemory, true);

    reg.register_by_name("SysMemForKernel", "sceKernelAllocPartitionMemory", &sceKernelAllocPartitionMemoryKernel, true);
    reg.register_by_name("SysMemForKernel", "sceKernelFreePartitionMemory", &sceKernelFreePartitionMemory, true);
    reg.register_by_name("SysMemForKernel", "sceKernelGetBlockHeadAddr", &sceKernelGetBlockHeadAddr, true);
    reg.register_by_name("SysMemForKernel", "sceKernelPartitionMaxFreeMemSize", &sceKernelPartitionMaxFreeMemSize, true);
    reg.register_by_name("SysMemForKernel", "sceKernelPartitionTotalFreeMemSize", &sceKernelPartitionTotalFreeMemSize, true);
    // The same functions under the export numbers of other firmware versions.
    reg.register_handler("SysMemForKernel", 0x7158CE7Eu, "sceKernelAllocPartitionMemory",
                         &sceKernelAllocPartitionMemoryKernel, true);
    reg.register_handler("SysMemForKernel", 0x4621A9CCu, "sceKernelAllocPartitionMemory",
                         &sceKernelAllocPartitionMemoryKernel, true);
    reg.register_handler("SysMemForKernel", 0xE5E18A99u, "sceKernelAllocPartitionMemory",
                         &sceKernelAllocPartitionMemoryKernel, true);
    reg.register_handler("SysMemForKernel", 0x237DBD4Fu, "sceKernelAllocPartitionMemory",
                         &sceKernelAllocPartitionMemoryKernel, true);
    reg.register_handler("SysMemForKernel", 0xC1A26C6Fu, "sceKernelFreePartitionMemory",
                         &sceKernelFreePartitionMemory, true);
    reg.register_handler("SysMemForKernel", 0xF12A62F7u, "sceKernelGetBlockHeadAddr",
                         &sceKernelGetBlockHeadAddr, true);
    reg.register_handler("SysMemForKernel", 0x52B54B93u, "sceKernelGetBlockHeadAddr",
                         &sceKernelGetBlockHeadAddr, true);
    reg.register_handler("SysMemForKernel", 0xFEB5C72Bu, "sceKernelGetBlockHeadAddr",
                         &sceKernelGetBlockHeadAddr, true);
    reg.register_handler("SysMemForKernel", 0x9D9A5BA1u, "sceKernelGetBlockHeadAddr",
                         &sceKernelGetBlockHeadAddr, true);
    reg.register_handler("SysMemForKernel", 0x13F4A0DEu, "sceKernelPartitionMaxFreeMemSize",
                         &sceKernelPartitionMaxFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0xA25BF7A1u, "sceKernelPartitionMaxFreeMemSize",
                         &sceKernelPartitionMaxFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0xE10F21CFu, "sceKernelPartitionMaxFreeMemSize",
                         &sceKernelPartitionMaxFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0x53D50AC2u, "sceKernelPartitionTotalMemSize",
                         &sceKernelPartitionTotalMemSize, true);
    reg.register_handler("SysMemForKernel", 0x35588461u, "sceKernelPartitionTotalFreeMemSize",
                         &sceKernelPartitionTotalFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0x7BE9653Eu, "sceKernelPartitionTotalFreeMemSize",
                         &sceKernelPartitionTotalFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0xA291F107u, "sceKernelMaxFreeMemSize",
                         &sceKernelMaxFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0x03072750u, "sceKernelSysMemMaxFreeMemSize",
                         &sceKernelMaxFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0x45332D44u, "sceKernelSysMemTotalFreeMemSize",
                         &sceKernelTotalFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0x811BED79u, "sceKernelSysMemTotalFreeMemSize",
                         &sceKernelTotalFreeMemSize, true);
    reg.register_handler("SysMemForKernel", 0xE860BE8Fu, "sceKernelQueryMemoryBlockInfo",
                         &sceKernelQueryMemoryBlockInfo, true);
    reg.register_handler("SysMemForKernel", 0xFAF29F34u, "sceKernelQueryMemoryInfo",
                         &sceKernelQueryMemoryInfo, true);
    reg.register_handler("SysMemForKernel", 0x2A3E5280u, "sceKernelQueryMemoryInfo",
                         &sceKernelQueryMemoryInfo, true);
    reg.register_handler("SysMemForKernel", 0xC4EEAF20u, "sceKernelQueryMemoryPartitionInfo",
                         &sceKernelQueryMemoryPartitionInfo, true);
    reg.register_handler("SysMemForKernel", 0xFB5BEB66u, "sceKernelResizeMemoryBlock",
                         &sceKernelResizeMemoryBlock, true);
    reg.register_handler("SysMemForKernel", 0xF7E78B33u, "sceKernelSeparateMemoryBlock",
                         &sceKernelSeparateMemoryBlock, true);
    reg.register_handler("SysMemForKernel", 0x1AB50974u, "sceKernelJointMemoryBlock",
                         &sceKernelJointMemoryBlock, true);
    reg.register_handler("SysMemForKernel", 0x57FA5AF4u, "sceKernelGetSysMemoryInfo",
                         &sceKernelGetSysMemoryInfo, true);
    reg.register_handler("SysMemForKernel", 0xEE867074u, "sceKernelSizeLockMemoryBlock",
                         &sceKernelSizeLockMemoryBlock, true);
    reg.register_handler("SysMemForKernel", 0x8E742787u, "sceKernelSizeLockMemoryBlock",
                         &sceKernelSizeLockMemoryBlock, true);
    reg.register_handler("SysMemForKernel", 0xCC31DEADu, "SysMemForKernel_CC31DEAD", &sceKernelGetBlockSize, true);
    reg.register_by_name("SysMemUserForUser", "sceKernelSetUsersystemLibWork", &sceKernelSetUsersystemLibWork, true);
    reg.register_handler("SysMemForKernel", 0xFE3CF2BCu, "sceKernelGetUsersystemLibWork",
                         &sceKernelGetUsersystemLibWork, true);
}

} // namespace anypsp::prx
