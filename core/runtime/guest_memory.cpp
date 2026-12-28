#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>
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

uint8_t* GuestMemory::translate(uint32_t addr, size_t size) const {
    const uint64_t m = mask_addr(addr);
    if (m >= USER_RAM_BASE && m + size <= static_cast<uint64_t>(USER_RAM_BASE) + USER_RAM_SIZE) {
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

uint32_t GuestMemory::set_vram_translation(uint32_t width) { return std::exchange(vram_translation_, width); }

uint8_t* GuestMemory::host_ptr(uint32_t addr, size_t size) { return translate(addr, size); }
const uint8_t* GuestMemory::host_ptr(uint32_t addr, size_t size) const {
    return translate(addr, size);
}

uint8_t GuestMemory::read_u8(uint32_t addr) const { return *translate(addr, 1); }

uint16_t GuestMemory::read_u16(uint32_t addr) const {
    const uint8_t* p = translate(addr, 2);
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t GuestMemory::read_u32(uint32_t addr) const {
    const uint8_t* p = translate(addr, 4);
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void GuestMemory::write_u8(uint32_t addr, uint8_t v) { *translate(addr, 1) = v; }

void GuestMemory::write_u16(uint32_t addr, uint16_t v) {
    uint8_t* p = translate(addr, 2);
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void GuestMemory::write_u32(uint32_t addr, uint32_t v) {
    uint8_t* p = translate(addr, 4);
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void GuestMemory::write_block(uint32_t addr, const void* src, size_t len) {
    if (len == 0) return;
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
