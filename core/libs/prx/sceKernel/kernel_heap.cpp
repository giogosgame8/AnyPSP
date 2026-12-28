#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <map>
#include <unordered_map>

// SysMemForKernel heaps (signatures from PSPSDK's pspsysmem_kernel.h): a heap is
// one partition block that is split into smaller allocations, first fit.

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrIllegalAddress = 0x800200d3u;
constexpr uint32_t kErrNoMemory = 0x800200d9u;
constexpr uint32_t kErrUnknownUid = 0x800200cbu;

struct KernelHeap {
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

    uint32_t free_size() const {
        uint32_t total = size;
        for (const auto& [address, length] : used) total -= length;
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
    KernelHeap heap;
    heap.size = ctx->r[5] & ~15u;
    heap.base = heap.size ? tm_alloc_user_memory(heap.size) : 0u;
    if (heap.base == 0) { ctx->r[2] = kErrNoMemory; return; }
    const uint32_t id = g_next_heap++;
    g_heaps[id] = heap;
    ctx->r[2] = id;
}

void sceKernelDeleteHeap(CpuContext* ctx) {
    ctx->r[2] = g_heaps.erase(ctx->r[4]) ? 0u : kErrUnknownUid;
}

void allocate_from_heap(CpuContext* ctx, uint32_t align) {
    KernelHeap* heap = find_heap(ctx->r[4]);
    const uint64_t bytes = (static_cast<uint64_t>(ctx->r[5]) + 15u) & ~15ull;
    ctx->r[2] = heap && bytes != 0 && bytes <= heap->size ? heap->allocate(static_cast<uint32_t>(bytes), align) : 0u;
}

void sceKernelAllocHeapMemory(CpuContext* ctx) { allocate_from_heap(ctx, 16u); }

// The option block holds its own size and the requested alignment.
void sceKernelAllocHeapMemoryWithOption(CpuContext* ctx) {
    uint32_t align = 16u;
    if (ctx->mem && ctx->r[6] != 0) {
        const uint32_t requested = ctx->mem->read_u32(ctx->r[6] + 4u);
        if ((requested & (requested - 1u)) != 0) { ctx->r[2] = 0; return; }
        align = std::max(align, requested);
    }
    allocate_from_heap(ctx, align);
}

void sceKernelFreeHeapMemory(CpuContext* ctx) {
    KernelHeap* heap = find_heap(ctx->r[4]);
    if (!heap) { ctx->r[2] = kErrUnknownUid; return; }
    ctx->r[2] = heap->used.erase(ctx->r[5]) ? 0u : kErrIllegalAddress;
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
