#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <map>
#include <unordered_map>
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
};

struct KernelHeap {
    uint32_t partition = 0;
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

std::unordered_map<uint32_t, KernelHeap> g_heaps;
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
}

} // namespace anypsp::prx
