#include "libs/prx/sceKernel/sysmem.hpp"

#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <map>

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

uint32_t g_image_end = 0; // of the program, which starts at kUserStart
bool g_kernel_program = false;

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

void reset(uint32_t image_end, const GuestMemory* memory) {
    partitions() = Partitions{};
    partitions().user.end = user_end(memory);
    g_image_end = image_end;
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

/// Size of the block that starts at `address`, or nullptr.
uint32_t* block_size(uint32_t address) {
    for (const uint32_t id : {kUserPartition, 5u, 1u, 4u}) {
        auto& blocks = find(id)->blocks;
        if (const auto it = blocks.find(address); it != blocks.end()) return &it->second;
    }
    return nullptr;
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
    uint32_t type = 0;
};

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
    g_blocks[id] = Block{partition, it->first, it->second, 0u};
    return id;
}

} // namespace

void sysmem::forget_block(uint32_t address) {
    std::erase_if(g_blocks, [address](const auto& entry) { return entry.second.address == address; });
}

namespace {

/// Common part of the two allocation calls. `type` has already been limited by the caller.
uint32_t create_block(uint32_t partition, uint32_t type, uint32_t size, uint32_t argument) {
    if (type > 4u) return kErrIllegalType;
    const bool aligned = type >= 3u;
    if (aligned && (argument == 0u || (argument & (argument - 1u)) != 0u)) return kErrIllegalAlignment;
    const uint32_t address = allocate(partition, static_cast<Placement>(type), size, argument);
    if (!address) return kErrAllocFailed;
    size = align_up(size, kGranularity);
    const uint32_t id = g_next_block++;
    g_blocks[id] = Block{partition, address, size, type};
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
    ctx->r[2] = create_block(partition, ctx->r[6], ctx->r[7], ctx->r[8]);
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
    else ctx->r[2] = create_block(kUserPartition, type, size, 0u);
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

// Kernel-only block management. The layouts of the query structures are not documented
// and are AnyPSP's own:
//   block info:     u32 address, u32 size, u32 partition, u32 type
//   partition info: u32 total, u32 free, u32 used
//   heap info:      u32 free, u32 total
//   system info:    u32 total RAM, u32 free user memory, u32 used user memory
void sceKernelQueryMemoryBlockInfo(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    if (it == g_blocks.end()) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    if (const uint32_t out = ctx->r[5]) {
        ctx->mem->write_u32(out + 0, it->second.address);
        ctx->mem->write_u32(out + 4, it->second.size);
        ctx->mem->write_u32(out + 8, it->second.partition);
        ctx->mem->write_u32(out + 12, it->second.type);
    }
    ctx->r[2] = 0u;
}

void sceKernelQueryMemoryPartitionInfo(CpuContext* ctx) {
    const Partition* partition = find(ctx->r[4]);
    if (!partition) {
        ctx->r[2] = kErrIllegalPartition;
        return;
    }
    if (const uint32_t out = ctx->r[5]) {
        const uint32_t size = partition->end - partition->start;
        const uint32_t available = total_free(ctx->r[4]);
        ctx->mem->write_u32(out + 0, size);
        ctx->mem->write_u32(out + 4, available);
        ctx->mem->write_u32(out + 8, size - available);
    }
    ctx->r[2] = 0u;
}

void sceKernelResizeMemoryBlock(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    if (it == g_blocks.end()) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    Block& block = it->second;
    const uint32_t size = align_up(ctx->r[5], kGranularity);
    if (size == 0u) {
        ctx->r[2] = kErrAllocFailed;
        return;
    }
    // Growing needs the memory right behind the block to be free.
    if (size > block.size &&
        !allocate(block.partition, Placement::Address, size - block.size, block.address + block.size)) {
        ctx->r[2] = kErrAllocFailed;
        return;
    }
    if (size > block.size) release(block.address + block.size);
    *block_size(block.address) = size;
    block.size = size;
    ctx->r[2] = 0u;
}

void sceKernelSeparateMemoryBlock(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    if (it == g_blocks.end()) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    Block& head = it->second;
    const uint32_t size = align_up(ctx->r[5], kGranularity);
    if (size == 0u || size >= head.size) {
        ctx->r[2] = kErrAllocFailed;
        return;
    }
    Block tail = head;
    tail.address += size;
    tail.size -= size;
    head.size = size;
    *block_size(head.address) = size;
    allocate(tail.partition, Placement::Address, tail.size, tail.address);
    const uint32_t id = g_next_block++;
    g_blocks[id] = tail;
    ctx->r[2] = id;
}

void sceKernelJointMemoryBlock(CpuContext* ctx) {
    auto first = g_blocks.find(ctx->r[4]);
    auto second = g_blocks.find(ctx->r[5]);
    if (first == g_blocks.end() || second == g_blocks.end() || first == second) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    if (first->second.address > second->second.address) std::swap(first, second);
    if (first->second.address + first->second.size != second->second.address) {
        ctx->r[2] = kErrAllocFailed; // not adjacent
        return;
    }
    first->second.size += second->second.size;
    release(second->second.address); // also drops its id
    *block_size(first->second.address) = first->second.size;
    ctx->r[2] = first->first;
}

void sceKernelGetSysmemIdList(CpuContext* ctx) {
    uint32_t written = 0;
    for (const auto& [id, block] : g_blocks) {
        if (ctx->r[4] == 0u || written >= ctx->r[5]) break;
        ctx->mem->write_u32(ctx->r[4] + written++ * 4u, id);
    }
    ctx->r[2] = written;
}

void sceKernelGetSysMemoryInfo(CpuContext* ctx) {
    if (const uint32_t out = ctx->r[4]) {
        const uint32_t available = total_free(kUserPartition);
        ctx->mem->write_u32(out + 0, ctx->mem->main_memory_size());
        ctx->mem->write_u32(out + 4, available);
        ctx->mem->write_u32(out + 8, user_end() - kUserStart - available);
    }
    ctx->r[2] = 0u;
}

void sceKernelQueryHeapInfo(CpuContext* ctx) {
    if (const uint32_t out = ctx->r[4]) {
        ctx->mem->write_u32(out + 0, total_free(1u));
        ctx->mem->write_u32(out + 4, partitions().kernel.end - partitions().kernel.start);
    }
    ctx->r[2] = 0u;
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
    reg.register_handler("SysMemForKernel", 0x01810023u, "sceKernelHeapTotalFreeSize",
                         &sceKernelMaxFreeMemSize, true);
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
    reg.register_handler("SysMemForKernel", 0x79BD1975u, "sceKernelQueryHeapInfo",
                         &sceKernelQueryHeapInfo, true);
    reg.register_handler("SysMemForKernel", 0x476B244Fu, "sceKernelQueryLowheapInfo",
                         &sceKernelQueryHeapInfo, true);
    reg.register_handler("SysMemForKernel", 0xF5228C40u, "sceKernelGetSysmemIdList",
                         &sceKernelGetSysmemIdList, true);
}

} // namespace anypsp::prx
