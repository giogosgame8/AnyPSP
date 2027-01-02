#include "runtime/guest_memory.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <iomanip>
#include <span>
#include <sstream>
#include <string>
#include <utility>

namespace anypsp {

namespace {

bool in_vram_mirror(uint32_t addr) {
    return GuestMemory::mask_addr(addr) - (VRAM_BASE + VRAM_SIZE) < 3u * VRAM_SIZE;
}

/// Memory in two of the VRAM mirrors is only contiguous within 32 bytes.
template <typename Copy>
void for_each_mirror_piece(uint32_t addr, size_t len, Copy copy) {
    for (size_t done = 0; done < len;) {
        const uint32_t at = addr + static_cast<uint32_t>(done);
        const size_t size = std::min<size_t>(32u - (at & 31u), len - done);
        copy(at, done, size);
        done += size;
    }
}

} // namespace

GuestMemory::GuestMemory()
    : scratchpad_(SCRATCHPAD_SIZE, 0), vram_(VRAM_SIZE, 0), ram_(USER_RAM_SIZE, 0) {}

void GuestMemory::use_large_memory() {
    ram_size_ = LARGE_RAM_SIZE;
    ram_.resize(ram_size_);
}

namespace {

/// With ANYPSP_TRACE_CALLS: which places in the program led to an error, as offsets that the
/// linker's map file explains. The error itself only knows the last call into AnyPSP. The memory
/// goes to a file next to the calls.
void describe_error([[maybe_unused]] std::span<const uint8_t> ram) {
#ifdef _WIN32
    if (std::getenv("ANYPSP_TRACE_CALLS") == nullptr) return;
    void* frames[40] = {};
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const unsigned count = CaptureStackBackTrace(1, 40, frames, nullptr);
    std::fprintf(stderr, "[AnyPSP] Places in the program:");
    for (unsigned i = 0; i < count; ++i) {
        std::fprintf(stderr, " %llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[i]) - base));
    }
    std::fputc('\n', stderr);
    const std::string path = std::string(std::getenv("ANYPSP_TRACE_CALLS")) + ".memory";
    if (std::FILE* const file = std::fopen(path.c_str(), "wb")) {
        std::fwrite(ram.data(), 1, ram.size(), file);
        std::fclose(file);
    }
#endif
}

} // namespace

uint8_t* GuestMemory::translate(uint32_t addr, size_t size) const {
    if (const uint32_t offset = mask_addr(addr) - VRAM_BASE; video_watch_ && offset < 4u * VRAM_SIZE) ask_video_watch(offset, size);
    return find(addr, size);
}

void GuestMemory::ask_video_watch(uint32_t offset, size_t size) const {
    // The first mirror and the third show other blocks in other orders.
    const bool plain = offset / VRAM_SIZE % 2u == 0u && offset % VRAM_SIZE + size <= VRAM_SIZE;
    const uint32_t first = plain ? offset % VRAM_SIZE / kVideoBlock : 0u;
    const uint32_t last = plain ? (offset % VRAM_SIZE + static_cast<uint32_t>(std::max<size_t>(size, 1)) - 1u) / kVideoBlock
                                : VRAM_SIZE / kVideoBlock - 1u;
    const auto begin = video_asked_.begin() + first, end = video_asked_.begin() + last + 1;
    if (std::all_of(begin, end, [](bool asked) { return asked; })) return;
    VideoMemoryWatch watch = std::exchange(video_watch_, nullptr); // it looks at memory too
    if (watch(first * kVideoBlock, (last - first + 1u) * kVideoBlock)) return;
    std::fill(begin, end, true);
    video_watch_ = std::move(watch);
}

uint8_t* GuestMemory::locate(uint32_t addr, size_t size) const {
    const uint64_t m = mask_addr(addr);
    if (m >= USER_RAM_BASE && m + size <= static_cast<uint64_t>(USER_RAM_BASE) + ram_size_) {
        return ram_.data() + static_cast<size_t>(m - USER_RAM_BASE);
    }
    if (m >= VRAM_BASE && m + size <= static_cast<uint64_t>(VRAM_BASE) + VRAM_SIZE) {
        return vram_.data() + static_cast<size_t>(m - VRAM_BASE);
    }
    if (m >= VRAM_BASE + VRAM_SIZE && m + size <= VRAM_BASE + 4ull * VRAM_SIZE) {
        // The second mirror repeats VRAM, the others keep the order only within 32 bytes.
        const auto offset = static_cast<uint32_t>(m - VRAM_BASE);
        const bool plain = offset / VRAM_SIZE == 2u && offset % VRAM_SIZE + size <= VRAM_SIZE;
        if (plain || (offset & 31u) + size <= 32u) return vram_.data() + vram_mirror_offset(offset);
    }
    if (m >= SCRATCHPAD_BASE && m + size <= static_cast<uint64_t>(SCRATCHPAD_BASE) + SCRATCHPAD_SIZE) {
        return scratchpad_.data() + static_cast<size_t>(m - SCRATCHPAD_BASE);
    }
    return nullptr;
}

uint8_t* GuestMemory::find(uint32_t addr, size_t size) const {
    if (uint8_t* const found = locate(addr, size)) [[likely]] return found;
    describe_error({ram_.data(), ram_size_});
    std::ostringstream oss;
    oss << "Bad guest memory access at 0x" << std::hex << std::uppercase << std::setw(8)
        << std::setfill('0') << addr << " (size=" << std::dec << size << ")";
    throw MemoryAccessError(addr, oss.str());
}

/// Finds the byte of VRAM that an address in one of its mirrors stands for. The mirrors at
/// 0x04200000 and 0x04600000 show depth buffers in other orders.
uint32_t GuestMemory::vram_mirror_offset(uint32_t offset) const {
    const uint32_t mirror = offset / VRAM_SIZE, width = vram_translation_;
    offset %= VRAM_SIZE;
    if (mirror == 0u || mirror == 2u) return offset;
    if (width == 0u) {
        const uint32_t bits = offset & 0x600u;
        return mirror == 1u || bits == 0u || bits == 0x600u ? offset ^ 0x600u : offset;
    }
    if (mirror == 1u) return offset ^ (width * 8u + 0x40u);
    // Bits 6 and up of the column moved down by one, and bit 5 took their place at the top.
    const uint32_t columns = width - 0x20u;
    const uint32_t top = width / 2u;
    const uint32_t inside = offset & columns;
    offset = (offset & ~columns) | ((inside & (top - 0x20u)) << 1) | ((inside & top) ? 0x20u : 0u);
    return offset ^ (width * 8u + 0x40u);
}

uint32_t GuestMemory::set_vram_translation(uint32_t width) {
    finish_video_memory();
    return std::exchange(vram_translation_, width);
}

uint8_t* GuestMemory::host_ptr(uint32_t addr, size_t size) {
    data_changed();
    return translate(addr, size);
}
const uint8_t* GuestMemory::host_ptr(uint32_t addr, size_t size) const {
    return translate(addr, size);
}

void GuestMemory::write_block(uint32_t addr, const void* src, size_t len) {
    if (len == 0) return;
    data_changed();
    if (!in_vram_mirror(addr)) {
        std::memcpy(translate(addr, len), src, len);
        return;
    }
    const auto* in = static_cast<const uint8_t*>(src);
    for_each_mirror_piece(addr, len, [&](uint32_t at, size_t done, size_t size) {
        std::memcpy(translate(at, size), in + done, size);
    });
}

void GuestMemory::read_block(uint32_t addr, void* dst, size_t len) const {
    if (len == 0) return;
    if (!in_vram_mirror(addr)) {
        std::memcpy(dst, translate(addr, len), len);
        return;
    }
    auto* out = static_cast<uint8_t*>(dst);
    for_each_mirror_piece(addr, len, [&](uint32_t at, size_t done, size_t size) {
        std::memcpy(out + done, translate(at, size), size);
    });
}

std::string GuestMemory::read_cstr(uint32_t addr, size_t max_len) const {
    std::string out;
    out.reserve(64);
    for (size_t i = 0; i < max_len; ++i) {
        const uint8_t c = read_u8(addr + static_cast<uint32_t>(i));
        if (c == '\0') break;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

} // namespace anypsp
