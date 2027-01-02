#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <vector>

// SysMemForKernel heaps (signatures from PSPSDK's pspsysmem_kernel.h): a heap is
// a partition block that is split into smaller allocations, first fit. It takes more
// blocks from its partition when a request does not fit (pspautotests sysmem/kernel).

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrIllegalArgument = 0x80020001u;
constexpr uint32_t kErrIllegalAddress = 0x800200d3u;
constexpr uint32_t kErrNoMemory = 0x800200d9u;
constexpr uint32_t kErrIllegalSize = 0x800200dcu;
constexpr uint32_t kErrUnknownUid = 0x800200cbu;

struct HeapBlock {
    uint32_t base = 0;
    uint32_t size = 0;
    std::map<uint32_t, uint32_t> used; // address -> size

    uint32_t allocate(uint32_t bytes, uint32_t align) {
        uint64_t at = base;
        const auto fit = [&](uint64_t end) {
            at = (at + align - 1u) & ~static_cast<uint64_t>(align - 1u);
            return at + bytes <= end;
        };
        for (const auto& [address, length] : used) {
            if (fit(address)) break;
            at = static_cast<uint64_t>(address) + length;
        }
        if (!fit(static_cast<uint64_t>(base) + size)) return 0;
        used[static_cast<uint32_t>(at)] = bytes;
        return static_cast<uint32_t>(at);
    }

    /// Calls `visit(address, size, used)` for every piece, lowest first.
    template <typename F> void pieces(F visit) const {
        uint32_t at = base;
        for (const auto& [address, length] : used) {
            if (address > at) visit(at, address - at, false);
            visit(address, length, true);
            at = address + length;
        }
        if (base + size > at) visit(at, base + size - at, false);
    }

    uint32_t largest_free() const {
        uint32_t largest = 0;
        pieces([&](uint32_t, uint32_t length, bool in_use) { largest = in_use ? largest : std::max(largest, length); });
        return largest;
    }
};

struct KernelHeap {
    uint32_t partition = 0;
    uint32_t size = 0, flags = 0; // as it was created
    uint32_t attributes = 0;
    std::string name;
    std::vector<HeapBlock> blocks;

    bool grow(uint32_t size) {
        const uint32_t base = sysmem::allocate(partition, sysmem::Placement::Low, size);
        if (base != 0) blocks.push_back({base, size, {}});
        return base != 0;
    }

    uint32_t allocate(uint32_t bytes, uint32_t align) {
        for (HeapBlock& block : blocks) {
            if (const uint32_t address = block.allocate(bytes, align)) return address;
        }
        // Partition blocks are aligned to 0x100, more than a caller may ask for.
        return grow(bytes) ? blocks.back().allocate(bytes, align) : 0u;
    }

    bool release(uint32_t address) {
        return std::any_of(blocks.begin(), blocks.end(),
                           [address](HeapBlock& block) { return block.used.erase(address) != 0; });
    }

    uint32_t free_size() const {
        uint32_t total = 0;
        for (const HeapBlock& block : blocks) {
            total += block.size;
            for (const auto& [address, length] : block.used) total -= length;
        }
        return total;
    }
};

std::map<uint32_t, KernelHeap> g_heaps;
uint32_t g_next_heap = 0x00480001u; // outside the ranges used for other objects

KernelHeap* find_heap(uint32_t id) {
    const auto it = g_heaps.find(id);
    return it == g_heaps.end() ? nullptr : &it->second;
}

// sceKernelCreateHeap(partition, size, flags, name)
void sceKernelCreateHeap(CpuContext* ctx) {
    const uint32_t size = ctx->r[5];
    if (!sysmem::partition_exists(ctx->r[4])) {
        ctx->r[2] = sysmem::kErrPartitionInUse;
        return;
    }
    if (size == 0 || size > UINT32_MAX - 15u) {
        ctx->r[2] = kErrIllegalSize;
        return;
    }
    if (ctx->r[7] == 0) {
        ctx->r[2] = kErrIllegalArgument;
        return;
    }
    KernelHeap heap;
    heap.partition = ctx->r[4];
    heap.size = size;
    heap.flags = ctx->r[6];
    heap.attributes = sysmem::called_from_kernel(ctx) ? 0u : 1u;
    heap.name = ctx->mem->read_cstr(ctx->r[7], 31);
    if (!heap.grow((size + 15u) & ~15u)) {
        ctx->r[2] = kErrNoMemory;
        return;
    }
    const uint32_t id = g_next_heap++;
    g_heaps[id] = std::move(heap);
    ctx->r[2] = id;
}

void sceKernelDeleteHeap(CpuContext* ctx) {
    const KernelHeap* heap = find_heap(ctx->r[4]);
    if (!heap) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    for (const HeapBlock& block : heap->blocks) sysmem::release(block.base);
    g_heaps.erase(ctx->r[4]);
    ctx->r[2] = 0;
}

void allocate_from_heap(CpuContext* ctx, uint32_t align) {
    KernelHeap* heap = find_heap(ctx->r[4]);
    constexpr uint32_t kLargest = 0x02000000u; // more than any partition holds
    const uint32_t bytes = ctx->r[5];
    if (!heap || bytes > kLargest) {
        ctx->r[2] = 0;
        return;
    }
    ctx->r[2] = heap->allocate(std::max((bytes + 15u) & ~15u, 16u), align);
}

void sceKernelAllocHeapMemory(CpuContext* ctx) { allocate_from_heap(ctx, 16u); }

// The option block holds its own size and the requested alignment.
void sceKernelAllocHeapMemoryWithOption(CpuContext* ctx) {
    uint32_t align = 16u;
    if (ctx->mem && ctx->r[6] != 0) {
        const uint32_t requested = ctx->mem->read_u32(ctx->r[6] + 4u);
        const bool allowed = requested == 0 || (requested >= 4 && requested <= 0x80 && (requested & (requested - 1u)) == 0);
        if (!allowed) {
            ctx->r[2] = 0;
            return;
        }
        align = std::max(align, requested);
    }
    allocate_from_heap(ctx, align);
}

void sceKernelFreeHeapMemory(CpuContext* ctx) {
    KernelHeap* heap = find_heap(ctx->r[4]);
    if (!heap) { ctx->r[2] = kErrUnknownUid; return; }
    ctx->r[2] = heap->release(ctx->r[5]) ? 0u : kErrIllegalAddress;
}

void sceKernelHeapTotalFreeSize(CpuContext* ctx) {
    const KernelHeap* heap = find_heap(ctx->r[4]);
    ctx->r[2] = heap ? heap->free_size() : kErrUnknownUid;
}

// sceKernelQueryHeapInfo(id, info), as documented by uOFW (sysmem/heap.c). On a PSP the headers between the pieces are
// a part of the numbers; here there are none.
void sceKernelQueryHeapInfo(CpuContext* ctx) {
    constexpr uint32_t kHeader = 64;
    const uint32_t out = ctx->r[5], size = ctx->mem->read_u32(out);
    if (size < kHeader) {
        ctx->r[2] = kErrIllegalArgument;
        return;
    }
    const KernelHeap* const heap = find_heap(ctx->r[4]);
    if (!heap) {
        ctx->r[2] = kErrUnknownUid;
        return;
    }
    uint32_t total = 0, largest = 0, written = kHeader;
    for (const HeapBlock& block : heap->blocks) {
        total += block.size;
        largest = std::max(largest, block.largest_free());
        if (written + 4u <= size) {
            ctx->mem->write_u32(out + written, block.base);
            written += 4u;
        }
    }
    std::array<char, 32> name{};
    std::copy_n(heap->name.data(), std::min<size_t>(heap->name.size(), name.size() - 1), name.data());
    ctx->mem->write_block(out + 4, name.data(), name.size());
    ctx->mem->write_u32(out + 0, written);
    ctx->mem->write_u32(out + 36, heap->attributes);
    // Bit 0 of the flags lets a heap take more memory later, in steps of its size; bit 1 puts it at the end.
    const bool grows = (heap->flags & 1u) != 0u;
    ctx->mem->write_u32(out + 40, grows ? heap->flags & 3u : 0u);
    ctx->mem->write_u32(out + 44, grows ? (heap->size + 7u) & ~7u : 0u);
    ctx->mem->write_u32(out + 48, total);
    ctx->mem->write_u32(out + 52, heap->free_size());
    ctx->mem->write_u32(out + 56, largest);
    ctx->mem->write_u32(out + 60, static_cast<uint32_t>(heap->blocks.size()));
    ctx->r[2] = 0u;
}

// sceKernelQueryLowheapInfo(block, info): about one of the blocks that sceKernelQueryHeapInfo lists.
void sceKernelQueryLowheapInfo(CpuContext* ctx) {
    constexpr uint32_t kHeader = 24, kErrIllegalChunk = 0x800200DEu;
    const uint32_t address = ctx->r[4], out = ctx->r[5], size = ctx->mem->read_u32(out);
    if (size < kHeader) {
        ctx->r[2] = kErrIllegalArgument;
        return;
    }
    const HeapBlock* block = nullptr;
    for (const auto& [id, heap] : g_heaps) {
        for (const HeapBlock& candidate : heap.blocks) block = candidate.base == address ? &candidate : block;
    }
    if (!block) {
        ctx->r[2] = kErrIllegalChunk;
        return;
    }
    uint32_t used = 0, count = 0, written = kHeader;
    block->pieces([&](uint32_t start, uint32_t length, bool in_use) {
        ++count;
        used += in_use ? length : 0u;
        if (written + 8u >= size) return; // the PSP leaves the last place empty, too
        ctx->mem->write_u32(out + written, start | (in_use ? 1u : 0u));
        ctx->mem->write_u32(out + written + 4u, length);
        written += 8u;
    });
    const uint32_t values[] = {written, block->size, used, block->size - used, block->largest_free(), count};
    ctx->mem->write_block(out, values, sizeof(values));
    ctx->r[2] = count;
}

// sceKernelGetSysmemIdList(type, ids, most, count): the heaps. All three types give them (uOFW sysmem/sysmem.c).
void sceKernelGetSysmemIdList(CpuContext* ctx) {
    constexpr uint32_t kErrIllegalListType = 0x800201BBu;
    const uint32_t ids = ctx->r[5], total = ctx->r[7];
    const int32_t most = static_cast<int32_t>(ctx->r[6]);
    if (ctx->r[4] > 2u) {
        ctx->r[2] = kErrIllegalListType;
        return;
    }
    if (((ids | total) & 0x80000000u) != 0u && !sysmem::called_from_kernel(ctx)) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    int32_t written = 0;
    for (const auto& [id, heap] : g_heaps) { // the oldest first
        if (written >= most) break;
        ctx->mem->write_u32(ids + static_cast<uint32_t>(written++) * 4u, id);
    }
    if (total != 0u) ctx->mem->write_u32(total, static_cast<uint32_t>(g_heaps.size()));
    ctx->r[2] = static_cast<uint32_t>(written);
}

} // namespace

void register_sce_kernel_heap(nid::NidRegistry& reg) {
    reg.register_by_name("SysMemForKernel", "sceKernelCreateHeap", &sceKernelCreateHeap, true);
    reg.register_by_name("SysMemForKernel", "sceKernelDeleteHeap", &sceKernelDeleteHeap, true);
    reg.register_by_name("SysMemForKernel", "sceKernelAllocHeapMemory", &sceKernelAllocHeapMemory, true);
    reg.register_by_name("SysMemForKernel", "sceKernelAllocHeapMemoryWithOption", &sceKernelAllocHeapMemoryWithOption, true);
    reg.register_by_name("SysMemForKernel", "sceKernelFreeHeapMemory", &sceKernelFreeHeapMemory, true);
    reg.register_by_name("SysMemForKernel", "sceKernelHeapTotalFreeSize", &sceKernelHeapTotalFreeSize, true);
    // The same exports under other firmware NIDs.
    reg.register_handler("SysMemForKernel", 0x58148F07u, "sceKernelCreateHeap", &sceKernelCreateHeap, true);
    reg.register_handler("SysMemForKernel", 0xDD6512D0u, "sceKernelDeleteHeap", &sceKernelDeleteHeap, true);
    reg.register_handler("SysMemForKernel", 0x23D81675u, "sceKernelAllocHeapMemory", &sceKernelAllocHeapMemory, true);
    reg.register_handler("SysMemForKernel", 0xF2284ECCu, "sceKernelAllocHeapMemoryWithOption", &sceKernelAllocHeapMemoryWithOption, true);
    reg.register_handler("SysMemForKernel", 0x87C2AB85u, "sceKernelFreeHeapMemory", &sceKernelFreeHeapMemory, true);
    reg.register_handler("SysMemForKernel", 0x01810023u, "sceKernelHeapTotalFreeSize", &sceKernelHeapTotalFreeSize, true);
    reg.register_handler("SysMemForKernel", 0xA823047Eu, "sceKernelHeapTotalFreeSize", &sceKernelHeapTotalFreeSize, true);
    reg.register_handler("SysMemForKernel", 0x79BD1975u, "sceKernelQueryHeapInfo", &sceKernelQueryHeapInfo, true);
    reg.register_handler("SysMemForKernel", 0x476B244Fu, "sceKernelQueryLowheapInfo", &sceKernelQueryLowheapInfo, true);
    reg.register_handler("SysMemForKernel", 0xF5228C40u, "sceKernelGetSysmemIdList", &sceKernelGetSysmemIdList, true);
}

} // namespace anypsp::prx
