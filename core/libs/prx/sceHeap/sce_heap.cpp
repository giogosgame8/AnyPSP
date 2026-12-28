#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <map>
#include <vector>

namespace anypsp::prx {
namespace {

// Nothing here was recorded from a PSP yet. The names say what the functions do; where a block
// lies and which error a wrong address gives can differ.
constexpr uint32_t kUnknownHeap = 0x800200CBu;
constexpr uint32_t kIllegalAddress = 0x800200D3u;
constexpr uint32_t kHeapHeader = 128; // room for the PSP's own bookkeeping, unused here
constexpr uint32_t kSmallestAlignment = 8;
constexpr uint32_t kCanGrow = 0x4000; // attribute of a heap

struct Region {
    uint32_t start = 0, end = 0;
};

struct Heap {
    uint32_t attributes = 0;
    std::vector<Region> regions;           ///< the first one starts with the header
    std::map<uint32_t, uint32_t> blocks;   ///< address and size of each block in use
};

std::map<uint32_t, Heap> g_heaps;

uint32_t place(Heap& heap, uint32_t size, uint32_t alignment) {
    for (const auto& region : heap.regions) {
        uint64_t at = region.start;
        const auto fits = [&](uint64_t end) {
            at = (at + alignment - 1) / alignment * alignment;
            return at + size <= end;
        };
        for (auto it = heap.blocks.lower_bound(region.start); it != heap.blocks.end() && it->first < region.end; ++it) {
            if (fits(it->first)) break;
            at = uint64_t{it->first} + it->second;
        }
        if (!fits(region.end)) continue;
        heap.blocks[static_cast<uint32_t>(at)] = size;
        return static_cast<uint32_t>(at);
    }
    return 0;
}

uint32_t allocate(Heap& heap, uint32_t wanted, uint32_t alignment) {
    constexpr uint32_t kLargest = 0x04000000;
    if (wanted > kLargest || !std::has_single_bit(alignment) || alignment > kLargest) return 0;
    alignment = std::max(alignment, kSmallestAlignment);
    const uint32_t size = (std::max(wanted, 1u) + kSmallestAlignment - 1) / kSmallestAlignment * kSmallestAlignment;
    if (const uint32_t address = place(heap, size, alignment)) return address;
    if (!(heap.attributes & kCanGrow)) return 0;
    const uint32_t more = std::max(size + alignment, heap.regions.front().end - heap.regions.front().start);
    const uint32_t start = sysmem::allocate(sysmem::kUserPartition, sysmem::Placement::Low, more);
    if (!start) return 0;
    heap.regions.push_back({start, start + more});
    return place(heap, size, alignment);
}

Heap* find_heap(const CpuContext* ctx) {
    const auto it = g_heaps.find(ctx->r[4]);
    return it == g_heaps.end() ? nullptr : &it->second;
}

/// Alignment in the options of a call, {size, alignment}.
uint32_t read_alignment(CpuContext* ctx, uint32_t options) {
    if (!options || !ctx->mem) return kSmallestAlignment;
    try {
        return ctx->mem->read_u32(options) >= 8 ? ctx->mem->read_u32(options + 4) : kSmallestAlignment;
    } catch (const MemoryAccessError&) {
        return 0;
    }
}

/// $a0: name, $a1: size, $a2: attributes. Returns the heap, or 0.
void sceHeapCreateHeap(CpuContext* ctx) {
    constexpr uint32_t kFromTop = 1;
    const uint32_t size = ctx->r[5], attributes = ctx->r[6];
    ctx->r[2] = 0;
    if (ctx->r[4] == 0 || size <= kHeapHeader) return;
    const auto placement = attributes & kFromTop ? sysmem::Placement::High : sysmem::Placement::Low;
    const uint32_t heap = sysmem::allocate(sysmem::kUserPartition, placement, size);
    if (!heap) return;
    g_heaps[heap] = {attributes, {{heap + kHeapHeader, heap + size}}, {}};
    ctx->r[2] = heap;
}

void sceHeapDeleteHeap(CpuContext* ctx) {
    Heap* heap = find_heap(ctx);
    if (!heap) { ctx->r[2] = kUnknownHeap; return; }
    for (size_t i = 1; i < heap->regions.size(); ++i) sysmem::release(heap->regions[i].start);
    sysmem::release(ctx->r[4]);
    g_heaps.erase(ctx->r[4]);
    ctx->r[2] = 0;
}

void sceHeapAllocHeapMemory(CpuContext* ctx) {
    Heap* heap = find_heap(ctx);
    ctx->r[2] = heap ? allocate(*heap, ctx->r[5], kSmallestAlignment) : 0u;
}

void sceHeapAllocHeapMemoryWithOption(CpuContext* ctx) {
    Heap* heap = find_heap(ctx);
    ctx->r[2] = heap ? allocate(*heap, ctx->r[5], read_alignment(ctx, ctx->r[6])) : 0u;
}

/// Like realloc(): the old block stays as it is when there is no room.
void reallocate(CpuContext* ctx, uint32_t alignment) {
    Heap* heap = find_heap(ctx);
    const uint32_t old = ctx->r[5], size = ctx->r[6];
    ctx->r[2] = 0;
    if (!heap || !ctx->mem) return;
    if (!old) { ctx->r[2] = allocate(*heap, size, alignment); return; }
    const auto block = heap->blocks.find(old);
    if (block == heap->blocks.end()) return;
    if (size == 0) { heap->blocks.erase(block); return; }
    const uint32_t address = allocate(*heap, size, alignment);
    if (!address) return;
    std::vector<uint8_t> data(std::min(size, block->second));
    ctx->mem->read_block(old, data.data(), data.size());
    ctx->mem->write_block(address, data.data(), data.size());
    heap->blocks.erase(old);
    ctx->r[2] = address;
}

void sceHeapReallocHeapMemory(CpuContext* ctx) { reallocate(ctx, kSmallestAlignment); }
void sceHeapReallocHeapMemoryWithOption(CpuContext* ctx) { reallocate(ctx, read_alignment(ctx, ctx->r[7])); }

void sceHeapFreeHeapMemory(CpuContext* ctx) {
    Heap* heap = find_heap(ctx);
    if (!heap) { ctx->r[2] = kUnknownHeap; return; }
    ctx->r[2] = ctx->r[5] == 0 || heap->blocks.erase(ctx->r[5]) ? 0u : kIllegalAddress;
}

void sceHeapIsAllocatedHeapMemory(CpuContext* ctx) {
    const Heap* heap = find_heap(ctx);
    ctx->r[2] = heap && heap->blocks.contains(ctx->r[5]) ? 1u : 0u;
}

struct Usage {
    uint32_t total = 0, used = 0;
};

Usage usage(const Heap& heap) {
    Usage sum;
    for (const auto& region : heap.regions) sum.total += region.end - region.start;
    for (const auto& [address, size] : heap.blocks) sum.used += size;
    return sum;
}

void sceHeapGetTotalFreeSize(CpuContext* ctx) {
    const Heap* heap = find_heap(ctx);
    const Usage sum = heap ? usage(*heap) : Usage{};
    ctx->r[2] = heap ? sum.total - sum.used : kUnknownHeap;
}

/// Fills a `struct mallinfo` of the C library.
void sceHeapGetMallinfo(CpuContext* ctx) {
    const Heap* heap = find_heap(ctx);
    if (!heap || !ctx->mem) { ctx->r[2] = kUnknownHeap; return; }
    const Usage sum = usage(*heap);
    enum : size_t { kArena = 0, kUsed = 7, kFree = 8, kFields = 10 };
    std::array<uint32_t, kFields> info{};
    info[kArena] = sum.total;
    info[kUsed] = sum.used;
    info[kFree] = sum.total - sum.used;
    try {
        for (uint32_t i = 0; i < kFields; ++i) ctx->mem->write_u32(ctx->r[5] + i * 4, info[i]);
        ctx->r[2] = 0;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = kIllegalAddress;
    }
}

} // namespace

void register_sce_heap(nid::NidRegistry& reg) {
    reg.register_by_name("sceHeap", "sceHeapCreateHeap", &sceHeapCreateHeap, true);
    reg.register_by_name("sceHeap", "sceHeapDeleteHeap", &sceHeapDeleteHeap, true);
    reg.register_by_name("sceHeap", "sceHeapAllocHeapMemory", &sceHeapAllocHeapMemory, true);
    reg.register_by_name("sceHeap", "sceHeapAllocHeapMemoryWithOption", &sceHeapAllocHeapMemoryWithOption, true);
    reg.register_by_name("sceHeap", "sceHeapReallocHeapMemory", &sceHeapReallocHeapMemory, true);
    reg.register_by_name("sceHeap", "sceHeapReallocHeapMemoryWithOption", &sceHeapReallocHeapMemoryWithOption, true);
    reg.register_by_name("sceHeap", "sceHeapFreeHeapMemory", &sceHeapFreeHeapMemory, true);
    reg.register_by_name("sceHeap", "sceHeapGetMallinfo", &sceHeapGetMallinfo, true);
    reg.register_by_name("sceHeap", "sceHeapGetTotalFreeSize", &sceHeapGetTotalFreeSize, true);
    reg.register_by_name("sceHeap", "sceHeapIsAllocatedHeapMemory", &sceHeapIsAllocatedHeapMemory, true);
}

} // namespace anypsp::prx
